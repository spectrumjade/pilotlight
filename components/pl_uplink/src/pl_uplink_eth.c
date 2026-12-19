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
#include <stdlib.h>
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
#include "pl_diag.h"
#include "pl_fwd_guard.h"
#include "pl_uplink.h"

static const char *TAG = "pl_eth";

/* ---- SPI transfers ----
 * The stock W5500 SPI code (wiznet_common) waits for every transfer by
 * polling, so the CPU spins while a whole frame crosses the bus (~0.5 ms at
 * 26 MHz), in the receive task and in whichever task sends. Through the exit
 * node every packet crosses the bus twice, and that time is taken from the
 * WireGuard work on the same core. Here transfers longer than the SPI FIFO
 * (64 bytes: frame data) wait on the transfer's interrupt instead, so the
 * task sleeps meanwhile; register accesses stay polled, which is faster for
 * a few bytes. Plugged in through the driver's custom_spi_driver hook (the
 * idea is ESPHome's).
 *
 * Even so, a register access costs ~20 us of ESP-IDF driver overhead for
 * ~1 us on the wire, and a frame needs about ten. The W5500 receives into a
 * 16 KB buffer (its maximum); a burst of more than ~12 full frames at
 * 100 Mbit/s overflows it before the board can read it out, and the chip
 * drops the rest. That limits forwarded TCP (exit node, subnet routes),
 * whose senders burst at the client's window: docs/DESIGN.md §3.2. */
#define SPI_POLL_MAX 64

typedef struct {
    spi_device_handle_t dev;
    SemaphoreHandle_t lock;
} eth_spi_t;

typedef struct {
    spi_host_device_t host;
    spi_device_interface_config_t devcfg;
} eth_spi_cfg_t;

static void *spi_init(const void *config) {
    const eth_spi_cfg_t *c = config;
    eth_spi_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    spi_device_interface_config_t dc = c->devcfg;
    dc.command_bits = 16;      /* W5500 frame: 16-bit address phase ... */
    dc.address_bits = 8;       /* ... then the 8-bit control phase */
    s->lock = xSemaphoreCreateMutex();
    if (!s->lock || spi_bus_add_device(c->host, &dc, &s->dev) != ESP_OK) {
        if (s->lock) vSemaphoreDelete(s->lock);
        free(s);
        return NULL;
    }
    int khz = 0;
    spi_device_get_actual_freq(s->dev, &khz);
    ESP_LOGI(TAG, "W5500 SPI at %d kHz", khz);
    /* The W5500 is alone on this bus: hold it for good, which spares each
     * transfer the bus lock (about 8 of 27 us for a register access). */
    spi_device_acquire_bus(s->dev, portMAX_DELAY);
    return s;
}

static esp_err_t spi_deinit(void *ctx) {
    eth_spi_t *s = ctx;
    spi_device_release_bus(s->dev);
    spi_bus_remove_device(s->dev);
    vSemaphoreDelete(s->lock);
    free(s);
    return ESP_OK;
}

static esp_err_t spi_xfer(eth_spi_t *s, spi_transaction_t *t, size_t len) {
    if (xSemaphoreTake(s->lock, pdMS_TO_TICKS(50)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = len > SPI_POLL_MAX ? spi_device_transmit(s->dev, t)
                                       : spi_device_polling_transmit(s->dev, t);
    xSemaphoreGive(s->lock);
    if (err != ESP_OK) ESP_LOGE(TAG, "SPI transfer failed: %s", esp_err_to_name(err));
    return err;
}

static esp_err_t spi_write(void *ctx, uint32_t cmd, uint32_t addr, const void *data, uint32_t len) {
    spi_transaction_t t = { .cmd = cmd, .addr = addr, .length = 8 * len, .tx_buffer = data };
    return spi_xfer(ctx, &t, len);
}

static esp_err_t spi_read(void *ctx, uint32_t cmd, uint32_t addr, void *data, uint32_t len) {
    /* Registers are read into the transaction itself, so that a DMA write
     * rounded up to 4 bytes can't overrun the caller's variable. */
    bool small = len <= 4;
    spi_transaction_t t = { .flags = small ? SPI_TRANS_USE_RXDATA : 0, .cmd = cmd, .addr = addr,
                            .length = 8 * len, .rx_buffer = small ? NULL : data };
    esp_err_t err = spi_xfer(ctx, &t, len);
    if (small && err == ESP_OK) memcpy(data, t.rx_data, len);
    return err;
}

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

static void noise_hold(void) {
    pl_diag_log_mute(STOP_NOISE, sizeof(STOP_NOISE) / sizeof(STOP_NOISE[0]), 2000);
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

/* The driver pins its receive task to the core that creates it
 * (ETH_MAC_FLAG_PIN_TO_CORE): create it from a short task on core 1, away
 * from tcpip and WiFi on core 0, so that it empties the W5500's small
 * receive buffer as soon as frames arrive. */
typedef struct {
    eth_w5500_config_t *w;
    eth_mac_config_t *m;
    esp_eth_mac_t *mac;
    TaskHandle_t caller;
} mac_new_t;

static void mac_new_task(void *arg) {
    mac_new_t *a = arg;
    a->mac = esp_eth_mac_new_w5500(a->w, a->m);
    xTaskNotifyGive(a->caller);
    vTaskDelete(NULL);
}

static esp_eth_mac_t *mac_new_on_core1(eth_w5500_config_t *w, eth_mac_config_t *m) {
    mac_new_t a = { .w = w, .m = m, .caller = xTaskGetCurrentTaskHandle() };
    if (xTaskCreatePinnedToCore(mac_new_task, "eth_mac_new", 4096, &a, 5, NULL, 1) != pdPASS) return NULL;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return a.mac;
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
        .clock_speed_hz = p->spi_khz * 1000,
        .queue_size = 20,
        .spics_io_num = p->cs,
    };
    /* Read by spi_init() during esp_eth_mac_new_w5500() below. */
    static eth_spi_cfg_t spi_cfg;
    spi_cfg = (eth_spi_cfg_t){ .host = ETH_SPI_HOST, .devcfg = dev };
    eth_w5500_config_t w5500 = ETH_W5500_DEFAULT_CONFIG(ETH_SPI_HOST, &dev);
    w5500.base.custom_spi_driver = (eth_spi_custom_driver_config_t){
        .config = &spi_cfg, .init = spi_init, .deinit = spi_deinit, .read = spi_read, .write = spi_write,
    };
    w5500.base.int_gpio_num = p->irq;
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.reset_gpio_num = p->rst;
    mac_cfg.flags |= ETH_MAC_FLAG_PIN_TO_CORE;   /* pinned to the creating core: */
    esp_eth_mac_t *mac = mac_new_on_core1(&w5500, &mac_cfg);   /* core 1 */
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
