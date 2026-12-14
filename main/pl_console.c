/*
 * Serial provisioning console (USB Serial/JTAG).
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
 *   factory-reset yes     erase settings, password and Tailscale keys, reboot
 *   reboot                restart now
 */
#include "pl_console.h"
#include <stdio.h>
#include <string.h>
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pl_settings.h"
#include "pl_text.h"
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
        "  factory-reset yes erase settings, password and Tailscale keys; reboot\n"
        "  reboot            restart\n");
}

static void cmd_status(void) {
    char a[16], b[16];
    pl_uplink_info_t ui;
    if (pl_uplink_get_info(&ui)) {
        if (ui.up) {
            printf("Uplink: %s \"%s\" %s, gw %s, RSSI %d dBm, channel %u\n", ui.name, ui.ssid,
                   pl_text_ipv4_format(ui.ipv4, a), pl_text_ipv4_format(ui.gateway, b), ui.rssi, ui.channel);
            for (int i = 0; i < ui.ipv6_count; i++) printf("        IPv6 " IPV6STR "\n", IPV62STR(ui.ipv6[i]));
        } else {
            printf("Uplink: %s down\n", ui.name);
        }
    }
    pl_ts_status_t ts;
    pl_ts_get_status(&ts);
    if (!ts.running) {
        printf("Tailscale: not started%s\n", pl_settings_is_provisioned() ? "" : " (no WiFi configured)");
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
        if (ts.advertised_routes[0]) printf("           advertising %s\n", ts.advertised_routes);
        if (ts.auth_url[0]) printf("           log in at %s\n", ts.auth_url);
    }
    static const char *src[] = { "defaults", "stored", "last-known-good" };
    printf("Settings: %s\n", src[pl_settings_source()]);
    printf("Forwarding guard: %lu packet%s dropped\n", (unsigned long)pl_fwd_guard_drops(),
           pl_fwd_guard_drops() == 1 ? "" : "s");
    printf("Uptime %llu s, heap free %u internal / %u PSRAM (min internal %u)\n",
           (unsigned long long)(esp_timer_get_time() / 1000000),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    static const char *tasks[] = { "main", "pl_ts", "pl_wifi", "console", "sys_evt", "tiT", "httpd" };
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
    unsigned changes = 0;
    esp_err_t err = pl_settings_patch(patch, e, &changes);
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
        printf("Saved and applied:%s%s%s%s\n",
               (changes & PL_CHANGE_LIVE) ? " device" : "",
               (changes & PL_CHANGE_UPLINK) ? " WiFi (reconnecting)" : "",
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
            esp_err_t err = pl_settings_factory_reset();
            printf("Factory reset %s; rebooting\n", err == ESP_OK ? "done" : "partly failed (see the log)");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        } else {
            out("Usage: factory-reset yes   (erases everything, including the Tailscale node key)\n");
        }
    } else if (strcmp(line, "reboot") == 0) {
        out("Rebooting\n");
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
    } else {
        printf("Unknown command \"%s\"; try \"help\"\n", line);
        fflush(stdout);
    }
}

static void console_task(void *arg) {
    (void)arg;
    char *line = malloc(CONSOLE_LINE_MAX);
    if (!line) vTaskDelete(NULL);
    size_t len = 0;
    bool overflow = false;
    for (;;) {
        uint8_t c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) != 1) continue;
        if (c == '\r' || c == '\n') {
            out("\n");
            if (overflow) {
                printf("Line too long (max %d characters)\n", CONSOLE_LINE_MAX - 1);
                fflush(stdout);
            } else {
                line[len] = '\0';
                run(line);
            }
            memset(line, 0, CONSOLE_LINE_MAX);   /* may have held a password */
            len = 0;
            overflow = false;
            out("> ");
        } else if (c == 0x08 || c == 0x7f) {   /* backspace */
            if (len && !overflow) {
                len--;
                out("\b \b");
            }
        } else if (c == 0x03) {                /* Ctrl-C: drop the line */
            memset(line, 0, CONSOLE_LINE_MAX);
            len = 0;
            overflow = false;
            out("^C\n> ");
        } else if (c >= 0x20 && c < 0x7f) {
            if (len < CONSOLE_LINE_MAX - 1) {
                line[len++] = (char)c;
                char echo[2] = { (char)c, 0 };
                out(echo);
            } else {
                overflow = true;
            }
        }
        /* other control bytes and non-ASCII: ignored */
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
    if (xTaskCreate(console_task, "console", TASK_STACK, NULL, 2, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "Serial console ready; type \"help\"");
    return ESP_OK;
}
