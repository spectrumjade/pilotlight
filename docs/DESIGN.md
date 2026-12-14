# Pilot Light — Design

Status: **draft for review** (phase 1). Decisions from review are in §11. Nothing is implemented yet.

Pilot Light is ESP-IDF firmware that turns an ESP32-S3 board into an always-on Tailscale
subnet router and/or exit node, configured entirely at runtime through a web UI. The Tailscale
protocol stack is [MicroLink](https://github.com/CamM2325/microlink); Pilot Light is everything
around it: settings, uplink management, web UI/API, OTA, recovery and provisioning.

Design priority, in order: **(1) never lose remote reachability**, (2) never expose the device on
an interface it shouldn't answer on, (3) everything else.

---

## 0. What I verified in MicroLink, and what differed from the brief

Read at `ebfd26a` (2026-11-26, the current `main` HEAD, component version 2.3.0). File references
are relative to `components/microlink/`.

| Brief claim | Verdict | Notes |
|---|---|---|
| Auth key or interactive login; WG, DISCO/STUN/DERP; node keys in NVS | ✅ | Keys in NVS namespace `microlink`, peer cache in `ml_peers` (`src/microlink.c`, `src/ml_peer_nvs.c`). |
| Subnet router / exit node behind `CONFIG_ML_SUBNET_ROUTER`; routes from `advertise_routes`; `0.0.0.0/0` = exit node and `::/0` added automatically | ✅ | `::/0` is added to `Hostinfo.RoutableIPs` only when `0.0.0.0/0` is present (`src/ml_coord.c` `add_hostinfo`). A literal `::/0` in the list is silently ignored by both parsers. Max **8 IPv4 + 8 IPv6** prefixes (`ML_MAX_ROUTES`). |
| NAPT for forwarded traffic; NAT66 with `CONFIG_ML_ROUTER_IPV6` (needs `LWIP_HOOK_IP6_INPUT_DEFAULT`) | ✅ | NAPT is enabled on the **WireGuard netif** (the input side), so it doesn't depend on which uplink is active. `ML_ROUTER_IPV6` accepts the hook as `DEFAULT` *or* `CUSTOM`, defaults to `y`, and selects `LWIP_IPV6_FORWARD` and `LWIP_IPV6_AUTOCONFIG`. |
| Routes parsed only in `microlink_init()` | ✅ | So route changes need stop → destroy → init → start. |
| `microlink_rebind()` moves a session to a new interface | ✅, with caveats | Returns `ESP_ERR_INVALID_STATE` while IDLE. It blocks ~300 ms, so it must be called from an app task, not from a MicroLink callback. It recreates the IPv4 DISCO and STUN sockets but **not** `disco_sock6`. See the hardware test checklist. |
| OTA rollback via `CONFIG_ML_OTA_ROLLBACK`, independent of the config httpd | ✅ | `ml_ota_check_pending()` runs in `microlink_start()`, and `ml_ota_confirm()` runs in the coord task on CONNECTED. Both become no-ops with `CONFIG_ML_OTA_ROLLBACK=n`, which the Kconfig help documents as the way to "confirm updates in your own code". **We don't need a patch for this.** |
| Tunnel IPv4-only except router mode | ⚠️ narrower | The device takes its tailnet IPv6 address only when it **advertises an exit node or at least one IPv6 route** (`v6fwd_active()` in `src/ml_wg_mgr.c`), not merely when `ML_SUBNET_ROUTER` is built in. With IPv4-only subnet routes, the device has no tailnet IPv6 address. |
| DERP region build-time only (`CONFIG_ML_DERP_REGION`) | ✅, plus a nuance | It is sent as `NetInfo.PreferredDERP` and used as a fallback. When the server assigns a `HomeDERP`, that wins for the actual relay choice (`src/ml_coord.c` ~L1418). The runtime setting therefore means "preferred/fallback region", not a hard override. |
| `CONFIG_ML_MAX_PEERS` ≤ 64 | ✅ | `microlink_config_t.max_peers` (uint8) is clamped to the build value at init, so a **runtime max-peers setting needs no patch** when built with 64. |
| Built-in config UI off → it doesn't interfere | ✅ | With `CONFIG_ML_ENABLE_CONFIG_HTTPD` off, `ml_config_httpd.h` provides stubs that return NULL/0, so no NVS overrides apply. `microlink_factory_reset()` still erases the (unused) `ml_config` namespace, which is harmless. |

Things the brief didn't mention, which shape the design:

1. **Repo layout.** The component lives at `components/microlink/` inside the MicroLink repo, not at
   its root. The submodule goes at `third_party/microlink`, with
   `EXTRA_COMPONENT_DIRS = third_party/microlink/components`.
2. **The control-plane transport is build-time.** `CONFIG_ML_CTRL_TLS` picks port 443+TLS or port
   80 plain at compile time. Headscale behind an HTTPS-only reverse proxy needs TLS, and Tailscale
   uses 80. A runtime `ctrl_host` alone is therefore **not enough for Headscale** → proposed patch P2.
   The server's Noise public key is not fetched automatically either; the user must paste it, or
   we fetch `https://<host>/key?v=131` from the UI as a convenience (phase 4, optional).
3. **MicroLink doesn't manage WiFi at all.** The app must have the uplink up before
   `microlink_start()`. MicroLink also locates "the LAN" by **esp_netif ifkey**: `ml_lan_ipv4()`
   uses the default netif or keys `WIFI_STA*`/`ETH*`, and the NAT66 SLAAC kick looks for
   `WIFI_STA_DEF`/`ETH_DEF`. Our uplinks must therefore keep the default ifkeys, and the active
   uplink must stay the **default netif** (not the SoftAP).
4. **The state callback fires only for CONNECTED, RECONNECTING, AUTH_FAILED and NEEDS_LOGIN**, and
   it runs on MicroLink's own tasks, where `microlink_stop()` is refused. Our ts manager polls
   `microlink_get_state()` at 1 Hz and does all lifecycle work on its own task.
5. **No public getter for the tailnet IPv6 address or for DERP status.** Both are needed for the
   status page → small patch P3.
6. **ACL enforcement is on by default** (`ML_PACKET_FILTER_ENFORCE`): until the first policy
   arrives, no inbound connections are accepted, and afterwards only what the policy allows. The
   web UI over the tailnet works only if the tailnet policy lets the admin reach port 80 on the
   device. This goes in the README ACL example.
7. **`ml_config_httpd.c` security** has the interface check, the Host-literal check, CSRF via
   `Content-Type: application/json` only, and Basic auth. It has **no login rate limiting** and
   no custom-header requirement. It also rejects all native IPv6 requests. We go beyond it in each
   of these (§5).
8. **Interactive-login devices cannot renew an expired node key** (MicroLink README). The README
   will push users to a tagged auth key and key expiry off.
9. **MicroLink CI** builds with IDF v5.3.6, v5.5.6 and v6.1.1, but runs the *router* overlay only
   on v5.3.6 and v6.1.1. Our CI builds the router configuration on v5.5.6 itself.
10. **Forwarding is open in both directions at the IP layer.** With `LWIP_IP_FORWARD` on, a LAN
    host (or a rescue-AP client) that points a route at the device could inject packets into the
    tunnel with a non-tailnet source address. The peers' own ACLs drop most of this, but we add a
    defense-in-depth input guard (`LWIP_HOOK_IP4_INPUT`, §3.4).

---

## 1. Platform choices

| Item | Choice | Why |
|---|---|---|
| ESP-IDF | **v5.5.6**, pinned in CI (`espressif/idf:v5.5.6`) and the docs | Covered by MicroLink CI, stable 5.x, installed locally. v6.x is possible later; it changes cJSON packaging and the libc. |
| MicroLink | submodule at `third_party/microlink`, pinned to a commit on fork branch `pilotlight` (based on `ebfd26a`) | Patches stay as separate upstreamable commits on that branch (§9). |
| Board | Seeed XIAO ESP32-S3 (ESP32-S3R8: 8 MB flash, 8 MB octal PSRAM) | Verified on Seeed's wiki: user LED **GPIO21, active-low**; BOOT button **GPIO0** (strapping pin, usable as normal input after reset). Console over the native USB Serial/JTAG. |
| UI | **Preact + htm, vendored** as pinned single-file ES modules under `ui/vendor/` (no JSX, no bundler). Our sources plus the vendor files are gzipped by a Python step in CMake (IDF's Python, deterministic mtime) and embedded with `EMBED_FILES` | No Node toolchain. Estimate: ~40–60 KB gzipped in total. Vendored file versions and SHA-256s are recorded in `ui/vendor/VERSIONS`. |

### Repository layout

```
CMakeLists.txt                 project; EXTRA_COMPONENT_DIRS; size-check target
sdkconfig.defaults             target, PSRAM, lwIP, router, OTA rollback, coredump, WDT…
partitions.csv                 §6
third_party/microlink/         git submodule (fork branch `pilotlight`)
main/                          app_main: wiring only
components/
  pl_core/        PURE C (no ESP-IDF): settings schema/validate/migrate/JSON, routes glue,
                  recovery state machine, host/CSRF/rate-limit checks, Improv parser,
                  LED pattern table, backoff. → host-tested
  pl_board/       board definitions (Kconfig choice), LED driver, button driver
  pl_settings/    NVS store: current / last-known-good / pending, migrations, secrets
  pl_uplink/      uplink interface + uplink manager; wifi_sta.c (eth: TODO hook)
  pl_ts/          MicroLink manager task: init/start/reinit/rebind/state polling
  pl_web/         esp_http_server, auth/sessions, REST API, embedded UI, captive portal
  pl_ota/         upload handler, strict confirm
  pl_recovery/    boot counter, ladder, auto-revert, LKG promotion
  pl_rescue/      SoftAP, DNS catch-all, setup page
  pl_improv/      Improv-serial over USB Serial/JTAG
  pl_diag/        log ring buffer, ping, TCP connect, coredump access
ui/                            index.html, app.js (Preact+htm components), app.css, setup.html
ui/vendor/                     preact, preact/hooks, htm (pinned, with VERSIONS + SHA-256)
test/host/                     CMake + ctest, -fsanitize=address,undefined
tools/pl_ota_push.py           multi-device OTA push (stdlib only)
tools/check_app_size.py        85%-of-slot check (also used by CI)
docs/                          DESIGN.md, HARDWARE_TEST_CHECKLIST.md
```

Dependency rule: `pl_core` includes no ESP-IDF headers. It gets cJSON (vendored by IDF; fetched in
host CI as MicroLink does) and MicroLink's pure `ml_routes.c` for parsing. Everything ESP-specific
is a thin shell around `pl_core`.

---

## 2. Architecture

```mermaid
flowchart LR
  subgraph app[Pilot Light]
    S[pl_settings] --> R[pl_recovery]
    S --> U[pl_uplink mgr]
    S --> T[pl_ts]
    U -- up/down/addr events --> T
    T -- state --> R
    U -- state --> R
    R -- restart ML / reboot / LKG / rescue --> T
    R --> AP[pl_rescue]
    W[pl_web] --> S
    W --> T
    W --> O[pl_ota]
    O -- health --> R
    I[pl_improv] --> S
    B[pl_board LED/button] --> R
  end
  T --> ML[(MicroLink)]
  U --> WIFI[(esp_wifi STA)]
  AP --> SOFTAP[(esp_wifi AP)]
```

- **Event bus:** a single `esp_event` loop base `PL_EVENT` (uplink up/down/addr-changed,
  ts-state-changed, settings-applied, rescue on/off, ota started/finished). Modules subscribe;
  nobody calls across layers from a callback context.
- **pl_ts owns MicroLink.** One task, with a command queue: `APPLY(config)`, `REBIND`,
  `RESTART`, `STOP`, `FACTORY_RESET`. It is the only caller of the `microlink_*` lifecycle. It
  polls state at 1 Hz and publishes changes. Reinit sequence: `stop` → `destroy` → `init(new)` →
  `start`. If `stop` times out, `destroy` parks the context (MicroLink handles this). If `init` or
  `start` fails twice, it escalates to pl_recovery, which reboots.
- **Startup order:** NVS → board (LED, button) → recovery pre-boot (boot counter, decide which
  settings to load / rescue) → settings → log ring → uplink → web server → ts (starts on the first
  uplink UP) → OTA confirm watcher → Improv.

### Uplink abstraction

```c
typedef enum { PL_UPLINK_EVT_UP, PL_UPLINK_EVT_DOWN, PL_UPLINK_EVT_ADDR_CHANGED } pl_uplink_evt_t;

typedef struct pl_uplink {
    const char *name;                                   /* "wifi", later "eth" */
    esp_err_t  (*start)(struct pl_uplink *u, const pl_settings_t *s);
    esp_err_t  (*stop)(struct pl_uplink *u);
    bool       (*is_up)(const struct pl_uplink *u);     /* link up AND IPv4 address */
    esp_netif_t *(*get_netif)(const struct pl_uplink *u);
    void       (*get_info)(const struct pl_uplink *u, pl_uplink_info_t *out); /* ssid, rssi, bssid, ch… */
    void       (*set_event_cb)(struct pl_uplink *u, pl_uplink_cb_t cb, void *arg);
    void *priv;
} pl_uplink_t;
```

The **uplink manager** holds a priority-ordered list of uplinks (today just `wifi`; TODO
`eth`, which would rank above WiFi). It picks the highest-priority one that is up, makes it the
default netif, and emits `UP`/`DOWN`/`ADDR_CHANGED`. pl_ts reacts as follows:

- first `UP` → `microlink_init` + `start`
- `ADDR_CHANGED` (IPv4 changed, or a different uplink became active) → `microlink_rebind()`
- `DOWN` → nothing. MicroLink retries by itself, and the recovery ladder covers long outages.

**WiFi station implementation:** up to **8 networks**, tried in list order (priority). A hidden
SSID is connected to directly; visible ones only if a scan sees them. Per-attempt timeout 20 s.
After every network has failed, back off exponentially from 2 s up to 60 s, with ±20% jitter.
Once connected, it stays on that network; the "return to a higher-priority network" rescan is
off by default to avoid flapping. IPv6: link-local is created at `STA_CONNECTED`, and SLAAC
global addresses are logged and published as `ADDR_CHANGED` (informational for the IPv6 path).
The netif uses the default `WIFI_STA_DEF` ifkey (constraint 3 above).

Ethernet TODO: `pl_uplink_eth.c` (internal EMAC or W5500 via `esp_eth`) with ifkey `ETH_DEF`,
board-provided pins, registered ahead of WiFi. Nothing else changes.

---

## 3. Networking details

### 3.1 Routes and exit node
Settings hold `routing.subnet_routes: [string]` and `routing.exit_node: bool`, which can be
switched independently. pl_core builds the MicroLink string
`join(subnet_routes, ",") + (exit_node ? ",0.0.0.0/0" : "")` and validates it by calling the
real `ml_routes_parse()` / `ml_routes_parse6()`, the same code MicroLink runs in init. Validation
rules on top of MicroLink's:
- `0.0.0.0/0` and `::/0` are rejected in `subnet_routes`; the user must use `exit_node`.
- Host bits must be zero. MicroLink silently clears them, but we reject so the UI shows what is
  really advertised. The error message offers the corrected prefix.
- At most 8 IPv4 (the exit node counts as one) and 8 IPv6. Duplicates are rejected.
- IPv6 prefixes require the firmware to be built with `ML_ROUTER_IPV6` (it is, by default).

The UI offers "Add my LAN" (the current uplink's IPv4 network and any global IPv6 /64).

### 3.2 Build-time network config (sdkconfig.defaults)
`ML_SUBNET_ROUTER=y`, `ML_ROUTER_IPV6=y`, `LWIP_HOOK_IP6_INPUT_DEFAULT=y`, `ML_MAX_PEERS=64`,
`ML_ADVERTISE_ROUTES=""`, `ML_ENABLE_CONFIG_HTTPD=n`, `ML_OTA_ROLLBACK=n`,
`BOOTLOADER_APP_ROLLBACK_ENABLE=y`, `ML_CTRL_TLS_SUPPORT=y` (P2: TLS compiled in, chosen at runtime;
the build default stays plain port 80),
`LWIP_IPV6=y`, `LWIP_IPV6_AUTOCONFIG=y`, and the PSRAM, lwIP and mbedTLS settings from MicroLink's
`basic_connect` example. No credentials anywhere.

### 3.3 Runtime Tailscale settings → `microlink_config_t`
| Setting | Field | Patch needed |
|---|---|---|
| hostname | `device_name` | no |
| auth key (secret, may be empty → interactive login) | `auth_key` | no |
| max peers 1–64 | `max_peers` | no |
| priority peer (IPv4 literal) | `priority_peer_ip` | no |
| control host, Noise key (64 hex) | `ctrl_host`, `ctrl_noise_pubkey` | no |
| control transport `auto`/`tls`/`plain` | new `ctrl_transport` | **P2** |
| streaming map fetch | `streaming_map_fetch` | no |
| preferred DERP region (0 = build default) | new `derp_region` | **P1** |
| routes / exit node | `advertise_routes` | no |

`ctrl_transport = auto` means plain port 80 for Tailscale's own server (as its clients start) and
TLS on 443 for a custom `ctrl_host`, since self-hosted servers usually sit behind HTTPS. TLS has a
cost: measured on the XIAO, the open TLS session holds about 30 KB of internal RAM for as long as
the control connection is up (free internal heap 96 KB → 66 KB).

When `ctrl_host` (or its Noise key) changes, pl_ts also erases MicroLink's `ml_peers` cache namespace (MicroLink's
README says to erase NVS when moving between control servers). Node keys stay; the device
re-registers with the auth key.

### 3.4 Interface hygiene
- **IPv4 forwarding guard** (`pl_uplink/src/pl_fwd_guard.c`, `LWIP_HOOK_IP4_INPUT` injected into
  the lwip component via `ESP_IDF_LWIP_HOOK_FILENAME`). On the interfaces we own on the LAN side
  (WiFi STA now; the rescue SoftAP and Ethernet register too), an IPv4 packet is accepted only if
  it is addressed to that interface: its own address, a broadcast or a multicast group (or the
  interface has no address yet, for DHCP). Anything else is an attempt to route through the
  device, including to its tailnet address, and is dropped and counted (`status`). The WireGuard
  netif isn't registered and isn't checked.
  *Changed in phase 4:* the original plan, `LWIP_HOOK_IP4_CANFORWARD` allowing only input from
  the WireGuard netif, would have broken all routed traffic: lwIP's NAPT (`ip_napt_recv`)
  rewrites a reply's destination in `ip4_input` and the reply is then forwarded with the LAN as
  its input netif. Checking the destination before NAPT separates the two cleanly: replies are
  addressed to the device, injected packets are not.
- IPv6 has no "can forward" hook. Translated NAT66 replies and LAN-originated packets toward
  the tunnel look the same after translation. This is accepted as a residual risk: peers' ACLs
  drop unsolicited non-tailnet sources. An upstream improvement is noted under §9 (optional).
- The rescue SoftAP's DHCP server hands out **no router or DNS option except our own captive
  DNS**, and the forwarding guard drops anything from the AP netif.

---

## 4. Settings

### 4.1 Storage

NVS (default `nvs` partition), namespace `pl_cfg`:

| Key | Content |
|---|---|
| `cur` | current settings (JSON blob, includes secrets) |
| `lkg` | last-known-good settings (same format) |
| `prev` | settings before a pending risky apply |
| `pend` | pending-apply record: `{deadline_s_remaining, class, applied_at_boot, kind}` |
| `revfrom` | the settings we last auto-reverted *away from* (shown in the UI, one-click restore with a new window) |

Namespace `pl_sys` (survives settings revert and import; cleared by factory reset):
`boot_fail` (u8), `ladder` (u8 rung), `auth` (admin password PBKDF2-HMAC-SHA256: salt,
iterations, hash), `ap_psk` (rescue AP password), `first_boot_done`.

MicroLink namespaces: `microlink` (keys), `ml_peers` (cache). We never write them directly,
except erasing `ml_peers` on a control-host change.

Why JSON in NVS rather than a packed struct: migrations become tree edits that are easy to
host-test, the schema version is explicit, and export/import reuses the same code. It's about
2 KB. Each `nvs_set_blob` + `nvs_commit` is atomic per key. Multi-key updates are ordered so
that a crash at any point leaves a recoverable state: `prev` and `pend` first, then `cur`.

### 4.2 Schema (version 1)

```jsonc
{
  "v": 1,
  "device":   { "hostname": "pilotlight-a1b2c3",       // RFC 1123 label, 1–63, [a-z0-9-]
                "led": true, "log_level": "info" },
  "wifi":     { "networks": [                          // 0–8, priority = order
                  { "ssid": "Home", "password": "<secret>", "hidden": false } ],
                "country": "01", "tx_power_dbm": 0 },  // 0 = default
  "tailscale":{ "auth_key": "<secret>",                // "" = interactive login
                "ctrl_host": "",                        // "" = Tailscale
                "ctrl_noise_key": "",                   // 64 hex, required iff ctrl_host set
                "ctrl_transport": "auto",               // auto|tls|plain (needs P2)
                "streaming_map_fetch": false,
                "derp_region": 0,                       // 0 = build default, else 1–999
                "max_peers": 64,                        // 1–64
                "priority_peer": "" },                  // "" or IPv4 in 100.64.0.0/10
  "routing":  { "subnet_routes": ["192.168.1.0/24"], "exit_node": false },
  "web":      { "lan": true, "tailnet": true,
                "extra_hosts": [] },                    // extra Host-header names, ≤4
  "recovery": { "ml_restart_after_s": 300,             // rung 1
                "reboot_after_s": 900,                  // rung 2 (first)
                "reboot_after_max_s": 3600,             // rung 2 backoff cap
                "lkg_after_failed_boots": 3,            // rung 3 (K)
                "rescue_after_failed_boots": 4,         // rung 4 (≥ K)
                "revert_window_s": 180,                 // auto-revert window, 60–1800
                "lkg_promote_after_s": 600,             // connected time before promoting to LKG
                "healthy_after_s": 60 },                // connected time that clears boot_fail
  "ota":      { "confirm_timeout_s": 300 }              // 60–1800
}
```

Rules:
- **Validation on every write** (`pl_settings_validate()` in pl_core), returning
  `[{path, message}]` so the UI can mark each field. Ranges are as commented. Cross-field
  checks: `ctrl_noise_key` is required iff `ctrl_host` is set; `rescue_after ≥ lkg_after`;
  `reboot_after_s > ml_restart_after_s`; WiFi PSK is 8–63 printable characters or 64 hex, or
  empty for open networks; SSIDs are 1–32 bytes and unique; the routes rules from §3.1.
- **Writes are patches** (JSON merge-patch, RFC 7396) against the current settings. Then:
  migrate → validate → classify (§7.1) → apply.
- **Secrets** (`wifi.networks[].password`, `tailscale.auth_key`) are never returned by the API.
  Reads show `"password": {"set": true}`. A secret that is absent, or sent back in that
  `{"set": ...}` form, keeps the stored value (WiFi entries are matched by SSID, so reordering
  the list or editing another field keeps each password; a renamed SSID gets none). `""`
  clears it, so does `null` in a patch (RFC 7396: reset to default), and a string sets it.
- **Migration:** `pl_settings_migrate(json)` applies `v1→v2→…` steps in order. Unknown fields
  are dropped with a warning. A document with `v` newer than the firmware is **refused**; on a
  downgrade the device boots from `lkg` if that is compatible, otherwise into provisioning.
  Every migration step has a host test with a fixture.
- **Defaults** for an empty device come from Kconfig (`PL_DEFAULT_*`: hostname prefix,
  recovery thresholds, web toggles). There are no credential Kconfig options at all.
- **Export:** `POST /api/settings/export {"include_secrets": false}`. Including secrets requires
  `password` in the body (re-authentication). Export never includes the admin password hash,
  `ap_psk` or MicroLink keys.
- **Import:** same path as a patch, but replacing the whole document. Secrets omitted in the
  import keep the current values.
- **Last-known-good:** `cur` is copied to `lkg` after the device has been CONNECTED continuously
  for `lkg_promote_after_s` with no pending apply. A brand-new device has no LKG until that first
  happens.

---

## 5. Web server and API

### 5.1 Listening and interface policy
One `esp_http_server` instance on port 80, bound to `::` (dual-stack). Every connection is
classified by its **local** address (`getsockname`) in `open_fn`, **before any HTTP parsing**:

| Local address | Class | Allowed when |
|---|---|---|
| tailnet IPv4 (`microlink_get_vpn_ip`) or tailnet IPv6 (P3) | `TAILNET` | `web.tailnet` |
| active uplink's IPv4 or any of its IPv6 (link-local or global) | `LAN` | `web.lan` |
| SoftAP IPv4 (192.168.4.1) | `RESCUE` | rescue/provisioning AP running |
| 127.0.0.1 | `LOOPBACK` | always, but only `GET /api/health` |
| anything else | — | never: the socket is closed with no response |

The class is re-checked per request (addresses can change during a keep-alive session).
`RESCUE` connections reach only the setup page and the setup API (§8.1). `LAN` and `TAILNET`
reach the full UI.

If someone turns off both `lan` and `tailnet`, the change is refused (the API would be
unreachable). Changes to `web.*` are in the **confirm-required** class (§7.1).

### 5.2 Request checks (in order)
1. **Interface policy** (above).
2. **Host header** (`pl_core/host_check.c`): it must be an IP literal equal to the local address
   the request arrived on (IPv4, `[IPv6]` including IPv4-mapped, optional `:port`, no zone IDs),
   **or** a known name: the device hostname, `<hostname>.local`, the MagicDNS name the tailnet
   gave the device (full and first label: it can differ from the hostname, e.g. `-1` added for a
   duplicate; from MicroLink, P5), or any `web.extra_hosts` entry. Names are compared
   case-insensitively, with any trailing dot removed. On the rescue interface any Host gets a `302` to `http://192.168.4.1/` (captive
   portal) and nothing else.
3. **Authentication:** `POST /api/login {password}` returns an opaque 128-bit random session
   token. Every other API call needs `Authorization: Bearer <token>`. Sessions live in RAM (max
   4; 30 min idle, 12 h absolute) and a reboot logs everyone out. The UI keeps the token in
   `sessionStorage`. I chose this over Basic auth so the password isn't sent with every request
   in cleartext HTTP on the LAN.
4. **CSRF:** every non-GET request needs `X-PilotLight: 1`. Requests with a body need
   `Content-Type: application/json`, except OTA, which needs `application/octet-stream` plus the
   header. Cross-site pages can send neither without a CORS preflight, and we never answer
   preflights. (The Bearer header already blocks CSRF on its own; this keeps the rule simple and
   uniform.)
5. **Login rate limiting** (`pl_core/ratelimit.c`): per source address (IPv4, or IPv6 /64),
   5 free failures, then a lockout of 2^n seconds capped at 300 s. A global limit of 30
   failures/min locks *all* logins for 60 s. A 16-slot LRU table holds the state.
6. Response headers: `X-Frame-Options: DENY`, `Cache-Control: no-store`,
   `Content-Security-Policy: default-src 'self'`, `X-Content-Type-Options: nosniff`.

**Admin password:** on first boot, 16 random characters (MicroLink's alphabet without lookalike
characters). It is stored hashed and printed once on the serial console, inside a banner. It can
be changed in the UI, which requires the old one. Factory reset generates a new one.

### 5.3 REST API (all JSON; `→` is the response)

| Method & path | Purpose |
|---|---|
| `GET /api/health` | `{ok, ts_state, uptime}`. No auth; served on loopback and allowed interfaces only. Used by the OTA self-check. |
| `POST /api/login` / `POST /api/logout` | sessions |
| `GET /api/status` | ts state, tailnet IPv4/IPv6, login URL if `NEEDS_LOGIN`, DERP home + connected, peers `[{name, ip, online, direct}]`, uplink `{type, ssid, bssid, rssi, channel, ipv4, ipv6[]}`, uptime, heap internal/PSRAM free + min, firmware `{version, idf, build_date, running_slot, other_slot_version, pending_verify}`, reset reason, boot_fail, ladder rung, rescue on/off, pending apply `{seconds_left, kind}` |
| `GET /api/settings` | current settings, secrets redacted |
| `PATCH /api/settings` | merge-patch → `{applied, class, revert_in_s?, needs_confirm?}` or `422 {errors:[…]}` |
| `POST /api/settings/confirm` | confirm a pending confirm-required or risky change now |
| `POST /api/settings/revert` | revert a pending change now |
| `POST /api/settings/restore-reverted` | re-apply `revfrom`, with a fresh auto-revert window |
| `POST /api/settings/export` / `POST /api/settings/import` | §4.2 |
| `POST /api/password` | `{old, new}` (new: 10–64 characters) |
| `GET /api/wifi/scan` | `[{ssid, rssi, auth, channel}]` |
| `POST /api/diag/ping` | `{host, count≤10}` → per-reply RTT and loss, via `esp_ping` |
| `POST /api/diag/tcp` | `{host, port, timeout_ms≤10000}` → `{ok, ms, errno}` |
| `GET /api/logs?after=<seq>` | lines from the RAM ring, with sequence numbers |
| `GET /api/coredump` / `DELETE /api/coredump` | ELF download (`application/octet-stream`) / erase; `GET /api/coredump/info` for summary |
| `GET /api/ota` / `POST /api/ota` | slot info / image upload (§6) |
| `POST /api/reboot` | `{}` |
| `POST /api/factory-reset` | `{"confirm":"factory-reset"}` |
| `POST /api/rescue-ap` | `{enable}`, manual on/off |
| `GET /api/setup` + `POST /api/setup` | **RESCUE class only**, §8.1 |

Diagnostics targets may be anywhere; these endpoints are admin-only. Hostnames are resolved
through DNS on the uplink.

### 5.4 UI
A single page with hash routing: **Status · Settings (WiFi / Tailscale / Routing / Web access /
Recovery / Password / Backup) · Diagnostics (Ping / TCP / Logs / Coredump) · Firmware · System
(reboot, factory reset)**. When a pending change exists, a banner stays at the top: *"New WiFi
settings applied. The device will revert in 143 s unless it reconnects to the tailnet."* with a
live countdown and *Revert now*. For a confirm-required change it reads *"…unless you confirm
from a new connection"* with a *Keep* button. The UI polls `/api/status` every 2 s. Everything
is served gzipped (`Content-Encoding: gzip`) from flash. The UI is built from Preact components
written with htm tagged templates, loaded as ES modules. The setup page (§8.1) stays plain HTML+JS
so it is tiny and works on any phone's captive-portal browser.

### 5.5 As built (phase 5)

- **Scope.** Everything above except: OTA endpoints (added in phase 6, §6.2); `settings/confirm`, `/revert`,
  `/restore-reverted`, `rescue-ap` and `setup`, plus the pending-apply and ladder fields of
  `/api/status` (phase 7). Until phase 7, `web.*` changes apply to the next request with no
  confirm window, so turning off the interface you're on cuts you off (the UI says so; the
  console still works, and validation refuses turning both off).
- **Responses.** A wrong Host gets `421 Misdirected Request`. API responses carry
  `Cache-Control: no-store`; static files `no-cache` plus an `ETag` (a content hash made at build
  time), so browsers revalidate cheaply and a firmware update can't leave a stale UI. The CSP is
  `default-src 'self'; frame-ancestors 'none'` and `Referrer-Policy: no-referrer` is added.
- **UI build.** `tools/pack_ui.py` gzips `ui/` into a C table at build time (deterministic:
  mtime 0). 27 KB gzipped in total. Vendored Preact 11.3.0, its hooks and htm 3.1.1 are listed in
  `ui/vendor/VERSIONS` with SHA-256s.
- **Admin password.** PBKDF2-HMAC-SHA256, 10,000 iterations, 16-byte salt, in `pl_sys/auth`; a
  login takes ~0.65 s on the S3. The first-boot banner is written with `printf`, not `ESP_LOG`,
  so the password never enters the log ring the API serves. If the banner is missed (it prints
  ~1 s after reset, often before a serial monitor reconnects), `password reset` on the console
  makes a new one. Without NVS a temporary password is printed on every boot.
- **Log ring.** 64 KB in PSRAM (~800 lines), fed by an `esp_log_set_vprintf` hook that still
  prints everything. The hook runs in whichever task logs, so it shares one line buffer under a
  mutex and skips (prints only) when called from an ISR or when the lock is busy >5 ms. lwIP's
  thread logs through it, so its stack went from 3072 to 4096 bytes (headroom was 1.1 KB).
  `GET /api/logs?after=N` returns `{lines: [[seq, text], ...], next, more}`, 300 lines at most.
- **Factory reset** erases NVS namespaces `pl_cfg`, `pl_sys`, `microlink`, `ml_peers` and
  `ml_config`, then reboots; the console has the same (`factory-reset yes`).
- **Diagnostics** run in the web server's task and block it (ping ≤ 10 probes, 500 ms apart;
  TCP ≤ 10 s). Acceptable for an admin page; the status poll simply waits.

---

## 6. OTA

### 6.1 Partition table (8 MB)

```
# Name,    Type, SubType,  Offset,   Size,     Flags
nvs,       data, nvs,      0x9000,   0x10000,            # 64 KB (settings ×4, MicroLink keys + 64-peer cache)
otadata,   data, ota,      0x19000,  0x2000,
phy_init,  data, phy,      0x1B000,  0x1000,
nvs_keys,  data, nvs_keys, 0x1C000,  0x1000,  encrypted  # reserved for NVS encryption (flash-encryption scheme)
ota_0,     app,  ota_0,    0x20000,  0x380000,           # 3.5 MB
ota_1,     app,  ota_1,    0x3A0000, 0x380000,           # 3.5 MB
coredump,  data, coredump, 0x720000, 0x20000,            # 128 KB (ELF, all tasks)
# 0x740000–0x800000 (768 KB) left unallocated on purpose: room for a persistent-log
# partition or bigger slots later, without moving the app slots.
```

There is no factory app. The bootloader and partition table sit below 0x9000 as usual. The
current MicroLink image is about 1 MB, so the 85% limit (≈ 3.05 MB) leaves plenty of headroom.
The **size check**: `tools/check_app_size.py` reads the built `.bin` and the slot size from the
CSV and fails above 85%. It is wired as a CMake target that `app` depends on, so `idf.py build`
fails, and CI also runs it.

Note on NVS encryption: on the S3 it can also use the HMAC-eFuse scheme, which doesn't need
`nvs_keys`. The partition is reserved so either scheme stays possible.

### 6.2 Upload
`POST /api/ota` (`application/octet-stream`, the image as the body; `X-PilotLight` and a session
as for every API call) goes into `esp_ota_get_next_update_partition()`:
1. Refused up front: a size outside 288 bytes…slot size (413), or a running image that is still
   on probation (409: the other slot is its fallback, so it must not be overwritten).
2. The first 288 bytes are checked before flash is touched (`pl_appimg`, host-tested): image
   magic, chip ID = ESP32-S3, app description present, `project_name == "pilotlight"`
   (`?force=1` skips only the project check). Anything else: 422 with a reason ("not an ESP32
   firmware image (use the .bin, not the .elf)", "the image is "x", not Pilot Light …").
3. `esp_ota_begin(part, size)` erases the image's range up front (block erases; sector-by-sector
   erasing as data arrives made a 1.2 MB upload take ~17 s), then the body streams in 4 KB
   pieces.
4. `esp_ota_end()` verifies it (segment checksums, appended SHA-256; the signature too if secure
   boot is ever on) → `set_boot_partition` → `pl_sys/ota_pend` = {version, ELF SHA-256} → 200
   `{ok, version, restarting}` → restart 1 s later.

A client that goes quiet for 20 s, or disconnects, abandons the upload (`esp_ota_abort`; the
slot's old contents are already erased, which is fine: it was not the fallback). httpd serves one
request at a time, so **uploads are serialized and the web UI waits while one runs** (about
10 s for 1.2 MB over the tailnet); the 409 for a second upload is a guard rather than a path
seen in practice. The LED double-blinks during an upload, even if the user turned the LED off.
`GET /api/ota` (and `firmware` in `/api/status`) report the running slot and version, the ELF
SHA-256 prefix, `pending_verify` with `confirm_left_s` and `confirm_waiting_for`, the other slot's
version, upload progress, and `last_update` {result: confirmed | rolled_back, version}.

### 6.3 Strict confirm (replaces `ml_ota_confirm`)
Built with `ML_OTA_ROLLBACK=n` and `BOOTLOADER_APP_ROLLBACK_ENABLE=y`, so a new image boots in
`PENDING_VERIFY`. A watcher task (`pl_ota_ok`, started after the web server) checks once a second
and marks the app valid only when all of these hold at the same moment:
1. MicroLink is `CONNECTED` and has been for at least 10 s (on a device with no settings, which
   can never connect: the web server has answered for 60 s in a row);
2. a loopback `GET http://127.0.0.1/api/health` returns 200 (lwIP, httpd and our handlers work);
3. free internal heap is above 40 KB.

"Settings valid" is implied: settings that fail to load leave the device unprovisioned, which is
rule 1's other branch. A task-watchdog event panics and restarts, and any restart during probation
rolls back (below), so "no WDT event" needs no separate check.

If `ota.confirm_timeout_s` (default 300) passes first, it logs what it was still waiting for and
restarts. **Any restart while the image is `PENDING_VERIFY`, including a crash or a power cut,
makes the bootloader mark it invalid and boot the previous image.** On that boot `pl_ota_init()`
finds `ota_pend` naming the image that is now `esp_ota_get_last_invalid_partition()` and logs
"Firmware X didn't pass its checks and was rolled back", recording `last_update = rolled_back`.
(Phase 7: that boot must not count toward the settings boot-failure counter.) An `ota_pend` that
names neither the running nor the invalid image (e.g. the device was reflashed over USB) is
dropped.

### 6.4 `tools/pl_ota_push.py`
Python stdlib only. `PL_PW=… pl_ota_push.py --image build/pilotlight.bin host1 host2…`
(`--password-env` names the variable; the password is never an argument). For each host: login →
`/api/status` (version, ELF SHA-256, slot; skip if it already runs this image; refuse if its
firmware is still on probation) → upload → poll status through the restart (logging in again)
until the new image is confirmed (OK), the old image is back with `last_update = rolled_back`
(ROLLED-BACK), or `--wait` (420 s) passes (FAILED). Images are compared by ELF SHA-256, not
version, since two builds of one commit share a version. Hosts run one at a time, stopping at the
first failure unless `--keep-going`; `--parallel N` updates N at once. Exit status 0 only if every
host is OK. Hosts may be IPv4, IPv6 (bracketed or bare), or a name the device accepts (§5.2).

## 7. Recovery

### 7.1 Change classes and auto-revert

| Class | Fields | How applied | Safety net |
|---|---|---|---|
| **live** | `device.led`, `device.log_level`, `recovery.*`, `ota.*` | in place | none needed |
| **ts-reinit** | `tailscale.*`, `routing.*`, `device.hostname` | pl_ts reinit | **auto-revert** |
| **uplink** | `wifi.*` | restart the uplink; ts rebinds | **auto-revert** |
| **confirm-required** | `web.*` | in place | **auto-revert unless confirmed** by a request that arrives over the new configuration |
| import | whole document | as the strongest class it contains | auto-revert |

**Auto-revert apply** (`pl_core/revert.c` holds the pure state machine, pl_recovery the shell):
1. Write `prev` = current settings and `pend` = `{window = revert_window_s, kind}`, then commit.
2. Write `cur` = new settings and commit. Apply them (reinit, uplink restart, or in place).
3. **Success:** CONNECTED is reached (for confirm-required: `POST /api/settings/confirm` arrives
   within the window) → delete `prev` and `pend`. The LKG promotion timer starts.
4. **Timeout:** copy `cur` to `revfrom`, restore `prev` to `cur`, delete `pend`, log it, and
   **reboot** (rebooting gives the cleanest restoration of WiFi, MicroLink and the web state).
5. **A reboot or crash inside the window:** on boot, a present `pend` means the window resumes
   with its remaining time (stored in coarse 10 s steps). Its boot-failure counting is handled by
   the ladder as usual.

Only one pending change is allowed at a time; a second risky patch gets `409` until the first one
resolves. The `PATCH` response returns `revert_in_s`, which the UI shows as its countdown.

### 7.2 Recovery ladder

Inputs: uplink up/down, ts state, uptime, `boot_fail` (NVS), reset reason, and the timers below.
The state machine (`pl_core/ladder.c`) is pure: `ladder_step(state, inputs, now) → actions`. It is
fully host-tested with simulated time.

```mermaid
stateDiagram-v2
    [*] --> Boot
    Boot --> Boot_checks: boot_fail += 1 (before loading settings)
    Boot_checks --> Normal: boot_fail < K
    Boot_checks --> UseLKG: K ≤ boot_fail < R and lkg exists and lkg ≠ cur
    Boot_checks --> Rescue: boot_fail ≥ R (or ≥ K with nothing to revert to)
    Boot_checks --> SafeDefaults: boot_fail ≥ R + 2
    UseLKG --> Normal: cur ← lkg (old cur saved to revfrom)
    Normal --> Healthy: CONNECTED for healthy_after_s → boot_fail = 0
    Normal --> R1: not CONNECTED for ml_restart_after_s (while uplink up)
    R1 --> Normal: MicroLink stop/destroy/init/start
    Normal --> R2: not CONNECTED for reboot_after_s × 2^(boot_fail-1), capped at reboot_after_max_s
    R2 --> [*]: reboot (boot_fail stays incremented)
    Rescue --> Normal: rescue AP on + STA keeps trying; AP off once CONNECTED
    SafeDefaults --> Rescue: run with in-RAM defaults (NVS untouched) + rescue AP
    Healthy --> Normal: connection lost → timers restart
```

Details:
- **Failed boot:** any boot that ends (by any reset: ladder reboot, panic, WDT, brownout, power
  loss) before reaching Healthy. `boot_fail` is incremented as the **first** NVS write of every
  boot, so a crash while parsing settings still counts. Exceptions: the boot right after an OTA
  rollback, and the boot right after a deliberate reboot via the API, settings revert or factory
  reset. Those set a one-shot `pl_sys/no_count` flag first.
- **Rung 1** (restart MicroLink) runs at most once per `ml_restart_after_s` window, and only
  while the uplink is up. If the uplink itself is down, restarting MicroLink is pointless, and
  rung 2 covers it.
- **Rung 2** (reboot) uses exponential backoff across consecutive failed boots, so an ISP outage
  that lasts all day causes about one reboot an hour, not one every 15 minutes.
- **Rung 3** (LKG) replaces `cur` with `lkg` and keeps the old `cur` in `revfrom`. It is skipped
  if there is no LKG or `lkg == cur`.
- **Rung 4** (rescue AP) turns the AP on at boot while `boot_fail ≥ R`. STA attempts continue the
  whole time.
- **Rung 5** (safe defaults, my addition): if even LKG crash-loops, boot with built-in defaults
  in RAM (no WiFi, no Tailscale) and the rescue AP on, **without erasing NVS**. The UI shows
  "safe mode" and offers to restore `cur`, `lkg` or `revfrom`.
- Healthy resets `boot_fail` and the rung.
- An apply in progress (§7.1) suspends rungs 1–3 until it resolves.
- An OTA in `PENDING_VERIFY` defers to the OTA confirm timer (§6.3), which acts first.

### 7.3 Watchdogs and crash data
Task WDT on (30 s, as in MicroLink's examples, because TLS handshakes are slow), subscribing our
long-lived tasks. Interrupt WDT on. Brownout detector on at the default level. Panic → reboot.
Coredumps go to flash as ELF (`ESP_COREDUMP_ENABLE_TO_FLASH`, `ESP_COREDUMP_DATA_FORMAT_ELF`,
checksum CRC32). The reset reason and "coredump present" appear on the status page.

### 7.4 As built (phase 7)

Code: `pl_core/pl_ladder.c` (boot decision, ladder, auto-revert; host-tested with simulated
time), `pl_core/pl_led.c` (patterns, button holds), `pl_core/pl_improv.c`, and the
`pl_recovery` component (NVS state, the 1 Hz task, rescue AP, captive DNS). Every settings write
goes through `pl_recovery_apply()`. Refinements to the plan above, found while building it:
- **Boot counting.** Not counted: a boot after a deliberate restart (API, console, revert, OTA
  install, safe-mode restore), after an OTA rollback, and **after a reset from the USB port**
  (flashing, a serial monitor: someone is at the bench; otherwise three quick reflashes swap in
  LKG). A boot that already reached Healthy ends as a good boot whatever follows.
- **K and R** are cached in `pl_sys/kr`, so safe mode (≥ R+2) is decided without parsing the
  stored settings, which may be what crashes.
- **At K, a pending change wins over LKG:** if a risky change was on trial (`prev` + `pend`
  exist), the boot goes back to `prev` (the settings just before it), else to `lkg`. Either way
  the old `cur` goes to `revfrom`. With nothing (left) to fall back to, the rescue AP comes on
  from K rather than R.
- **Ladder pauses** while unprovisioned, while Tailscale waits for the user (NEEDS_LOGIN,
  AUTH_FAILED: restarting would only lose the login link), while a change is on trial, and while
  new firmware is on probation. Reboots are **deferred** during a firmware upload or while anyone
  is joined to the rescue AP.
- **"Reconnected after the change"** is CONNECTED with a connection that started after the
  change, *or* the uplink came back up after the change and Tailscale has been CONNECTED for
  15 s since: MicroLink can stay CONNECTED through a WiFi reconnect.
- **Auto-revert applies to web API changes only** (`PL_APPLY_REMOTE`) and not when the device
  was unprovisioned before. Console, Improv and the setup page are local (someone is there); a
  local change also ends a pending trial, so a fix made at the console isn't undone later.
  Web-access changes are confirmed by the UI itself 1.5 s after saving: if that request can't get
  through any more, the change is undone.
- **Safe mode** runs on defaults in RAM (no WiFi), rescue AP on. The first settings write makes
  them real settings again; `POST /api/recovery/restore {"from":"cur"|"lkg"|"revfrom"}` restarts
  with a stored copy and clears the count.
- `pl_sys/last_ev` keeps a one-line account of the last revert / LKG / safe-mode event for the UI.
- **Deadlock backstop** (added after phase 7): the task watchdog (30 s, panic) watches our own
  loops, not just the idle tasks: `pl_ts`, `pl_wifi` (its long and indefinite waits are cut into
  5 s slices), `pl_recovery` and the status loop in `main` reset it on every pass. httpd sits in
  IDF's `select()` and can't be watched that way, so `pl_recovery` asks it for `/api/health`
  over loopback every 60 s (not during a firmware upload): three failures in a row restart the
  device, counted as a failed start, with `last_ev` saying why. A deadlock that breaks only
  connectivity is still the ladder's job.

---

## 8. Provisioning, rescue and local controls

### 8.1 Rescue / provisioning AP
- **When:** first boot with no settings (provisioning); ladder rung 4/5; a BOOT long press of
  5 s; `POST /api/rescue-ap`.
- **Mode:** `WIFI_MODE_APSTA`; STA connection attempts keep running. The AP follows the STA's
  channel (an ESP32 limitation), and STA scans briefly disturb the AP. Both are documented.
- **SSID:** `PilotLight-XXXX` (the last 2 MAC bytes). **WPA2-PSK** with a per-device random
  12-character password (`pl_sys/ap_psk`), generated on first boot and printed on the serial
  console at every boot. It is shown on the authenticated Status page, and a factory reset
  regenerates it. (Decided in review: D2.)
- **Captive portal:** a DNS task answers every A query with 192.168.4.1 (and AAAA with an empty
  reply). HTTP on the AP interface redirects to the setup page. DHCP offers no default route.
- **Setup page** (`setup.html`, ~5 KB): WiFi networks (with a scan), the Tailscale auth key, and
  optionally the hostname. On first boot (no settings), the AP password is the only gate. In
  rescue mode (settings exist), the **admin password** is also required, through the same
  session login.
- **Shutdown:** automatic 60 s after the ts state reaches CONNECTED (time to read the success
  page), or 30 min after a manual or button activation if nobody is connected.

As built (phase 7):
- **DHCP on the AP offers the device as router and DNS** (the plan said no default route):
  phones only show their captive-portal sheet when they have a gateway. That's safe because the
  AP interface is registered with the forwarding guard: AP clients reach the device and nothing
  else. Any GET for a foreign Host on the AP interface gets a 302 to `http://192.168.4.1/`.
- **The setup page is part of the main UI**, not a separate `setup.html`: on the AP of an
  unprovisioned device, `/api/health` says `setup: true` and the UI shows *Set up this device*
  (WiFi with a scan, optional auth key and hostname, and the **admin password**, which the user
  could otherwise only learn from the serial console). `/api/setup` and `/api/wifi/scan` need no
  session there; everything else does. Once provisioned, the AP serves the normal UI with login.
  `/api/health` on the AP also reports the LAN address, SSID and Tailscale login URL, so the
  setup page can follow progress without a session.
- Manual activation (button, API, console `rescue-ap on`) is not kept across a restart.

### 8.2 Improv-serial
Implements the Improv Serial protocol (v1: identify, get-current-state, get-device-info,
get-wifi-networks, send-wifi-settings with an RPC result containing `http://<lan-ip>/`) on the
USB Serial/JTAG port, which it shares with the console. A reader task feeds bytes to
`pl_core/improv.c` (a pure parser and frame builder, host-tested); bytes that don't belong to a
frame are ignored. ESP Web Tools can then flash and set WiFi. Improv only carries WiFi
credentials, so the Tailscale key is entered on the device page that Improv returns as its URL.
A `web/install/` manifest for ESP Web Tools is added in phase 8 (served from GitHub Pages: the
user's choice, later).

### 8.2a Serial console
A line-based console on the same USB Serial/JTAG port: `help`, `status`, `settings` (redacted),
`set <json merge-patch>` (validated like the API, saved, applied at the next boot), `reboot`.
It came first (phase 3), so a device can be provisioned before the web UI exists, and stays as a
bench tool. It asks for no password: whoever holds the USB port can reflash the device anyway.
It never prints secrets, and `set` lines are not logged. Improv frames (§8.2) are told apart
from console lines by their `IMPROV` header when Improv arrives in phase 7.

### 8.3 Button and LED
BOOT (GPIO0, active-low with the internal pull-up; it is a strapping pin, so a hold *during
reset* enters the ROM bootloader, which is expected and documented):
- press ≥ 5 s, release → rescue AP on (the LED switches to the rescue pattern at 5 s as
  feedback);
- press ≥ 15 s, release → **factory reset** (the LED flashes fast from 15 s on; releasing before
  15 s does nothing).

LED (GPIO21, active-low), one pattern table in `pl_core/led.c`:

| State | Pattern |
|---|---|
| no settings (provisioning) | double blink every 2 s |
| connecting / uplink down | 1 Hz blink |
| needs login / auth failed | triple blink every 2 s |
| connected | short 50 ms heartbeat every 5 s (`device.led=false` turns it, and the connecting blink, off) |
| rescue AP on | 4 Hz blink |
| updating (OTA upload or pending verify) | 10 Hz flicker |
| button-hold feedback | overrides everything |

### 8.4 Factory reset
Via the button or the API: stop and destroy MicroLink → `microlink_factory_reset()` (keys, peer
cache, `ml_config`) → erase the `pl_cfg` and `pl_sys` namespaces → erase the coredump →
reboot. The next boot is a first boot: new admin password, new AP PSK, provisioning AP.

---

## 9. MicroLink patches (fork branch `pilotlight`)

Each patch is a separate commit on top of the pinned upstream commit. Each is written to be sent
upstream as-is: it is opt-in, defaults keep current behavior, and it carries its own README/Kconfig
note and host test where it touches pure code.

| # | Patch | Size | Needed for |
|---|---|---|---|
| **P1** ✅ `a5bf1b3` | `microlink_config_t.derp_region` (uint16, 0 = `CONFIG_ML_DERP_REGION`): resolved once in init into `ml->derp_region`, replacing the four `ML_DERP_REGION` uses (`ml_coord.c` ×2, `ml_stun.c`, `ml_derp.c`) | ~20 lines | runtime DERP region (required by the brief) |
| **P2** ✅ `c5888d3` | Runtime control transport: `microlink_config_t.ctrl_transport` (`ML_CTRL_TRANSPORT_DEFAULT`/`_TLS`/`_PLAIN`). New `CONFIG_ML_CTRL_TLS_SUPPORT` compiles the TLS code in without making it the default (`CONFIG_ML_CTRL_TLS` selects it and still sets the default); the 5 `#ifdef CONFIG_ML_CTRL_TLS` call sites in `ml_coord.c` became a runtime check, with inline stubs when the support is not compiled in. `_TLS` without the support → `microlink_init` fails | ~95 lines | Headscale behind HTTPS at runtime (approved: D3) |
| **P3** ✅ `b655bb8` | Getters `microlink_get_vpn_ip6(ml, uint8_t out[16], bool *in_use) → bool` and `microlink_get_derp_status(ml, uint16_t *home_region, bool *connected)` | ~25 lines | status page; tailnet IPv6 interface check |
| **P5** ✅ `676af9c` | Self name and DERP region names: `Node.Name` kept in `ml->self_dns_name` from every MapResponse with a Node (registration, full netmap, streaming updates), `RegionName` kept per region; getters `microlink_get_self_dns_name(ml, buf, len) → bool` and `microlink_get_derp_regions(ml, out[], max) → n` (id, code, name, avoid) | ~90 lines | MagicDNS name in the Host check; DERP region chosen by name |
| P4 (optional, later) | `rebind` also recreates `disco_sock6` | small | only if the hardware tests show the IPv6 DISCO socket going stale after a network change |

Not patched (on purpose): OTA confirm (disabled via Kconfig, our own logic instead); max peers,
priority peer and control host (already runtime); the config httpd (left off).

**Maintaining the fork** (written up in `docs/MICROLINK.md` in phase 2):
```
git -C third_party/microlink fetch upstream
git -C third_party/microlink rebase --onto <new-upstream-commit> <old-upstream-commit> pilotlight
# build + host tests, then push the fork branch and bump the submodule pointer in one commit
```
The submodule always points at a commit that exists on the fork's `pilotlight` branch. Tags
`pilotlight-<date>` on the fork keep old pins reachable after a rebase.

---

### Candidate: zero-copy WireGuard receive (`CONFIG_ML_ZERO_COPY_WG`), off for now
Removes a per-packet internal-RAM allocation and a queue hop on the receive path (every routed
packet), but moves decryption onto `tcpip_thread` (one core), and its raw UDP PCB is bound to the
first non-WireGuard netif in `netif_list`. lwIP prepends new netifs, so the rescue SoftAP
(phase 7) or Ethernet would capture it and WireGuard would stop receiving on the uplink. Plan:
after phase 4, measure throughput through a subnet route (iperf3, off-LAN client) in both modes
on hardware; only if zero-copy clearly wins, add a patch binding the PCB to the active uplink
netif (and re-binding on uplink change), then enable it.

## 10. Testing

**Host tests** (`test/host`, CMake + ctest, `-Wall -Wextra -Werror -fsanitize=address,undefined`,
same pattern as MicroLink): settings (validate, every field boundary, merge-patch, secrets
redaction and keep-on-absent, migrations with fixtures, export/import round-trip), routes glue
(building the MicroLink string, rejection rules, exit-node toggle), host check (literals, IPv6
brackets, mapped addresses, ports, names, rebinding-style inputs such as `deadbeef.cafe`,
oversized input), CSRF rule, rate limiter (simulated clock), auto-revert state machine, ladder
(simulated days of outage, crash loops, interaction with pending apply and OTA), Improv parser
and frames, LED pattern table, WiFi backoff schedule. cJSON and lwIP headers are fetched in CI as
MicroLink does, and `ml_routes.c` is compiled from the submodule.

**CI** (`.github/workflows/ci.yml`): `host-tests` (ubuntu, ASan/UBSan) and `firmware` (container
`espressif/idf:v5.5.6`, `idf.py set-target esp32s3 build`, the size check, the size report in the
job summary, and the binaries uploaded as an artifact). The checkout uses `submodules: recursive`.

**Hardware:** I can't flash anything. Every phase adds items to
`docs/HARDWARE_TEST_CHECKLIST.md` (created in phase 2), and each commit message says what was
verified by build or host tests only.

---

## 11. Decisions from review

- **D1. MicroLink fork:** fork `CamM2325/microlink` under the `spectrumjade` GitHub account, with
  branch `pilotlight`. The submodule points there.
- **D2. Rescue AP:** WPA2-PSK with a random per-device password stored in NVS, printed on the
  serial console at every boot and shown on the authenticated status page. In rescue mode the
  setup page also requires the admin password; on first boot it doesn't.
- **D3. Patch P2** (runtime control-plane TLS): approved.
- **D4. Web UI on the LAN:** on by default. The UI suggests turning it off once tailnet access
  works.
- **D5. UI:** Preact + htm, vendored (no Node toolchain). The rescue setup page stays plain
  HTML/JS.
- **D6. ESP-IDF:** v5.5.6.
- **D7. Workflow:** one commit per phase, directly on `main`.
- **D8. Serial console** (phase 3, §8.2a): added so the firmware is usable before the web UI.
  Since phase 4, changes apply at once by class (§7.1: live in place, WiFi reconnect, MicroLink
  reinit), but without auto-revert until phase 7: a bad WiFi or Tailscale change stays until it
  is fixed over the console. Every log level is compiled in (+~46 KB) so `device.log_level` can raise it at runtime.
