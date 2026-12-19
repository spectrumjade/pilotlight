# Pilot Light — Design

Pilot Light is ESP-IDF firmware that turns an ESP32-S3 board into an always-on Tailscale
subnet router and/or exit node, configured at runtime through a web UI. The Tailscale protocol
stack is [MicroLink](https://github.com/CamM2325/microlink); Pilot Light is everything around it:
settings, uplink management, the web UI and API, firmware updates, recovery and provisioning.

Design priorities, in order: **(1) never lose remote reachability**, (2) never expose the device
on an interface it shouldn't answer on, (3) everything else.

---

## 1. Platform

| Item | Choice |
|---|---|
| ESP-IDF | **v6.1.1**, pinned in CI (`espressif/idf:v6.1.1`). |
| Board | Any ESP32-S3 with ≥ 8 MB flash and 8 MB **octal** PSRAM (modules …R8; Seeed XIAO ESP32-S3), one image for all. Octal or quad PSRAM is fixed at build time, so 2 MB (quad) boards would need a second image; on those the app only prints that the board isn't supported. Status LED: a plain one on **GPIO21, active-low** (XIAO) and NeoPixels on **GPIO48** and **GPIO38** (§9.5); BOOT button on **GPIO0** (a strapping pin, a normal input after reset). Console and Improv on the native USB Serial/JTAG port and on UART0, which many boards have on a second USB port. Boards are a Kconfig choice in `pl_board`. |
| Ethernet boards | **Waveshare ESP32-S3-ETH** (16 MB flash, 8 MB octal PSRAM): a WIZnet **W5500** on SPI (MOSI 11, MISO 12, SCLK 13, CS 14, INT 10, RST 9) and a NeoPixel on GPIO21. Same image: at start `pl_board` first checks that nothing else drives those pins, then asks the chip for its version register (`0x04`, with a pull-down on MISO), and only then treats the board as this one. About 0.1 s on boards without it. |
| MicroLink | Git submodule at `third_party/microlink`, pinned to the fork's `pilotlight` branch: upstream plus small, separately upstreamable patches (docs/MICROLINK.md). |
| Other components | `espressif/mdns` and `espressif/w5500` from the component registry (`components/pl_uplink/idf_component.yml`, locked in `dependencies.lock`). |
| UI | Preact + htm, vendored as pinned single-file ES modules in `ui/vendor/` (versions and SHA-256s in `ui/vendor/VERSIONS`). No Node toolchain: `tools/pack_ui.py` gzips `ui/` into a C table at build time. |

## 2. Repository layout

```
CMakeLists.txt            project; EXTRA_COMPONENT_DIRS = third_party/microlink/components
sdkconfig.defaults        target, PSRAM, lwIP, router, OTA rollback, coredump, watchdogs, mDNS,
                          clock
partitions.csv            §7.1
main/                     app_main (wiring), the LED/button loop, serial console + Improv
components/
  pl_core/                pure C, no ESP-IDF headers, host-tested: settings schema (JSON,
                          validation, merge-patch, migration), routes, IP/host/CSRF checks,
                          sessions, login rate limiter, password hashing helpers, log ring,
                          backoff, app-image header parser, boot decision + recovery ladder +
                          auto-revert, LED patterns + button holds, Improv framing,
                          DNS-over-HTTP parsing, clock decisions, network browser list,
                          choice of uplink
  pl_board/               board definitions, Ethernet board detection, LED and button drivers
  pl_settings/            NVS store (cur / lkg / prev / pend / revfrom), change events
  pl_uplink/              uplink manager, Ethernet (W5500), WiFi station + rescue AP,
                          forwarding guard, mDNS, network browser
  pl_ts/                  MicroLink manager task
  pl_exitdns/             DNS for clients using the device as their exit node
  pl_web/                 HTTP server, auth/sessions, REST API, embedded UI
  pl_ota/                 firmware upload, strict confirm, rollback detection
  pl_recovery/            boot counting, settings choice at boot, ladder, auto-revert,
                          rescue AP control, captive DNS, web self-check
  pl_time/                the wall clock (SNTP)
  pl_diag/                log capture, ping, TCP test, coredump access, loopback self-check
ui/                       index.html, app.js, app.css, favicon.svg; vendor/
test/host/                CMake + ctest, -fsanitize=address,undefined
tools/                    pl_ota_push.py, ci_build.sh, check_app_size.py, pack_ui.py
```

Dependency rule: `pl_core` includes no ESP-IDF headers. It uses cJSON (fetched in host builds)
and MicroLink's pure `ml_routes.c` for route parsing, so validation runs the same code MicroLink
runs. Everything ESP-specific is a thin shell around `pl_core`.

---

## 3. Architecture

### 3.1 Tasks and events

| Task | Owner | Job |
|---|---|---|
| `main` | `main` | after start-up: LED pattern and BOOT button, every 50 ms |
| `pl_ts` | `pl_ts` | the only caller of the MicroLink lifecycle; command queue, 1 Hz state poll |
| `pl_wifi` | `pl_uplink` | WiFi station: scan, connect, backoff |
| `w5500_tsk` | `espressif/w5500` | Ethernet frames in (only on boards with Ethernet, while it is on) |
| `pl_recovery` | `pl_recovery` | 1 Hz: auto-revert, ladder, LKG promotion, rescue AP, web self-check |
| `httpd` | `pl_web` | ESP-IDF HTTP server (one request at a time) |
| `console` | `main` | serial console and Improv on USB Serial/JTAG |
| `pl_dns` | `pl_recovery` | captive DNS, only while the rescue AP is on |
| `mdns` | `espressif/mdns` | mDNS responder and queries |
| `pl_mdns_scan` | `pl_uplink` | only while the network browser scans (stack in PSRAM) |
| `pl_exitdns` | `pl_exitdns` | DNS for exit-node clients (idle unless an exit node) |
| `pl_ota_ok` | `pl_ota` | only while new firmware is on probation |

Two `esp_event` bases on the default loop: `PL_SETTINGS_EVENT` (settings changed, with
`PL_CHANGE_*` bits) and `PL_UPLINK_EVENT` (`UP`, `DOWN`, `ADDR_CHANGED`). Handlers only hand off
(post a command, set a flag); lifecycle work happens on the owning task, never in a callback.

**Boot order** (`main/main.c`): log ring → banner → NVS → OTA state (`pl_ota_init`, so recovery
knows about a rollback) → board (LEDs, button, Ethernet detection: an Ethernet board counts as
provisioned without WiFi) → `pl_recovery_boot` (counts the boot and loads the settings it picks) →
admin password → netif and event loop → console → `pl_ts` → clock → uplink → mDNS → exit-node DNS → web server →
OTA confirm watcher → recovery task → LED/button loop.

### 3.2 Uplinks

`pl_uplink.h` defines a small interface (`start`, `stop`, `is_up` = link up and an IPv4 address,
`get_netif`, `get_info`, `set_event_cb`). The uplink manager keeps a priority-ordered list,
makes the one it picks the default netif, and posts `UP` / `DOWN` / `ADDR_CHANGED` (the active
uplink, or its address, changed). `pl_ts` reacts: first `UP` → `microlink_init` + `start`;
`ADDR_CHANGED` → `microlink_rebind()`; `DOWN` → nothing (MicroLink retries, and the recovery
ladder covers long outages).

Two implementations: **Ethernet** (on boards that have it) ahead of the **WiFi station**. Both run
at once; the other one stands by, connected. The first that is up is used, except that one coming
back up waits 10 s (`PL_UPLINK_HOLD_MS`) before it replaces a working one of lower priority, so a
cable plugged in or a switch restarting costs one switch, not several (`pl_core/pl_uplink_pick.c`).
With nothing else up it is used at once; failover to WiFi is immediate. Up means link and DHCP
address only, no reachability test. On the bench a pulled cable cost about 4.5 s of tailnet
traffic (MicroLink rebinding to WiFi), plugging it back in none.

- MicroLink finds "the LAN" by the default ifkeys `WIFI_STA_DEF` / `ETH_DEF`, so uplinks keep
  them, and the active uplink must stay the default netif (not the SoftAP). Setting it by hand
  also stops ESP-IDF from choosing one itself by `route_prio`.
- **Same subnet:** both uplinks usually sit on the same LAN. lwIP sends to an on-link address over
  the first matching interface in its list, newest first, so uplinks are started lowest priority
  first and Ethernet's interface comes before WiFi's. Traffic to the LAN (and forwarded subnet
  traffic) then leaves over Ethernet while it is up; replies to connections made to the WiFi address
  still leave over WiFi (ESP-IDF's source-address hook).
- **DNS servers follow the default netif** (`CONFIG_ESP_NETIF_SET_DNS_PER_DEFAULT_NETIF`); otherwise
  whichever uplink renewed its lease last would set them.

**Ethernet:** the W5500's driver and interface are created the first time Ethernet is enabled;
`ethernet.enabled = false` stops the driver (the interface goes down) and costs nothing at start.
MAC address: the chip's Ethernet MAC (`ESP_MAC_ETH`, base + 3); the W5500 has none of its own. While
on it costs about 9 KB of internal RAM (driver task, DMA buffers). Stopping it makes lwIP drop its
IPv6 multicast filters, which the W5500 can't (it always passes IPv6 multicast): those error lines
are held back for 2 s around a deliberate stop (`pl_diag_log_mute()`).

- **SPI** at 26.67 MHz (80 MHz / 3, ESPHome's default for the chip). The driver's own SPI code
  polls every transfer, so the CPU spins while a frame crosses the bus; `pl_uplink_eth.c` plugs in
  its own (`custom_spi_driver`), which waits for transfers over 64 bytes on their interrupt instead,
  and holds the bus for good (the W5500 is alone on it). Register accesses still cost about 20 µs of
  ESP-IDF driver overhead each, about ten per frame. The driver's receive task runs on core 1.
- The SPI driver stays in flash (`CONFIG_SPI_MASTER_ISR_IN_IRAM=n`): in IRAM it costs about 7 KB of
  internal RAM on every board and measured no faster. Its interrupt then waits out flash writes.
- **Forwarded traffic is slower than over WiFi.** The W5500 receives into a 16 KB buffer (its
  maximum, about 11 full frames), and the board needs roughly 0.5 ms to read each frame out. Bursts
  at 100 Mbit/s overflow the buffer and the chip drops the rest: of a burst of large pings, the
  board answers about 12 however long the burst is (over WiFi, 32 of 32). TCP connections that
  end at the device are unaffected (its own receive window keeps senders below that), but
  forwarded ones (exit node, subnet routes) burst at the client's window and lose packets: about
  2 Mbit/s through the exit node against 6 over WiFi on the same board. Ethernet stays preferred
  for its reliability and latency; TCP copes with the losses. Not pursued: sending pause frames
  (802.3x; the W5500 has no flow control, and whether a switch honours unnegotiated pause frames
  depends on the switch) and clamping the TCP window of forwarded connections (rewriting packets in
  the forwarding path, and a throughput cap of window ÷ round-trip time).

**WiFi station:** up to 8 networks, tried in list order. A hidden SSID is connected to directly;
visible ones only if a scan sees them. 30 s per attempt (association + DHCP). After every network
has failed, exponential backoff from 2 s to 60 s with ±20% jitter; a connection that lasted 60 s
resets it. Once connected it stays on that network. DHCP sends the hostname (option 12).

### 3.3 The MicroLink manager (`pl_ts`)

One task with a command queue (`UPLINK_UP`, `UPLINK_ADDR`, `UPLINK_DOWN`, `APPLY`, `APPLY_CTRL`,
`RESTART`). Applying Tailscale settings is a full `stop → destroy → init(new config) → start`
(MicroLink parses routes only in init). A failed `init` is retried after 30 s. When the control
server (host or Noise key) changes, MicroLink's `ml_peers` cache namespace is erased too; node
keys stay. Every second it snapshots state, IPs, DERP status, the login URL and the device's
MagicDNS name for the rest of the firmware (`pl_ts_get_status`).

MicroLink's state callback fires only for some states and runs on MicroLink's tasks, where
`microlink_stop()` is refused, so `pl_ts` polls `microlink_get_state()` instead.

### 3.4 The clock (`pl_time`)

lwIP's SNTP client keeps the system clock, on lwIP's own thread. It asks when the uplink comes up
(after up to 1 s), again after every outage, and then every hour; the crystal drifts well under 0.1 s
in between. Errors under 1 s are slewed, larger ones stepped. The clock runs on through a restart but
not a power cut.

- **Servers:** `time.cloudflare.com`, then `time.google.com`; or only `time.ntp_server` if set. NTP
  servers offered by DHCP are not used: a router with a wrong clock could break TLS.
- **Believed:** only an answer from the address asked, echoing the request's timestamp
  (`SNTP_CHECK_RESPONSE=2`; lwIP's default takes any packet), and no time from before the firmware was
  built (less a day, as the build time has no zone). After such an answer it asks again in a minute.
  NTP itself isn't authenticated.
- **Never needed:** timeouts, sessions and recovery use the time since start (`esp_timer`), which
  doesn't jump. Without a time server the device works, and logs count from the start.
- **Certificates:** their dates are checked (`MBEDTLS_HAVE_TIME_DATE`) only once the clock is set (fork
  patch P11), so a blocked time server can't keep the device off its relay. Issuer and host name are
  always checked.
- **WireGuard** handshake timestamps must never go back; MicroLink takes the later of the clock and its
  own stored counter.

---

## 4. Networking

### 4.1 Routes and exit node

Settings hold `routing.subnet_routes` and `routing.exit_node`, switched independently. `pl_core`
builds MicroLink's route string (`join(subnet_routes, ",")`, plus `0.0.0.0/0` for the exit node;
MicroLink then adds `::/0` itself) and validates it with MicroLink's own `ml_routes_parse()` /
`ml_routes_parse6()`. On top of MicroLink's rules:
- `0.0.0.0/0` and `::/0` are refused in `subnet_routes` (use `exit_node`).
- Host bits must be zero (MicroLink would silently clear them); the error offers the corrected
  prefix.
- At most 8 IPv4 (the exit node counts as one) and 8 IPv6; no duplicates.

The device takes its tailnet IPv6 address only when it advertises an exit node or an IPv6 route
(MicroLink's rule); with IPv4-only subnet routes it has none.

### 4.2 Build-time configuration (`sdkconfig.defaults`)

`ML_SUBNET_ROUTER=y`, `ML_ROUTER_IPV6=y` (NAT66, with `LWIP_HOOK_IP6_INPUT_DEFAULT`),
`ML_MAX_PEERS=64`, `ML_ADVERTISE_ROUTES=""`, `ML_ENABLE_CONFIG_HTTPD=n` (MicroLink's own web UI
off), `ML_OTA_ROLLBACK=n` with `BOOTLOADER_APP_ROLLBACK_ENABLE=y` (our confirm logic, §7.3),
`ML_CTRL_TLS_SUPPORT=y` (TLS compiled in, chosen at runtime), IPv6 with SLAAC, PSRAM, and every log
level compiled in so `device.log_level` can raise it at runtime, without per-tag levels
(`LOG_TAG_LEVEL_IMPL_NONE`): with them each log call below the level, compiled in by the dozen on
per-packet paths, took a lock and searched the tag list, about 10 µs, before being dropped (about
1 µs now). Only the global level works; known noise is muted with `pl_diag_log_mute()`. **No credentials anywhere**;
local build overrides go in the git-ignored `sdkconfig.local`. Defaults for an empty device are in
the `PL_DEFAULT_*` Kconfig options (hostname prefix, max peers, web toggles).

### 4.3 Tailscale settings → `microlink_config_t`

| Setting | MicroLink field |
|---|---|
| `device.hostname` | `device_name` |
| `tailscale.auth_key` (empty → interactive login) | `auth_key` |
| `tailscale.max_peers` (1–64) | `max_peers` |
| `tailscale.priority_peer` | `priority_peer_ip` |
| `tailscale.ctrl_host`, `ctrl_noise_key` | `ctrl_host`, `ctrl_noise_pubkey` |
| `tailscale.ctrl_transport` (`auto`/`tls`/`plain`) | `ctrl_transport` (fork patch) |
| `tailscale.streaming_map_fetch` | `streaming_map_fetch` |
| `tailscale.derp_region` (0 = automatic) | `derp_region` (fork patch) |
| `routing.*` | `advertise_routes`; `exit_dns_port` with the exit node (fork patch, §4.6) |
| `tailscale.port_mapping` | `port_mapping` (fork patch, §4.8) |

`ctrl_transport = auto` means plain HTTP on port 80 to Tailscale's own server (the Noise protocol
encrypts it anyway) and TLS on 443 to a custom server, since self-hosted servers usually sit behind
HTTPS. TLS session buffers are in PSRAM (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`). `derp_region` is a
fallback: when the control server assigns a home region, that wins.

### 4.4 Interface hygiene

- **IPv4 forwarding guard** (`pl_uplink/src/pl_fwd_guard.c`, an `LWIP_HOOK_IP4_INPUT` compiled into
  lwIP via `ESP_IDF_LWIP_HOOK_FILENAME`). On the interfaces we own on the LAN side (Ethernet, WiFi
  station and the rescue AP), an IPv4 packet is accepted only if it is addressed to that interface: its own
  address, a broadcast or multicast address, or anything while the interface has no address yet
  (DHCP). Anything else is an attempt to route through the device, including to its tailnet
  address, and is dropped and counted (`device.forwarding_guard_drops` in `/api/status`). The
  WireGuard netif isn't checked. Checking the destination before lwIP's NAPT keeps routed traffic
  working: NAPT replies are addressed to the device; injected packets are not.
- IPv6 has no equivalent hook: translated NAT66 replies and LAN-originated packets toward the
  tunnel look alike after translation. Accepted as a residual risk; peers' ACLs drop unsolicited
  non-tailnet sources.
- MicroLink enforces the tailnet policy (`ML_PACKET_FILTER_ENFORCE`): until the first policy
  arrives nothing inbound is accepted, and afterwards only what the policy allows, which includes
  the web UI on port 80.

### 4.5 Names

- **DHCP hostname** and **mDNS** on Ethernet and the WiFi station: `<hostname>.local`, and the web
  UI announced as `_http._tcp` under the hostname while `web.lan` is on (`pl_uplink/src/pl_mdns.c`).
  Not on the rescue AP; buffers in PSRAM; both follow hostname and web-access changes without a
  restart.
- **MagicDNS**: the device's name in the tailnet comes from the control server (MicroLink
  `microlink_get_self_dns_name()`) and can differ from the hostname setting (e.g. `-1` added for a
  duplicate). The web Host check accepts it (§6.2) and Status shows it.

### 4.6 DNS for exit-node clients

A Tailscale client that uses an exit node sends **all** its DNS to that node whenever the node's
capability version is 26 or later (MicroLink's is), as an HTTP POST of the raw query to
`/dns-query` on the node's PeerAPI address. Without a service there, such clients have no DNS
unless the tailnet has a global nameserver marked "Use with exit node".

`pl_exitdns` is that service: TCP port 8053 on the tailnet IPv4 address only, and only while the
device runs as an exit node. MicroLink advertises the port as the `peerapi4` service (fork patch).
Queries go over UDP to the DNS servers the active uplink got by DHCP, so names local to that network
resolve too: up to 3 tries in 4.5 s, alternating between two servers, then `504`, which the client
reports as SERVFAIL. 6 connections at a time; further ones wait, and an idle one gives way.
Truncated answers are passed on as they are (no retry over TCP).

As with Tailscale's PeerAPI, the packet filter lets every peer connect to this port, and the
service decides: a client is served only if the tailnet policy lets it reach `0.0.0.0` on TCP
port 53, which `autogroup:internet` includes; others get `403`. Counters are in `/api/status`
(`tailscale.exit_dns`).

### 4.7 The device's own LAN address, seen through its exit node

A client using the device as exit node (or as router for its LAN) can reach the LAN's other hosts,
but not the device at its own LAN address. lwIP picks the interface for a reply by its source
address (ESP-IDF's `ip4_route_src_hook`), so the answer leaves over the uplink toward the router
instead of going back into the tunnel. Use the tailnet address or MagicDNS name.

### 4.8 Direct connections and NAT

Peers talk through a Tailscale relay (DERP) until a direct path answers a probe (DISCO). MicroLink
offers its peers these addresses, and probes all of theirs, every 15 s while relayed:

- **LAN address**, for peers on the same network.
- **Public IPv6 address**, if the network has IPv6. No NAT is involved: both ends' firewalls open
  when both send, so this is the path that usually works behind a difficult IPv4 NAT.
- **Public IPv4 address and port** from STUN. Useless if the NAT picks a different port per
  destination (logged as `Symmetric NAT detected`). The public address with port 51820 is then
  offered too, which works if the router forwards UDP 51820 to the device.
- **A port the router forwards**, if it grants one. MicroLink asks the default gateway for UDP 51820
  (or another external port if that is taken) by PCP, then NAT-PMP, then UPnP. This works behind a
  difficult IPv4 NAT. Only the gateway's answers count, and a router that has no public address
  itself (double NAT) is not used. Leases last 2 h and are renewed every 15 min, so a restarted
  router is asked again. The port is given back when MicroLink stops; after a power cut the lease
  runs out. Only the WireGuard/DISCO socket is reachable through the port. Status shows it as "Router
  port". On by default; the setting `tailscale.port_mapping` turns it off.

An address a peer's probe arrives from is tried as well. With a difficult NAT at both ends, no IPv6
and no forwarded port, traffic stays relayed.

### 4.9 Network browser

Lists the devices that announce services over mDNS, one row per host (`pl_uplink/src/pl_mdns_scan.c`,
the list itself in `pl_core/pl_netbrowse.c`). Only on request; nothing is browsed in the background.

A scan takes about 20 s on a busy network: which service types are there (`_services._dns-sd._udp`, plus
a few common ones for devices that don't answer that), then each type for 2 s, then single queries for
hosts and addresses the answers left out (at most 32 of each, 8 hosts per type). Queries start 200 ms
apart: sent in bursts, many multicast queries never reach the network. Results appear as they arrive and
stay until the next scan or restart, in PSRAM: at most 128 hosts, 16 services each, 64 types; `truncated`
says when a host or service didn't fit. The number of answers per type isn't limited.

Only hosts on the active uplink's network segment show up, and multicast gets lost on WiFi, so a scan can
miss some, and two scans in a row differ (on a network with about 135 Matter entries, 51 to 97 devices).
Names are whatever a device sends: invalid UTF-8, control and text-direction characters
become `?`. The UI links web pages by address, since `.local` names don't resolve over the tailnet. TXT
records aren't read.

---

## 5. Settings

### 5.1 Storage

NVS (default `nvs` partition), namespace `pl_cfg`, each a JSON document including secrets:

| Key | Content |
|---|---|
| `cur` | the current settings |
| `lkg` | last-known-good settings |
| `prev` | the settings before a change that is on trial (§8.1) |
| `pend` | the trial record: what it waits for and the time left (saved every 10 s) |
| `revfrom` | the settings recovery last moved away from (offered for restore) |

Namespace `pl_sys` (not touched by settings changes, imports or reverts; erased by factory reset):
`auth` (admin password hash), `ap_psk` (rescue AP password), `boot_fail` (failed-start count),
`no_count` (one-shot: the next boot is not counted), `kr` (cached K and R, §8.2), `last_ev` (last
recovery event, for the UI), `ota_pend` / `ota_last` (firmware update tracking, §7).

MicroLink's own namespaces: `microlink` (node keys), `ml_peers` (peer cache), `ml_config`
(unused). We never write them, except erasing `ml_peers` on a control-server change and
everything on factory reset.

JSON rather than packed structs: migrations become tree edits that are easy to host-test, the
version is explicit, and export/import reuse the same code. Each `nvs_set_blob` + commit is
atomic per key; multi-key updates are ordered so a crash at any point leaves a recoverable state
(`prev` and `pend` before `cur`).

If `cur` can't be loaded (corrupt, or from newer firmware), the device runs on `lkg`, else on
defaults (unprovisioned).

### 5.2 Schema (version 1)

```jsonc
{
  "v": 1,
  "device":   { "hostname": "pilotlight-a1b2c3",       // RFC 1123 label; default <prefix>-<MAC>
                "led": true, "log_level": "info" },    // none|error|warn|info|debug|verbose
  "wifi":     { "networks": [                          // 0–8, priority = order
                  { "ssid": "Home", "password": "<secret>", "hidden": false } ],
                "country": "01",                        // ISO 3166 or "01" (worldwide)
                "tx_power_dbm": 0 },                    // 0 = default, else 2–20
  "ethernet": { "enabled": true },                     // only used on boards with Ethernet
  "tailscale":{ "auth_key": "<secret>",                // "" = interactive login
                "ctrl_host": "",                        // "" = Tailscale
                "ctrl_noise_key": "",                   // 64 hex, required iff ctrl_host set
                "ctrl_transport": "auto",               // auto|tls|plain
                "streaming_map_fetch": false,
                "port_mapping": true,                   // ask the router for a port (§4.8)
                "derp_region": 0,                       // 0 = automatic, else 1–999
                "max_peers": 64,                        // 1–64
                "priority_peer": "" },                  // "" or IPv4 in 100.64.0.0/10
  "routing":  { "subnet_routes": ["192.168.1.0/24"], "exit_node": false },
  "web":      { "lan": true, "tailnet": true,          // not both off
                "extra_hosts": [] },                    // extra Host-header names, ≤ 4
  "recovery": { "ml_restart_after_s": 300,             // 60–86400
                "reboot_after_s": 900,                  // 120–86400, > ml_restart_after_s
                "reboot_after_max_s": 3600,             // ≥ reboot_after_s, ≤ 7 days
                "lkg_after_failed_boots": 3,            // K: 1–20
                "rescue_after_failed_boots": 4,         // R: ≥ K, ≤ 50
                "revert_window_s": 180,                 // 60–1800
                "lkg_promote_after_s": 600,             // 60–86400
                "healthy_after_s": 60 },                // 10–3600
  "ota":      { "confirm_timeout_s": 300 },             // 60–1800
  "time":     { "ntp_server": "" }                      // host name or IPv4; "" = public servers (§3.4)
}
```

Rules:
- **Every write is validated** (`pl_settings_validate()` in `pl_core`), returning
  `[{path, message}]` so the UI can mark each field. WiFi passwords are 8–63 printable characters,
  64 hex digits or empty; SSIDs 1–32 bytes and unique; routes per §4.1. Unknown fields are errors.
- **Writes are JSON merge-patches** (RFC 7396) against the current settings: migrate → validate →
  classify (§5.3) → apply.
- **Secrets** (`wifi.networks[].password`, `tailscale.auth_key`) are never returned by the API;
  reads show `{"set": true|false}`. A secret that is absent, or sent back in that form, keeps the
  stored value (WiFi entries are matched by SSID, so reordering keeps each password). `""` or
  `null` clears it; a string sets it.
- **Migration:** `pl_settings_migrate()` applies `v1→v2→…` steps in order (none yet). A document
  with a newer `v` than the firmware is refused.
- **Export:** `POST /api/settings/export {"include_secrets": bool}`; with secrets it also needs
  `password` (the admin password). Never includes the admin password hash, `ap_psk` or node keys.
  **Import** replaces the whole document by the same path as a patch; secrets it omits keep their
  current values.

### 5.3 Change classes

| Class (`PL_CHANGE_*`) | Fields | Applied by | Safety net |
|---|---|---|---|
| `LIVE` | `device.led`, `device.log_level`, `recovery.*`, `ota.*`, `time.*` | in place | none needed |
| `TS` (+ `TS_CTRL`, `HOSTNAME`) | `tailscale.*`, `routing.*`, `device.hostname` | `pl_ts` reinit (+ drop peer cache; DHCP/mDNS name) | auto-revert unless Tailscale reconnects |
| `UPLINK` | `wifi.*` | WiFi reconnect; `pl_ts` rebinds | auto-revert unless Tailscale reconnects |
| `ETH` | `ethernet.*` | Ethernet started or stopped; the active uplink may change | auto-revert unless Tailscale reconnects |
| `WEB` | `web.*` | next request; mDNS service | auto-revert unless confirmed over the web |

Auto-revert (§8.1) applies to changes made over the web API. Changes from the serial console,
Improv and the first-setup page are local (someone is at the device) and apply without a trial.

---

## 6. Web server and API

### 6.1 Interface policy

One `esp_http_server` on port 80, dual-stack. Each connection is classified by its **local**
address, first in `open_fn` (before any HTTP parsing; refused sockets are closed) and again on
every request, since addresses and settings change during keep-alive:

| Local address | Class | Allowed |
|---|---|---|
| tailnet IPv4 or IPv6 | `TAILNET` | when `web.tailnet` |
| the IPv4 or any IPv6 address of an uplink that is up (active or standing by) | `LAN` | when `web.lan` |
| the rescue AP (192.168.4.1) | `RESCUE` | while the AP is on |
| loopback | `LOOPBACK` | only `GET /api/health` (self-checks) |
| anything else | — | never |

On `RESCUE`, a GET for any other Host (and not under `/api/`) gets a `302` to
`http://192.168.4.1/`, which makes phones open their captive-portal sheet.

### 6.2 Request checks, in order

1. **Interface policy** (above): `403` and close.
2. **Host header** (DNS-rebinding protection, `pl_core/pl_webcheck.c`): an IP literal equal to the
   local address the request arrived on (IPv4, `[IPv6]` including IPv4-mapped, optional port, no
   zone IDs), or a known name: the hostname, `<hostname>.local`, the device's MagicDNS name (full
   and first label), or a `web.extra_hosts` entry. Case-insensitive, trailing dot ignored.
   Otherwise `421 Misdirected Request`.
3. **Authentication:** `POST /api/login {password}` returns an opaque 128-bit session token; every
   other call needs `Authorization: Bearer <token>`. Sessions live in RAM (at most 4; 30 min idle,
   12 h absolute); a restart logs everyone out. The UI keeps the token in `sessionStorage`. Chosen
   over Basic auth so the password isn't sent with every request over plain HTTP on the LAN. On the
   rescue AP of an unprovisioned device, the setup endpoints need no session (§9.2).
4. **CSRF:** every non-GET request needs `X-PilotLight: 1`, and a body needs
   `Content-Type: application/json` (firmware uploads: `application/octet-stream`). Cross-site
   pages can't send either without a CORS preflight, which is never answered.
5. **Login rate limit** (`pl_core/pl_ratelimit.c`): per source (IPv4 address or IPv6 /64), 5 free
   failures, then a lockout of 2^n s up to 300 s, forgotten after 15 min; and globally, 30 failures
   in a minute lock all logins for 60 s. A 16-slot LRU table holds the state.
6. **Response headers:** `X-Frame-Options: DENY`, `Content-Security-Policy: default-src 'self';
   frame-ancestors 'none'`, `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer`.
   API responses `Cache-Control: no-store`; static files `no-cache` with an `ETag` (content hash
   made at build time), so a firmware update can't leave a stale UI.

**Admin password:** on first boot, 16 random characters without lookalikes, printed once on the
serial console with `printf` (never through the log ring the API serves). Stored as
PBKDF2-HMAC-SHA256 (10,000 iterations, 16-byte salt) in `pl_sys/auth`; a login check takes ~90 ms
with our own loop on the SHA peripheral (`pl_pbkdf2`; mbedTLS 4's takes 0.9 s).
Chosen on the setup page or through the one-time link of a USB install (§9.3), changed in the UI
(needs the old one), or replaced with `password reset` on the console. Without usable NVS a temporary one is printed on every boot.

### 6.3 REST API

All JSON. Errors are `{"error": "..."}`, or `422 {"errors": [{path, message}]}` for settings.

| Method & path | Purpose |
|---|---|
| `GET /api/health` | `{ok, ts_state, uptime}`; no session. On the rescue AP also `setup`, `provisioned`, `lan_ip`, `ssid`, `auth_url` for the setup page. |
| `POST /api/login`, `POST /api/logout` | sessions |
| `GET /api/status` | `device` (hostname, `board`, `ethernet` (the board has it), uptime, `time_ms` (UTC since 1970, null until the clock is set), `time_synced_ago_s`, reset reason, heap, forwarding-guard drops, connection class), `firmware` (§7.2), `tailscale` (state, `connected_for_s`, `not_connected_for_s` (while the uplink is up), IPv4/IPv6, `dns_name`, `login_url`, DERP region id/name/connected, advertised routes, `port_mapping` `{method, ip, port}` or null, `exit_dns` counters, peers `[{name, ip, online, direct}]`), `uplink` (the active one, or WiFi when none is up: type, up, active, addresses; WiFi: SSID, BSSID, RSSI, channel; Ethernet: link, `mbps`, `full_duplex`, `mac`), `uplinks` (each of them, in priority order, the same fields), `recovery` (failed boots, boot settings, safe mode, pending trial, LKG state, last event, reboot countdown, rescue AP with SSID/password/clients) |
| `GET /api/settings` | current settings, secrets redacted |
| `PATCH /api/settings` | merge-patch → `{applied, changes, revert_in_s?, needs_confirm?}`; `409` while another change is on trial |
| `POST /api/settings/confirm` | keep the change on trial now |
| `POST /api/settings/revert` | undo it now |
| `POST /api/settings/restore-reverted` | re-apply `revfrom`, with a new trial |
| `POST /api/settings/export`, `/import` | §5.2 |
| `POST /api/recovery/restore` | `{from: "cur"\|"lkg"\|"revfrom"}`: restart with that stored copy (safe mode) |
| `POST /api/rescue-ap` | `{on: bool}` |
| `POST /api/setup` | first setup, §9.2 |
| `POST /api/first-password` | `{setup, password}` → a session, as login; no session needed. `setup` is the one-time token of §9.3; `403` if it is wrong, used or expired. |
| `POST /api/password` | `{old, new}` (new: 10–64 characters) |
| `GET /api/wifi/scan` | `{networks: [{ssid, rssi, channel, auth}]}` |
| `GET /api/derp-regions` | `{regions: [{id, code, name, avoid}]}` from the current DERP map |
| `POST /api/diag/ping` | `{host, count ≤ 10}` → per-reply RTT |
| `POST /api/diag/tcp` | `{host, port, timeout_ms ≤ 10000}` → `{ok, ms, errno}` |
| `POST /api/diag/network`, `GET /api/diag/network` | start a network scan (§4.9; a running one goes on; `409` without an uplink) / its state. Both answer `{running, done, total, age_s, truncated, devices: [{name, ipv4, ipv6, services: [{type, name, port}]}]}`; `done` of `total` service types, `age_s` null until finished |
| `GET /api/logs?after=<seq>` | `{lines: [[seq, text, uptime_ms]…], next, more, boot_ms}`, ≤ 300 lines. `boot_ms` + `uptime_ms` is the time of a line; `boot_ms` is null until the clock is set. |
| `GET /api/coredump/info`, `GET /api/coredump`, `DELETE /api/coredump` | summary / raw download / erase |
| `GET /api/ota`, `POST /api/ota` | firmware info / upload (§7) |
| `POST /api/reboot` | `{}` |
| `POST /api/factory-reset` | `{"confirm": "factory-reset"}` |

Ping and the TCP test run in the server task and block it (ping ≤ 10 probes, TCP ≤ 10 s); acceptable for an
admin page.

### 6.4 UI

A single page with hash routing: **Status · Settings (Device, WiFi, Ethernet (only on boards
with it), Tailscale, Routing, Web access, Recovery, Password, Backup) · Diagnostics (Network, Ping, TCP test, Logs, Crash report) ·
Firmware · System**. It polls `/api/status` every 2 s. Status shows each uplink, as in use or standing by. A banner on every page shows a change on
trial with its countdown (*Keep it* / *Undo now*), and a pointer to Status while Tailscale waits
for a login; Status shows the login button and link. Web-access changes are confirmed by the UI
itself 1.5 s after saving, so if the page can no longer reach the device the change is undone.
On the rescue AP of an unprovisioned device the UI shows the setup page instead (§9.2). The
layout works down to phone width. About 30 KB gzipped, served from flash.

---

## 7. Firmware updates

### 7.1 Partition table (8 MB)

```
nvs        data nvs       0x9000    64 KB   settings ×5, MicroLink keys + peer cache
otadata    data ota       0x19000    8 KB
phy_init   data phy       0x1B000    4 KB
nvs_keys   data nvs_keys  0x1C000    4 KB   reserved for NVS encryption
ota_0      app  ota_0     0x20000  3.5 MB
ota_1      app  ota_1     0x3A0000 3.5 MB
coredump   data coredump  0x720000 128 KB   ELF, all tasks
(0x740000–0x800000, 768 KB, left free: room for a log partition or larger slots)
```

No factory app. `tools/check_app_size.py` fails the build (and CI) when the app exceeds 85% of a
slot; the image is about 1.2 MB.

### 7.2 Upload

`POST /api/ota` with the image as the body goes into the other slot:
1. Refused up front: a size outside 288 bytes…slot size (`413`), or running firmware that is still
   on probation (`409`: the other slot is its fallback).
2. The first 288 bytes are checked before flash is touched (`pl_core/pl_appimg.c`): image magic,
   chip ESP32-S3, an app description, `project_name == "pilotlight"` (`?force=1` skips only the
   project check). Otherwise `422` with a reason.
3. `esp_ota_begin(part, size)` erases the range up front, then the body streams in.
4. `esp_ota_end()` verifies segment checksums and the appended SHA-256 → set boot partition →
   `pl_sys/ota_pend` = {version, ELF SHA-256} → `200` → restart (not counted as a failed boot).

A client that stalls for 20 s or disconnects abandons the upload. The server handles one request
at a time, so the UI waits during an upload (about 10 s for 1.2 MB). `GET /api/ota` and
`firmware` in `/api/status` report the running slot and version, ELF SHA-256, probation state
(`pending_verify`, `confirm_left_s`, `confirm_waiting_for`), the other slot's version, upload
progress and `last_update` {result: confirmed | rolled_back, version}.

### 7.3 Strict confirm

New firmware boots in `PENDING_VERIFY` (MicroLink's own confirm is compiled out). The `pl_ota_ok`
task marks it valid only when, at the same moment:
1. Tailscale has been `CONNECTED` for 10 s (on an unprovisioned device, which can't connect: the
   web server has answered for 60 s);
2. a loopback `GET /api/health` returns 200 (lwIP, the HTTP server and our handlers work);
3. free internal heap is above 40 KB.

The probation state is read from flash once, in `pl_ota_init()`, and kept in RAM
(`pl_ota_pending()`): ESP-IDF maps the otadata partition for each read without reference counting,
so reads from two tasks at once can panic.

If `ota.confirm_timeout_s` passes first, it logs what it was waiting for and restarts. **Any
restart during probation (a crash, the watchdog, a power cut) makes the bootloader boot the
previous firmware.** On that boot, `pl_ota_init()` finds `ota_pend` naming the now-invalid image,
logs the rollback and records `last_update = rolled_back`; that boot isn't counted as failed.
Recovery's reboot rungs wait while firmware is on probation.

### 7.4 `tools/pl_ota_push.py`

Python standard library only. `PL_PW=… pl_ota_push.py --image build/pilotlight.bin host…`
(`--password-env` names the variable; the password is never an argument). Per host: log in →
status (skip if it already runs this image, compared by ELF SHA-256; refuse if on probation) →
upload → follow the restart until the image is confirmed (OK), rolled back (ROLLED-BACK) or
`--wait` passes (FAILED). One host at a time, stopping at the first failure unless
`--keep-going`; `--parallel N` updates N at once. Exit status 0 only if every host is OK. Hosts
may be IPv4, IPv6 or any name the device accepts.

---

## 8. Recovery

The logic is pure and host-tested with simulated time (`pl_core/pl_ladder.c`: boot decision,
ladder, auto-revert); `pl_recovery` is the shell (NVS, the 1 Hz task). Every settings write goes
through `pl_recovery_apply()`.

### 8.1 Auto-revert of risky changes

For a `TS`, `UPLINK` or `WEB` change made over the web on a provisioned device:
1. Store `prev` = the current settings and `pend` = {what it waits for, window}; then `cur` = the
   new settings, and apply them.
2. **Kept** when it proves itself within `recovery.revert_window_s`: for `TS`/`UPLINK`/`ETH`,
   Tailscale reconnects after the change (a connection that started after it, or, since MicroLink
   can stay connected through a WiFi reconnect or a switch of uplink, the uplink came back or
   another took over after the change and Tailscale has been connected for 15 s since). A change
   that leaves the uplink in use alone (the WiFi settings while on Ethernet, Ethernet while on WiFi)
   is kept once that uplink has stayed in use, with Tailscale connected, for 15 s: reachability
   never depended on it, and the WiFi settings only get tested when Ethernet fails. For `WEB`,
   `POST /api/settings/confirm` arrives. Then `prev` and `pend` are deleted.
3. **Undone** otherwise: `cur` → `revfrom`, `prev` → `cur`, record `last_ev`, and restart (not
   counted as failed). The UI offers to restore the undone settings, with a new trial.
4. A restart during the window resumes it with the remaining time.

One change on trial at a time: another risky patch gets `409`; `LIVE` changes still apply. A
local change (console, Improv, setup page) ends any trial.

### 8.2 Boot decision

`boot_fail` counts consecutive failed starts: it is incremented as the first NVS write of each
boot and cleared once the device is Healthy (connected for `healthy_after_s`). Not counted: a boot
after a deliberate restart (API, console, revert, firmware install, restore), after a firmware
rollback, or after a reset from the USB port (someone is at the bench; flashing would otherwise
count). K (`lkg_after_failed_boots`) and R (`rescue_after_failed_boots`) are cached in `pl_sys/kr`
so the decision doesn't need to parse settings, which might be what crashes.

| Failed starts before this one | Settings | Rescue AP |
|---|---|---|
| < K | current | only if unprovisioned |
| = K | the settings before the change on trial, if there is one; else last-known-good, if it differs (old `cur` → `revfrom`) | if there was nothing to fall back to |
| > K, < R | as stored (now the fallback) | |
| ≥ R | as stored | on |
| ≥ R + 2 | **safe mode**: defaults in RAM, stored settings untouched | on |

Safe mode has no WiFi settings, so the rescue AP is the way in (Ethernet, on boards with it,
still works). The UI shows it and offers
`POST /api/recovery/restore` from `cur`, `lkg` or `revfrom` (restart, count cleared); any settings
write also leaves safe mode.

**Last-known-good:** the current settings are copied to `lkg` once Tailscale has stayed connected
for `lkg_promote_after_s` with no change on trial. A new device has no LKG until then.

### 8.3 Ladder (while running)

- **Rung 1:** Tailscale not connected for `ml_restart_after_s` while the uplink is up → restart
  MicroLink (at most once per that interval).
- **Rung 2:** not connected for `reboot_after_s × 2^failed`, capped at `reboot_after_max_s` →
  restart the device (counted as failed). The backoff means a day-long ISP outage costs about one
  restart an hour.
- Repeated failed starts then lead to the boot decision above (LKG, rescue AP, safe mode).

The ladder pauses while unprovisioned, while Tailscale waits for the user (`NEEDS_LOGIN`,
`AUTH_FAILED`: a restart would only lose the login link), while a change is on trial, and while new
firmware is on probation. Restarts are deferred during a firmware upload and while anyone is joined
to the rescue AP.

### 8.4 Watchdogs and crash data

- Task watchdog (30 s, panic), interrupt watchdog and brownout detector on. Besides the idle tasks,
  the watchdog watches our own loops: `pl_ts`, `pl_wifi` (its long waits are cut into 5 s slices),
  `pl_recovery` and the LED/button loop. A deadlock among them panics and restarts.
- The HTTP server sits in `select()` and can't be watched that way: `pl_recovery` requests
  `/api/health` over loopback every 60 s (not during an upload); three failures in a row restart
  the device, counted as failed, with `last_ev` saying why.
- Panics restart. Coredumps go to flash in ELF format (CRC32); the reset reason and any crash
  report show in the UI, with download and erase.
- Logs: a 64 KB ring in PSRAM (~800 lines) fed by an `esp_log_set_vprintf` hook that still prints
  everything; served by `/api/logs`, lost on restart. Each line keeps the uptime it was logged at, so the
  UI can show the time of every line once the clock is set, also of those logged before (local time on
  the page, UTC in the download). The console keeps milliseconds since start.

---

## 9. Provisioning, rescue and local controls

### 9.1 Rescue access point

- **When:** the device is unprovisioned, i.e. has no way onto the network (no WiFi settings, and no
  Ethernet or Ethernet turned off); on a board with Ethernet but no WiFi settings, once no uplink
  has been up for 20 s (the cable is out; `pl_setup_ap_wanted()`); the boot decision says so (§8.2);
  BOOT held 5 s; `POST /api/rescue-ap`; console `rescue-ap on`. A device with WiFi settings gets
  only the last four, also with Ethernet.
- **What:** `PilotLight-XXXX` (the last two MAC bytes), WPA2 with a per-device random 12-character
  password (`pl_sys/ap_psk`), printed on the serial console at every boot and shown on the Recovery
  page. Up to 4 clients, 192.168.4.1/24. Mode APSTA: the station keeps trying meanwhile; the AP
  follows the station's channel and station scans briefly disturb it.
- **Captive portal:** DHCP offers the device as router and DNS (phones only show the portal sheet
  when they have a gateway); the `pl_dns` task answers every A query with 192.168.4.1; HTTP
  redirects as in §6.1. The forwarding guard keeps AP clients to the device itself.
- **Off:** a setup or recovery AP turns off once Tailscale has been connected for 60 s. A setup AP
  also turns off once WiFi has been up for 60 s and nobody has been joined to it for 60 s (WiFi set
  over Improv or the console, or the person who used the setup page has left); someone still
  joined keeps it on while Tailscale waits for a login. A recovery AP keeps the Tailscale rule
  only, since working WiFi says nothing about what failed (`pl_rescue_ap_off_in()` in
  `pl_core/pl_ladder.c`). A manual AP turns off after 30 min with nobody joined. Manual activation
  isn't kept across a restart.

### 9.2 First setup

On the rescue AP of an unprovisioned device (and, on a board with Ethernet, of one with no WiFi
settings while nobody has chosen the admin password yet), `/api/health` says `setup: true` and the UI shows
*Set up this device*: WiFi network (with a scan), WiFi password, optional Tailscale auth key and
hostname, and the **admin password** (≥ 10 characters). `POST /api/setup` and `/api/wifi/scan`
need no session there. The page then follows progress through `/api/health` (WiFi address,
Tailscale state, login link). Once provisioned, the AP serves the normal UI with login.

### 9.3 Improv Serial

Improv Serial v1 on both serial ports (§9.4), shared with the console: frames are recognised by
their `IMPROV` header and everything else goes to the console. Supported: get state, get device
info, get WiFi networks, get network state, and send WiFi settings (the network goes first in the
list; the reply is the device's URL once WiFi is connected, also while Ethernet is in use, or
"unable to connect" after 45 s). The URL is the active uplink's address, so a board with only a
cable reports one too. ESP Web Tools
asks for the network state every few seconds while its menu is open; if WiFi or the URL has changed
since the last answer, a new current state goes out with it, so the menu follows (e.g. after an
update, when the first question comes while WiFi is still connecting). Improv carries only WiFi, so
the Tailscale login and admin password are set on the web page it points to.

**First password.** While the admin password is a generated one (first boot, `password reset`), the
URL is `http://<lan-ip>/#/welcome/<token>`, where the UI asks for a new password and then logs in;
ESP Web Tools opens it as *Visit Device*. The token is 128 random bits, kept in RAM, given out only
over USB and never logged. It ends when a password is set, at a restart, or an hour after it was last
given out. In the URL's fragment it isn't part of any request but the one that uses it. Whoever holds
the USB port could also run `password reset`, so the link grants nothing new. Once someone has chosen
a password the URL is plain `http://<lan-ip>/`.

 Parser and frame
builder are pure (`pl_core/pl_improv.c`) and host-tested.

### 9.4 Serial console

On the native USB Serial/JTAG port and on UART0 (115200 baud); output goes to both, each has its own
input line. Line-based: `help`, `status`, `settings` (secrets redacted), `set <json
merge-patch>` (validated and applied like the API, without a trial), `password reset`,
`rescue-ap on|off`, `reboot`, `factory-reset yes`. It asks for no password: whoever holds the USB
port can reflash the device anyway. It never prints secrets, and `set` lines are not logged.

### 9.5 Button and LED

BOOT (GPIO0; holding it *during reset* enters the ROM bootloader, as on any ESP32): released after
5–15 s → rescue AP on; after ≥ 15 s → factory reset. A press already held at boot is ignored until
released. The LED gives feedback while held.

Most boards can't be told apart (same chip), so all the usual LED pins are driven: a plain LED on
GPIO21 and NeoPixels on GPIO48 and GPIO38, dimmed. The Waveshare ESP32-S3-ETH, recognised by its
Ethernet chip, has only a NeoPixel on GPIO21. At start each pin is first driven both ways for a
few microseconds at its weakest; if it doesn't follow, another chip holds it (the XIAO Sense has its
camera on 38 and 48) and it is left alone.

Patterns and colors in `pl_core/pl_led.c`, highest priority first. `pl_ts` times the outages, for the LED
and the Status page alike:

| State | Pattern | NeoPixel |
|---|---|---|
| BOOT held, < 5 s | solid | white |
| BOOT held, 5–15 s (release: rescue AP) | 4 Hz | white |
| BOOT held, ≥ 15 s (release: factory reset) | 10 Hz | red |
| firmware upload or probation | 10 Hz | white |
| safe mode | 4 blinks every 2 s | red |
| setup / rescue AP on, or no WiFi settings | 4 Hz | blue |
| no uplink (neither Ethernet nor WiFi) for 60 s | 1 blink every 2 s | red |
| login rejected (auth failed) | 3 blinks every 2 s | red |
| Tailscale needs a login | 3 blinks every 2 s | blue |
| uplink up, but Tailscale not connected for 60 s | 2 blinks every 2 s | red |
| connecting | 1 Hz | amber |
| connected | 50 ms heartbeat every 5 s | green |

The pattern alone tells the states apart on a plain LED, as far as it matters; the color says what
kind it is: green works, amber is busy, blue waits for someone, red is a problem, white is the button
or an update. `device.led = false` hides connected, connecting and the two connection problems (the
states that need someone at the device still show).

### 9.6 Factory reset

Button, API or console: erase NVS namespaces `pl_cfg`, `pl_sys`, `microlink`, `ml_peers` and
`ml_config` and the coredump, then restart. The next boot is a first boot: new admin password, new
AP password, setup AP.

---

## 10. MicroLink notes

What Pilot Light relies on, verified in MicroLink's source (details and the fork's patches in
docs/MICROLINK.md):
- Routes are parsed only in `microlink_init()`, so route changes need a full reinit.
- `microlink_rebind()` moves a session to a new interface; it blocks ~300 ms and returns
  `ESP_ERR_INVALID_STATE` while idle. It recreates the DISCO and STUN sockets and forgets the old
  network's public addresses and NAT type.
- NAPT is enabled on the WireGuard netif, so it doesn't depend on the active uplink.
- `CONFIG_ML_MAX_PEERS` is the cap; `max_peers` is clamped to it at init.
- With `CONFIG_ML_ENABLE_CONFIG_HTTPD=n`, MicroLink's NVS config overrides don't apply.
- Devices logged in interactively can't renew an expired node key; tagged auth keys with key expiry
  off are the robust choice (README).

**Zero-copy WireGuard receive (`CONFIG_ML_ZERO_COPY_WG`) is off.** It saves a per-packet
allocation and a queue hop, but moves decryption onto lwIP's thread, and its raw UDP PCB binds to
the first non-WireGuard netif in lwIP's list. lwIP prepends new netifs, so the rescue AP (or the
Ethernet interface, while WiFi is in use) would capture it and WireGuard would stop receiving on the uplink. Worth
enabling only if throughput measurements show a clear win, together with a patch that binds the PCB
to the active uplink.

**Packet path.** WiFi, lwIP and MicroLink's socket task run on core 0, decryption on core 1. lwIP,
MicroLink, `esp_netif` and `pl_uplink` are built at `-O2` (`CMakeLists.txt`), the rest at `-Os`. The
32 KB instruction cache costs 16 KB of internal RAM. FreeRTOS and the ring buffers stay in flash
(ESP-IDF 6's default): in IRAM they cost 12 KB and tailnet throughput was the same. WiFi frame aggregation (AMPDU) costs about
10 KB and doubles exit-node throughput, from about 3 to 6 Mbit/s. Heavy traffic can fill core 0 for
up to a second; low-priority work there, such as the LED, waits, so its blinking gets uneven.

**WireGuard interface and `esp_netif`.** MicroLink adds its interface to lwIP directly, so `esp_netif`
doesn't know it. By default `esp_netif` keeps its own pointer in lwIP's `netif->state`, where this
interface has its WireGuard device, and ESP-IDF 6.1 follows that pointer whenever an interface goes up or
down: it reads part of the device's public key as an address and crashes with most keys
([MicroLink #48](https://github.com/CamM2325/microlink/issues/48)). `CONFIG_ESP_NETIF_BRIDGE_EN`
moves `esp_netif`'s pointer to a slot of its own, which is NULL for this interface; no bridge is used.
`pl_ts.c` refuses to compile without it.

---

## 11. Testing and CI

**Host tests** (`test/host`, CMake + ctest, `-Wall -Wextra -Werror` and ASan/UBSan): settings
(validation of every field, merge-patch, secret handling, migration, export/import), routes, Host
and CSRF checks (literals, IPv6 forms, ports, names, rebinding-style inputs, oversized input),
sessions, rate limiter, app-image parser, text helpers, backoff, boot decision, ladder,
auto-revert, setup-AP rule, choice of uplink, LED patterns and button holds, Improv framing,
PBKDF2 (published vectors).

**CI** (`.github/workflows/ci.yml`): host tests on Ubuntu, and the firmware built in the pinned
`espressif/idf:v6.1.1` container through `tools/ci_build.sh` (the same script runs locally with
Docker), with the size check, a size report and the binaries as an artifact.

**Hardware:** what only a real board can show is tracked in docs/HARDWARE_TEST_CHECKLIST.md.

---

## 12. Design decisions

- **MicroLink fork** at `spectrumjade/microlink`, branch `pilotlight`, with patches kept small,
  opt-in and upstreamable.
- **Rescue AP security:** WPA2 with a random per-device password, printed on the serial console and
  shown on the authenticated Recovery page; never an open network.
- **Control-plane TLS selectable at runtime** (fork patch), for Headscale behind HTTPS.
- **Web UI on the LAN on by default**; it can be turned off once tailnet access works, and
  validation refuses turning off both.
- **Plain HTTP** for the UI: over the tailnet WireGuard already encrypts it, and on the LAN the
  password is sent once per session, not per request.
- **Preact + htm, vendored**, so building needs nothing beyond ESP-IDF.
- **Serial console without a password**, since USB access already means full control.
- **Every log level compiled in** (~46 KB) so the level can be raised at runtime for debugging, and
  **no per-tag levels**, which made every dropped log call cost about 10 µs (§4.2).
- **One image for Ethernet boards too**, recognised at start by the W5500's version register rather
  than a build option, so the install page and updates stay the same for every board.
- **Ethernet preferred, WiFi standing by connected** rather than started on demand, so failover is
  a rebind, not a WiFi connection; the 10 s wait before going back to Ethernet trades a little time
  on WiFi for not switching twice on a flapping link. Up means link and address only. Kept
  preferred although forwarded traffic is slower over the W5500 than over WiFi (§3.2).
