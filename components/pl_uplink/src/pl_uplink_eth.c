/*
 * Ethernet uplink: a WIZnet W5500 on SPI, on boards that have one
 * (pl_board_get()->eth, found at start by pl_board_init()).
 *
 * Up = link up and an IPv4 address from DHCP. The driver and its interface
 * (default ifkey "ETH_DEF", which MicroLink looks for) are created the first
 * time Ethernet is enabled; turning it off stops the driver and the
 * interface goes down. The interface is created after the WiFi station's,
 * so lwIP, which tries interfaces newest first, sends traffic for a subnet
 * both are on over Ethernet.
 */
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_eth.h"
#include "esp_eth_mac_w5500.h"
#include "esp_eth_phy_w5500.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"
#include "pl_board.h"
#include "pl_fwd_guard.h"
#include "pl_uplink.h"

static const char *TAG = "pl_eth";

#define ETH_SPI_HOST  SPI2_HOST

typedef struct {
    pl_uplink_t base;
    const pl_board_eth_t *pins;
    SemaphoreHandle_t mux;             /* start / stop / reconfigure */
    esp_netif_t *netif;
    esp_eth_handle_t eth;
    esp_eth_netif_glue_handle_t glue;
    bool installed;
    bool running;
    volatile bool link;
    volatile bool got_ip;
    volatile uint32_t ip;              /* host byte order */
    volatile uint16_t mbps;
    volatile bool full_duplex;
    uint8_t mac[6];
    char hostname[64];
    pl_uplink_cb_t cb;
    void *cb_arg;
} eth_t;

static eth_t s_eth;

/* Stopping takes the interface down, and lwIP then asks the driver to drop
 * its IPv6 multicast filters, which the W5500 can't (it always passes IPv6
 * multicast): four error lines per group, from four components. Harmless,
 * so they are held back for a moment around a deliberate stop; any other
 * error from them still shows. */
static const char *const STOP_NOISE[] = { "w5500.mac", "esp_eth", "esp_eth.netif.netif_glue", "esp_netif_lwip" };
#define NOISE_TAGS (sizeof(STOP_NOISE) / sizeof(STOP_NOISE[0]))
static esp_log_level_t s_noise_level[NOISE_TAGS];
static esp_timer_handle_t s_noise_timer;

static void noise_restore(void *arg) {
    (void)arg;
    for (size_t i = 0; i < NOISE_TAGS; i++) esp_log_level_set(STOP_NOISE[i], s_noise_level[i]);
}

static void noise_hold(void) {
    if (!s_noise_timer) {
        esp_timer_create_args_t t = { .callback = noise_restore, .name = "pl_eth_log" };
        if (esp_timer_create(&t, &s_noise_timer) != ESP_OK) return;
    }
    if (!esp_timer_is_active(s_noise_timer)) {
        for (size_t i = 0; i < NOISE_TAGS; i++) {
            s_noise_level[i] = esp_log_level_get(STOP_NOISE[i]);
            esp_log_level_set(STOP_NOISE[i], ESP_LOG_NONE);
        }
    } else {
        esp_timer_stop(s_noise_timer);
    }
    esp_timer_start_once(s_noise_timer, 2000 * 1000);
}

static void notify(pl_uplink_cb_evt_t evt) {
    if (s_eth.cb) s_eth.cb(&s_eth.base, evt, s_eth.cb_arg);
}

/* Default event loop task: keep short, never block. */
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == ETH_EVENT) {
        if (!data || *(esp_eth_handle_t *)data != s_eth.eth) return;
        if (id == ETHERNET_EVENT_CONNECTED) {
            eth_speed_t speed = ETH_SPEED_10M;
            eth_duplex_t duplex = ETH_DUPLEX_HALF;
            esp_eth_ioctl(s_eth.eth, ETH_CMD_G_SPEED, &speed);
            esp_eth_ioctl(s_eth.eth, ETH_CMD_G_DUPLEX_MODE, &duplex);
            s_eth.mbps = speed == ETH_SPEED_100M ? 100 : 10;
            s_eth.full_duplex = duplex == ETH_DUPLEX_FULL;
            s_eth.link = true;
            ESP_LOGI(TAG, "Link up, %u Mbit/s %s duplex", s_eth.mbps, s_eth.full_duplex ? "full" : "half");
            esp_netif_create_ip6_linklocal(s_eth.netif);
        } else if (id == ETHERNET_EVENT_DISCONNECTED || id == ETHERNET_EVENT_STOP) {
            bool was_up = s_eth.got_ip;
            if (s_eth.link) ESP_LOGW(TAG, "Link down");
            s_eth.link = false;
            s_eth.got_ip = false;
            s_eth.ip = 0;
            if (was_up) notify(PL_UPLINK_CB_DOWN);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        const ip_event_got_ip_t *g = data;
        if (!g || g->esp_netif != s_eth.netif) return;
        bool was_up = s_eth.got_ip;
        s_eth.ip = ntohl(g->ip_info.ip.addr);
        s_eth.got_ip = true;
        ESP_LOGI(TAG, "Address " IPSTR, IP2STR(&g->ip_info.ip));
        notify(was_up ? PL_UPLINK_CB_ADDR : PL_UPLINK_CB_UP);
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_LOST_IP) {
        bool was_up = s_eth.got_ip;
        s_eth.got_ip = false;
        s_eth.ip = 0;
        if (was_up) notify(PL_UPLINK_CB_DOWN);
    } else if (base == IP_EVENT && id == IP_EVENT_GOT_IP6) {
        const ip_event_got_ip6_t *g = data;
        if (g && g->esp_netif == s_eth.netif) ESP_LOGI(TAG, "IPv6 address " IPV6STR, IPV62STR(g->ip6_info.ip));
    }
}

/* Driver, interface and handlers, once. Lock held. */
static esp_err_t install(void) {
    const pl_board_eth_t *p = s_eth.pins;
    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    spi_bus_config_t bus = {
        .mosi_io_num = p->mosi, .miso_io_num = p->miso, .sclk_io_num = p->sclk,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
    };
    err = spi_bus_initialize(ETH_SPI_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) return err;
    spi_device_interface_config_t dev = {
        .mode = 0,
        .clock_speed_hz = p->spi_mhz * 1000 * 1000,
        .queue_size = 20,
        .spics_io_num = p->cs,
    };
    eth_w5500_config_t w5500 = ETH_W5500_DEFAULT_CONFIG(ETH_SPI_HOST, &dev);
    w5500.base.int_gpio_num = p->irq;
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.reset_gpio_num = p->rst;
    esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&w5500, &mac_cfg);
    esp_eth_phy_t *phy = mac ? esp_eth_phy_new_w5500(&phy_cfg) : NULL;
    if (!mac || !phy) {
        if (mac) mac->del(mac);
        spi_bus_free(ETH_SPI_HOST);
        return ESP_ERR_NO_MEM;
    }
    esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    err = esp_eth_driver_install(&cfg, &s_eth.eth);
    if (err != ESP_OK) {
        phy->del(phy);
        mac->del(mac);
        spi_bus_free(ETH_SPI_HOST);
        return err;
    }
    /* The W5500 has no address of its own: the chip's Ethernet MAC (base + 3). */
    esp_read_mac(s_eth.mac, ESP_MAC_ETH);
    esp_eth_ioctl(s_eth.eth, ETH_CMD_S_MAC_ADDR, s_eth.mac);

    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    s_eth.netif = esp_netif_new(&ncfg);
    if (!s_eth.netif) return ESP_FAIL;
    s_eth.glue = esp_eth_new_netif_glue(s_eth.eth);
    if (!s_eth.glue) return ESP_FAIL;
    err = esp_netif_attach(s_eth.netif, s_eth.glue);
    if (err != ESP_OK) return err;
    if (s_eth.hostname[0]) esp_netif_set_hostname(s_eth.netif, s_eth.hostname);   /* DHCP option 12 */
    err = pl_fwd_guard_watch(s_eth.netif);
    if (err != ESP_OK) ESP_LOGE(TAG, "Forwarding guard: %s", esp_err_to_name(err));

    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_GOT_IP6, on_event, NULL));
    s_eth.installed = true;
    return ESP_OK;
}

/* Lock held. */
static void set_enabled(bool on) {
    if (on && !s_eth.running) {
        if (!s_eth.installed) {
            esp_err_t err = install();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "W5500 driver failed to start: %s", esp_err_to_name(err));
                return;
            }
        }
        esp_err_t err = esp_eth_start(s_eth.eth);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Ethernet failed to start: %s", esp_err_to_name(err));
            return;
        }
        s_eth.running = true;
        ESP_LOGI(TAG, "Ethernet on (MAC %02x:%02x:%02x:%02x:%02x:%02x)", s_eth.mac[0], s_eth.mac[1], s_eth.mac[2],
                 s_eth.mac[3], s_eth.mac[4], s_eth.mac[5]);
    } else if (!on && s_eth.running) {
        noise_hold();
        esp_err_t err = esp_eth_stop(s_eth.eth);
        if (err != ESP_OK) ESP_LOGW(TAG, "Ethernet stop: %s", esp_err_to_name(err));
        s_eth.running = false;
        ESP_LOGI(TAG, "Ethernet off");
    }
}

static esp_err_t eth_start(pl_uplink_t *u, const pl_settings_t *s) {
    (void)u;
    if (!s_eth.pins) return ESP_ERR_NOT_SUPPORTED;
    if (!s_eth.mux) s_eth.mux = xSemaphoreCreateMutex();
    if (!s_eth.mux) return ESP_ERR_NO_MEM;
    xSemaphoreTake(s_eth.mux, portMAX_DELAY);
    strlcpy(s_eth.hostname, s->device.hostname, sizeof(s_eth.hostname));
    if (!s->ethernet.enabled) ESP_LOGI(TAG, "Ethernet is turned off in the settings");
    set_enabled(s->ethernet.enabled);
    xSemaphoreGive(s_eth.mux);
    return ESP_OK;
}

static esp_err_t eth_stop(pl_uplink_t *u) {
    (void)u;
    if (!s_eth.mux) return ESP_OK;
    xSemaphoreTake(s_eth.mux, portMAX_DELAY);
    set_enabled(false);
    xSemaphoreGive(s_eth.mux);
    return ESP_OK;
}

static bool eth_is_up(const pl_uplink_t *u) {
    (void)u;
    return s_eth.running && s_eth.link && s_eth.got_ip;
}

static esp_netif_t *eth_get_netif(const pl_uplink_t *u) {
    (void)u;
    return s_eth.netif;
}

static void eth_get_info(const pl_uplink_t *u, pl_uplink_info_t *out) {
    memset(out, 0, sizeof(*out));
    out->name = "ethernet";
    out->up = eth_is_up(u);
    out->link = s_eth.running && s_eth.link;
    if (out->link) {
        out->link_mbps = s_eth.mbps;
        out->full_duplex = s_eth.full_duplex;
    }
    memcpy(out->mac, s_eth.mac, sizeof(out->mac));
    if (!s_eth.netif || !out->up) return;
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(s_eth.netif, &ip) == ESP_OK) {
        out->ipv4 = ntohl(ip.ip.addr);
        out->netmask = ntohl(ip.netmask.addr);
        out->gateway = ntohl(ip.gw.addr);
    }
    esp_ip6_addr_t addrs[LWIP_IPV6_NUM_ADDRESSES];
    int n = esp_netif_get_all_ip6(s_eth.netif, addrs);
    for (int i = 0; i < n && out->ipv6_count < PL_UPLINK_MAX_IP6; i++) out->ipv6[out->ipv6_count++] = addrs[i];
}

static void eth_set_event_cb(pl_uplink_t *u, pl_uplink_cb_t cb, void *arg) {
    (void)u;
    s_eth.cb = cb;
    s_eth.cb_arg = arg;
}

void pl_uplink_eth_reconfigure(const pl_settings_t *s) {
    if (!s_eth.pins || !s_eth.mux) return;
    xSemaphoreTake(s_eth.mux, portMAX_DELAY);
    set_enabled(s->ethernet.enabled);
    xSemaphoreGive(s_eth.mux);
}

void pl_uplink_eth_set_hostname(const char *hostname) {
    if (!s_eth.mux) return;
    xSemaphoreTake(s_eth.mux, portMAX_DELAY);
    strlcpy(s_eth.hostname, hostname, sizeof(s_eth.hostname));
    if (s_eth.netif) esp_netif_set_hostname(s_eth.netif, hostname);
    xSemaphoreGive(s_eth.mux);
}

bool pl_uplink_eth_present(void) {
    return s_eth.pins != NULL;
}

pl_uplink_t *pl_uplink_eth_get(void) {
    const pl_board_t *b = pl_board_get();
    if (!b->eth) return NULL;
    s_eth.pins = b->eth;
    s_eth.base = (pl_uplink_t){
        .name = "ethernet",
        .start = eth_start,
        .stop = eth_stop,
        .is_up = eth_is_up,
        .get_netif = eth_get_netif,
        .get_info = eth_get_info,
        .set_event_cb = eth_set_event_cb,
        .priv = &s_eth,
    };
    return &s_eth.base;
}
