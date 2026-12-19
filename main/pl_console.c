/*
 * Serial provisioning console, on the native USB port (USB Serial/JTAG) and on
 * UART0, which many boards have on a second USB port. Output goes to both;
 * each has its own input line.
 *
 * A bench tool next to the web UI: provisioning without a network, and a
 * way back in when the admin password is lost. Anyone at the USB port
 * already has full control of the device (they can reflash it), so the
 * console asks for no password, but it never prints secrets either:
 * "settings" shows the redacted form, and a "set" command is not echoed to
 * the log.
 *
 *   help                  this list
 *   status                uplink, Tailscale and memory
 *   settings              current settings (secrets shown as set / not set)
 *   set <json>            merge-patch the settings, e.g.
 *                           set {"wifi":{"networks":[{"ssid":"Home","password":"..."}]}}
 *                           set {"tailscale":{"auth_key":"tskey-auth-..."}}
 *                         (applied at once: WiFi reconnects, Tailscale restarts)
 *   password reset        new web admin password (printed here), logs everyone out
 *   rescue-ap on|off      the rescue access point
 *   factory-reset yes     erase settings, password and Tailscale keys, reboot
 *   reboot                restart now
 *
 * The same ports speak Improv Serial (docs/DESIGN.md 9.3): bytes that form
 * an Improv frame (header "IMPROV") are taken out of the stream and
 * answered with frames; everything else is console input. So ESP Web
 * Tools, or any Improv client, can set the WiFi network over USB.
 */
#include "pl_console.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/uart_pins.h"
#include "esp_app_desc.h"
#include "pl_improv.h"
#include "pl_recovery.h"
#include "pl_settings.h"
#include "pl_text.h"
#include "pl_time.h"
#include "pl_ts.h"
#include "pl_fwd_guard.h"
#include "pl_uplink.h"
#include "pl_web.h"

static const char *TAG = "console";

#define CONSOLE_LINE_MAX    1536
#define TASK_STACK  6144

static void out(const char *s) {
    fputs(s, stdout);
    fflush(stdout);
}

static void cmd_help(void) {
    out("Commands:\n"
        "  status            uplink, Tailscale and memory\n"
        "  settings          current settings (secrets redacted)\n"
        "  set <json>        merge-patch settings, e.g.\n"
        "                    set {\"wifi\":{\"networks\":[{\"ssid\":\"Home\",\"password\":\"...\"}]}}\n"
        "                    set {\"tailscale\":{\"auth_key\":\"tskey-auth-...\"}}\n"
        "                    (applied at once)\n"
        "  password reset    new web admin password, logs everyone out\n"
        "  rescue-ap on|off  the rescue access point (WiFi \"PilotLight-....\")\n"
        "  factory-reset yes erase settings, password and Tailscale keys; reboot\n"
        "  reboot            restart\n");
}

static void cmd_status(void) {
    char a[16], b[16];
    pl_uplink_info_t ups[2];
    int nup = pl_uplink_get_all(ups, 2);
    for (int u = 0; u < nup; u++) {
        const pl_uplink_info_t *ui = &ups[u];
        const char *role = ui->active ? " (active)" : nup > 1 && ui->up ? " (standby)" : "";
        if (ui->up) {
            printf("Uplink: %s%s %s, gw %s", ui->name, role, pl_text_ipv4_format(ui->ipv4, a),
                   pl_text_ipv4_format(ui->gateway, b));
            if (ui->ssid[0]) printf(", \"%s\", RSSI %d dBm, channel %u", ui->ssid, ui->rssi, ui->channel);
            if (ui->link_mbps) printf(", %u Mbit/s %s duplex", ui->link_mbps, ui->full_duplex ? "full" : "half");
            printf("\n");
            for (int i = 0; i < ui->ipv6_count; i++) printf("        IPv6 " IPV6STR "\n", IPV62STR(ui->ipv6[i]));
        } else {
            printf("Uplink: %s down%s\n", ui->name, ui->link ? " (link up, no address yet)" : "");
        }
    }
    pl_ts_status_t ts;
    pl_ts_get_status(&ts);
    if (!ts.running) {
        printf("Tailscale: not started%s\n", pl_settings_is_provisioned() ? " (no uplink yet)" : " (no WiFi configured)");
    } else {
        printf("Tailscale: %s", pl_ts_state_name(ts.state));
        if (ts.vpn_ip) printf(", %s", pl_text_ipv4_format(ts.vpn_ip, a));
        printf(", %d peer%s", ts.peer_count, ts.peer_count == 1 ? "" : "s");
        if (ts.connected_for_s) printf(", up %lu s", (unsigned long)ts.connected_for_s);
        printf("\n");
        if (ts.has_ip6) {
            printf("           IPv6 " IPV6STR "%s\n", IPV62STR(*(const esp_ip6_addr_t *)ts.vpn_ip6),
                   ts.ip6_in_use ? "" : " (assigned, unused: no exit node or IPv6 route)");
        }
        if (ts.derp_region) {
            printf("           DERP region %u, relay %s\n", ts.derp_region,
                   ts.derp_connected ? "connected" : "not connected");
        }
        if (ts.portmap_method) {
            printf("           router forwards %s:%u (%s)\n", pl_text_ipv4_format(ts.portmap_ip, a),
                   ts.portmap_port, ts.portmap_method);
        }
        if (ts.advertised_routes[0]) printf("           advertising %s\n", ts.advertised_routes);
        if (ts.auth_url[0]) printf("           log in at %s\n", ts.auth_url);
    }
    static const char *src[] = { "defaults", "stored", "last-known-good", "safe mode (defaults)" };
    printf("Settings: %s\n", src[pl_settings_source()]);
    pl_recovery_info_t *ri = malloc(sizeof(*ri));
    if (ri) {
        pl_recovery_get_info(ri);
        printf("Recovery: %u failed start%s before this one, settings %s", ri->failed_boots,
               ri->failed_boots == 1 ? "" : "s", ri->boot_settings);
        if (ri->pending) printf(", change on trial (%lu s left)", (unsigned long)ri->pending_left_s);
        if (ri->reboot_in_s) printf(", restart in %lu s unless Tailscale connects", (unsigned long)ri->reboot_in_s);
        printf("\n");
        if (ri->ap_on) {
            printf("Rescue AP: \"%s\" password %s (%s, %d client%s)\n", ri->ap_ssid, ri->ap_psk,
                   pl_ap_reason_name(ri->ap_reason), ri->ap_clients, ri->ap_clients == 1 ? "" : "s");
        }
        if (ri->last_event[0]) printf("Last recovery event: %s\n", ri->last_event);
        memset(ri, 0, sizeof(*ri));
        free(ri);
    }
    printf("Forwarding guard: %lu packet%s dropped\n", (unsigned long)pl_fwd_guard_drops(),
           pl_fwd_guard_drops() == 1 ? "" : "s");
    printf("Uptime %llu s, heap free %u internal / %u PSRAM (internal: largest block %u, min %u)\n",
           (unsigned long long)(esp_timer_get_time() / 1000000),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    pl_time_info_t t;
    pl_time_get(&t);
    if (t.set) {
        char buf[24];
        struct tm tm;
        time_t now = (time_t)(t.now_ms / 1000);
        gmtime_r(&now, &tm);
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
        printf("Clock: %s UTC", buf);
        if (t.synced) printf(", synced %lu s ago\n", (unsigned long)t.synced_ago_s);
        else printf(", not synced since start\n");
    } else {
        printf("Clock: not set\n");
    }
    /* lwIP's task is "tiT" in ESP-IDF 5, "tcpip" in 6 */
    static const char *tasks[] = { "main", "pl_ts", "pl_wifi", "console", "sys_evt", "tiT", "tcpip", "httpd",
                                   "pl_recovery", "pl_dns", "mdns", "pl_mdns_scan", "pl_exitdns", "w5500_tsk" };
    printf("Stack headroom (bytes):");
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); i++) {
        TaskHandle_t t = xTaskGetHandle(tasks[i]);
        if (t) printf(" %s %u", tasks[i], (unsigned)uxTaskGetStackHighWaterMark(t));
    }
    printf("\n");
    fflush(stdout);
}

static void cmd_settings(void) {
    cJSON *doc = pl_settings_export(false);
    char *text = doc ? cJSON_Print(doc) : NULL;
    cJSON_Delete(doc);
    if (!text) {
        out("Out of memory\n");
        return;
    }
    out(text);
    out("\n");
    cJSON_free(text);
}

static void cmd_set(const char *json) {
    cJSON *patch = cJSON_Parse(json);
    if (!patch) {
        out("Not valid JSON\n");
        return;
    }
    pl_errors_t *e = malloc(sizeof(*e));
    if (!e) {
        cJSON_Delete(patch);
        out("Out of memory\n");
        return;
    }
    pl_errors_clear(e);
    pl_apply_result_t res;
    esp_err_t err = pl_recovery_apply(patch, false, PL_APPLY_LOCAL, e, &res);
    unsigned changes = res.changes;
    cJSON_Delete(patch);
    if (err == ESP_ERR_INVALID_ARG) {
        out("Rejected:\n");
        for (int i = 0; i < e->count; i++) {
            printf("  %s: %s\n", e->items[i].path[0] ? e->items[i].path : "(document)", e->items[i].msg);
        }
        if (e->truncated) out("  (more)\n");
        fflush(stdout);
    } else if (err != ESP_OK) {
        printf("Saving failed: %s\n", esp_err_to_name(err));
        fflush(stdout);
    } else if (changes) {
        ESP_LOGI(TAG, "Settings changed from the console");
        printf("Saved and applied:%s%s%s%s%s\n",
               (changes & PL_CHANGE_LIVE) ? " device" : "",
               (changes & PL_CHANGE_UPLINK) ? " WiFi (reconnecting)" : "",
               (changes & PL_CHANGE_ETH) ? " Ethernet" : "",
               (changes & PL_CHANGE_TS) ? " Tailscale (restarting)" : "",
               (changes & PL_CHANGE_WEB) ? " web access" : "");
        fflush(stdout);
    } else {
        out("No change.\n");
    }
    free(e);
}

static void run(char *line) {
    while (*line == ' ' || *line == '\t') line++;
    size_t n = strlen(line);
    while (n && (line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = '\0';
    if (!n) return;
    char *arg = strchr(line, ' ');
    if (arg) {
        *arg++ = '\0';
        while (*arg == ' ') arg++;
    }
    if (strcmp(line, "help") == 0 || strcmp(line, "?") == 0) {
        cmd_help();
    } else if (strcmp(line, "status") == 0) {
        cmd_status();
    } else if (strcmp(line, "settings") == 0) {
        cmd_settings();
    } else if (strcmp(line, "set") == 0) {
        if (arg && *arg) cmd_set(arg);
        else out("Usage: set <json merge-patch>\n");
    } else if (strcmp(line, "password") == 0) {
        if (arg && strcmp(arg, "reset") == 0) {
            if (pl_web_password_reset() != ESP_OK) out("Couldn't make a new password; see the log\n");
        } else {
            out("Usage: password reset   (prints a new web admin password)\n");
        }
    } else if (strcmp(line, "factory-reset") == 0) {
        if (arg && strcmp(arg, "yes") == 0) {
            out("Factory reset; restarting\n");
            pl_recovery_factory_reset("from the console");
        } else {
            out("Usage: factory-reset yes   (erases everything, including the Tailscale node key)\n");
        }
    } else if (strcmp(line, "rescue-ap") == 0) {
        if (arg && (strcmp(arg, "on") == 0 || strcmp(arg, "off") == 0)) {
            pl_recovery_rescue_ap(strcmp(arg, "on") == 0);
            out(strcmp(arg, "on") == 0 ? "Rescue access point coming on (see \"status\")\n" : "Rescue access point off\n");
        } else {
            out("Usage: rescue-ap on|off\n");
        }
    } else if (strcmp(line, "reboot") == 0) {
        out("Rebooting\n");
        pl_recovery_restart("from the console", 200);
    } else {
        printf("Unknown command \"%s\"; try \"help\"\n", line);
        fflush(stdout);
    }
}

/* ---- Improv Serial ---- */

static void improv_send(const uint8_t *frame, size_t len) {
    if (!len) return;
    fwrite(frame, 1, len, stdout);
    fputc('\n', stdout);                      /* clients ignore it; keeps a log line from gluing on */
    fflush(stdout);
}

static void improv_state(uint8_t state) {
    uint8_t f[PL_IMPROV_FRAME_MAX];
    improv_send(f, pl_improv_build_state(state, f));
}

static void improv_error(uint8_t err) {
    uint8_t f[PL_IMPROV_FRAME_MAX];
    improv_send(f, pl_improv_build_error(err, f));
}

static void improv_result(uint8_t cmd, const char *const *strs, size_t n) {
    uint8_t f[PL_IMPROV_FRAME_MAX];
    improv_send(f, pl_improv_build_result(cmd, strs, n, f));
}

/* "http://<lan ip>/" if an uplink is up (the active one: Ethernet if it is
 * up, so a board with only a cable gets a link too). Until an admin password was chosen,
 * a one-time link to the page that asks for one (what the browser opens after
 * an install over USB). */
static bool lan_url(char *out, size_t len) {
    pl_uplink_info_t ui;
    if (!pl_uplink_get_info(&ui) || !ui.up || !ui.ipv4) return false;
    char ip[16];
    char token[33];
    pl_text_ipv4_format(ui.ipv4, ip);
    if (pl_web_setup_token(token)) {
        snprintf(out, len, "http://%s/#/welcome/%s", ip, token);
        memset(token, 0, sizeof(token));
    } else {
        snprintf(out, len, "http://%s/", ip);
    }
    return true;
}

/* The URL the client has from us ("" = it thinks WiFi isn't set up) */
static char s_improv_url[80];

static void improv_not_connected(void) {
    s_improv_url[0] = '\0';
    improv_state(PL_IMPROV_STATE_READY);
}

static void improv_report_state(uint8_t cmd) {
    char url[sizeof(s_improv_url)];
    if (lan_url(url, sizeof(url))) {
        strcpy(s_improv_url, url);
        improv_state(PL_IMPROV_STATE_PROVISIONED);
        const char *s[] = { url };
        improv_result(cmd, s, 1);
    } else {
        improv_not_connected();
    }
}

/* Asked every few seconds by ESP Web Tools while its menu is open. If things
 * changed since we last told the client (after an update it first asks while
 * WiFi is still connecting), correct its state too: that and the URL decide
 * what the menu offers. A state other than "provisioned" makes it drop the
 * URL it has. */
static void improv_report_network(uint8_t cmd) {
    char url[sizeof(s_improv_url)] = "", flags[4];
    bool online = lan_url(url, sizeof(url));
    if (strcmp(url, s_improv_url) != 0) {
        if (s_improv_url[0]) improv_state(PL_IMPROV_STATE_READY);
        if (online) improv_state(PL_IMPROV_STATE_PROVISIONED);
        strcpy(s_improv_url, url);
    }
    snprintf(flags, sizeof(flags), "%d", PL_IMPROV_NET_WIFI | (online ? PL_IMPROV_NET_ONLINE : 0));
    const char *s[] = { flags, url };
    improv_result(cmd, s, online ? 2 : 1);
}

/* Put the network first in the list (replacing an entry with its SSID). */
static esp_err_t improv_save_wifi(const pl_improv_rpc_t *rpc) {
    pl_settings_t *s = malloc(sizeof(*s));
    cJSON *patch = cJSON_CreateObject();
    cJSON *wifi = patch ? cJSON_AddObjectToObject(patch, "wifi") : NULL;
    cJSON *nets = wifi ? cJSON_AddArrayToObject(wifi, "networks") : NULL;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (s && nets) {
        pl_settings_get(s);
        cJSON *n = cJSON_CreateObject();
        cJSON_AddStringToObject(n, "ssid", rpc->ssid);
        cJSON_AddStringToObject(n, "password", rpc->password);
        cJSON_AddItemToArray(nets, n);
        for (int i = 0, kept = 1; i < s->wifi.count && kept < PL_WIFI_MAX_NETWORKS; i++) {
            if (strcmp(s->wifi.networks[i].ssid, rpc->ssid) == 0) continue;
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "ssid", s->wifi.networks[i].ssid);
            cJSON_AddStringToObject(o, "password", s->wifi.networks[i].password);
            cJSON_AddBoolToObject(o, "hidden", s->wifi.networks[i].hidden);
            cJSON_AddItemToArray(nets, o);
            kept++;
        }
        pl_errors_t *e = calloc(1, sizeof(*e));
        pl_apply_result_t res;
        err = e ? pl_recovery_apply(patch, false, PL_APPLY_LOCAL, e, &res) : ESP_ERR_NO_MEM;
        if (err == ESP_ERR_INVALID_ARG && e->count) ESP_LOGW(TAG, "Improv: %s: %s", e->items[0].path, e->items[0].msg);
        free(e);
    }
    if (s) memset(s, 0, sizeof(*s));
    free(s);
    cJSON_Delete(patch);      /* held passwords: cJSON frees, the console buffers are wiped by the caller */
    return err;
}

static void improv_handle(const pl_improv_frame_t *f) {
    pl_improv_rpc_t rpc;
    if (f->type != PL_IMPROV_TYPE_RPC) return;       /* we only answer commands */
    uint8_t err = pl_improv_parse_rpc(f, &rpc);
    if (err != PL_IMPROV_ERR_NONE) {
        improv_error(err);
        return;
    }
    improv_error(PL_IMPROV_ERR_NONE);
    switch (rpc.cmd) {
    case PL_IMPROV_CMD_GET_STATE:
        improv_report_state(rpc.cmd);
        break;
    case PL_IMPROV_CMD_NETWORK_STATE:
        improv_report_network(rpc.cmd);
        break;
    case PL_IMPROV_CMD_GET_INFO: {
        pl_settings_t *s = malloc(sizeof(*s));
        char host[PL_HOSTNAME_MAX + 1] = "pilotlight";
        if (s) {
            pl_settings_get(s);
            snprintf(host, sizeof(host), "%s", s->device.hostname);
            memset(s, 0, sizeof(*s));
            free(s);
        }
        const char *info[] = { "Pilot Light", esp_app_get_description()->version, "ESP32-S3", host };
        improv_result(rpc.cmd, info, 4);
        break;
    }
    case PL_IMPROV_CMD_GET_NETWORKS: {
        pl_wifi_scan_entry_t *list = calloc(20, sizeof(*list));
        int n = list ? pl_uplink_wifi_scan(list, 20) : -1;
        for (int i = 0; i < n; i++) {
            char rssi[8];
            snprintf(rssi, sizeof(rssi), "%d", list[i].rssi);
            const char *row[] = { list[i].ssid, rssi, strcmp(list[i].auth, "open") == 0 ? "NO" : "YES" };
            improv_result(rpc.cmd, row, 3);
        }
        improv_result(rpc.cmd, NULL, 0);
        free(list);
        break;
    }
    case PL_IMPROV_CMD_WIFI: {
        ESP_LOGI(TAG, "Improv: WiFi network \"%s\"", rpc.ssid);
        improv_state(PL_IMPROV_STATE_PROVISIONING);
        if (improv_save_wifi(&rpc) != ESP_OK) {
            memset(&rpc, 0, sizeof(rpc));
            improv_error(PL_IMPROV_ERR_UNKNOWN);
            improv_not_connected();
            break;
        }
        bool ok = false;
        for (int i = 0; i < 45 && !ok; i++) {      /* WiFi reconnects from the top of the list */
            vTaskDelay(pdMS_TO_TICKS(1000));
            pl_uplink_info_t ups[2];
            int n = pl_uplink_get_all(ups, 2);     /* WiFi itself, also while Ethernet is active */
            for (int u = 0; u < n && !ok; u++) ok = ups[u].up && strcmp(ups[u].ssid, rpc.ssid) == 0;
        }
        memset(&rpc, 0, sizeof(rpc));
        if (ok) {
            improv_report_state(PL_IMPROV_CMD_WIFI);
        } else {
            ESP_LOGW(TAG, "Improv: couldn't connect (the network stays saved; see the log)");
            improv_error(PL_IMPROV_ERR_UNABLE_TO_CONNECT);
            improv_not_connected();
        }
        break;
    }
    default:
        break;
    }
}

/* One serial port's input */
typedef struct {
    char *line;
    size_t len;
    bool overflow;
    pl_improv_parser_t parser;
} port_t;

static void drop_line(port_t *p) {
    memset(p->line, 0, CONSOLE_LINE_MAX);   /* may have held a password */
    p->len = 0;
    p->overflow = false;
}

static void console_char(port_t *p, uint8_t c) {
    if (c == '\r' || c == '\n') {
        out("\n");
        if (p->overflow) {
            printf("Line too long (max %d characters)\n", CONSOLE_LINE_MAX - 1);
            fflush(stdout);
        } else {
            p->line[p->len] = '\0';
            run(p->line);
        }
        drop_line(p);
        out("> ");
    } else if (c == 0x08 || c == 0x7f) {   /* backspace */
        if (p->len && !p->overflow) {
            p->len--;
            out("\b \b");
        }
    } else if (c == 0x03) {                /* Ctrl-C: drop the line */
        drop_line(p);
        out("^C\n> ");
    } else if (c >= 0x20 && c < 0x7f) {
        if (p->len < CONSOLE_LINE_MAX - 1) {
            p->line[p->len++] = (char)c;
            char echo[2] = { (char)c, 0 };
            out(echo);
        } else {
            p->overflow = true;
        }
    }
    /* other control bytes and non-ASCII: ignored */
}

static void port_input(port_t *p, const uint8_t *buf, int n) {
    static pl_improv_frame_t frame;
    for (int i = 0; i < n; i++) {
        uint8_t spill[8];                   /* bytes that turned out not to be Improv */
        size_t ns = 0;
        pl_improv_result_t r = pl_improv_feed(&p->parser, buf[i], &frame, spill, &ns);
        if (r == PL_IMPROV_FRAME) {
            improv_handle(&frame);
            memset(&frame, 0, sizeof(frame));
        }
        if (r == PL_IMPROV_PASS) {
            for (size_t k = 0; k < ns; k++) console_char(p, spill[k]);
        }
    }
}

static void console_task(void *arg) {
    (void)arg;
    static port_t usb, uart;
    uint8_t buf[64];
    usb.line = calloc(1, CONSOLE_LINE_MAX);
    uart.line = calloc(1, CONSOLE_LINE_MAX);
    if (!usb.line || !uart.line) vTaskDelete(NULL);
    pl_improv_init(&usb.parser);
    pl_improv_init(&uart.parser);
    for (;;) {
        /* Waits for the one, looks at the other every 20 ms: both buffer far more than that */
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), pdMS_TO_TICKS(20));
        port_input(&usb, buf, n);
        n = uart_read_bytes(UART_NUM_0, buf, sizeof(buf), 0);
        port_input(&uart, buf, n);
        memset(buf, 0, sizeof(buf));
    }
}

esp_err_t pl_console_start(void) {
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = 1024;
    esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK) return err;
    /* stdout through the driver too, so log output and the console don't
     * race on the hardware FIFO. Without a USB host, writes time out
     * quickly instead of blocking. */
    usb_serial_jtag_vfs_use_driver();
    /* UART0 has no idea whether anyone listens and takes 9 ms for a line of
     * 100 characters: the buffer keeps that away from the tasks that log. */
    err = uart_driver_install(UART_NUM_0, 1024, 2048, 0, NULL, 0);
    if (err != ESP_OK) return err;
    uart_vfs_dev_use_driver(UART_NUM_0);
    gpio_pullup_en(U0RXD_GPIO_NUM);           /* nothing connected: no noise */
    if (xTaskCreate(console_task, "console", TASK_STACK, NULL, 2, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "Serial console ready; type \"help\"");
    return ESP_OK;
}
