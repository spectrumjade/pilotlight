# Hardware test checklist

Things that can only be checked on a real board (Seeed XIAO ESP32-S3 unless noted). Everything
else is covered by the firmware build and the host tests in CI. Each phase adds items; tick them
off as they pass on hardware, and note the firmware version you tested.

Results so far: XIAO ESP32-S3 (ESP32-S3 rev v0.2, 8 MB GD flash, 8 MB AP octal PSRAM),
firmware after f7a4004, 2026-12-13.

## Phase 2: skeleton

Flash: `idf.py -p <port> flash monitor` (ESP-IDF v5.5.6).

- [x] Flashes over the native USB port; the console appears on USB Serial/JTAG.
- [x] Boot banner shows the version, `Board: Seeed XIAO ESP32-S3`, running slot `ota_0`, and a reset reason.
- [x] `PSRAM: 8388608 bytes` (octal PSRAM detected at 80 MHz, no PSRAM errors in the boot log).
- [x] Partition table in the boot log matches `partitions.csv` (nvs 64K, otadata, phy_init, nvs_keys, ota_0/ota_1 3584K, coredump 128K).
- [x] The user LED (orange, GPIO21) works and is active-low. (From phase 3 the pattern follows the status: see below.)
- [x] Pressing / releasing BOOT logs `BOOT button pressed` / `released`.
- [ ] Holding BOOT while pressing RESET still enters the ROM download mode (strapping unaffected).
- [ ] No brownout or task-watchdog messages during 10 minutes of running.

## Phase 3: settings, WiFi uplink, MicroLink

Provision over the serial console (`idf.py -p <port> monitor`, then type commands; `help` lists them).

Settings store
- [x] On an erased device (`idf.py erase-flash`, then flash): logs `No settings stored`, the hostname is `pilotlight-xxxxxx` (last 3 bytes of the STA MAC), and it asks for WiFi.
- [x] `settings` prints the defaults; secrets show as `{"set": false}`.
- [ ] `set {"wifi":{"networks":[{"ssid":"<ssid>","password":"<psk>"}]}}` replies `Saved`; `settings` then shows the password as `{"set": true}`, never its value; the PSK does not appear anywhere in the log.
- [x] A bad value is rejected with a path (checked: host bits in a route, unknown field, ctrl_host without a noise key), e.g. `set {"wifi":{"networks":[{"ssid":"x","password":"short"}]}}` → `wifi.networks[0].password: ...`; nothing is saved.
- [x] Settings survive `reboot` (power cycle not yet tried).
- [x] `set {"device":{"log_level":"debug"}}` + `reboot` gives debug logs; `"info"` restores.
- [ ] `set {"device":{"led":false}}` + `reboot`: LED stays off.

WiFi uplink
- [x] With one network: connects in ~3.5 s; `status` shows SSID, IPv4, gateway, RSSI, IPv6 link-local + ULA + global (SLAAC). Device answers ping on IPv4 and global IPv6.
- [ ] The DHCP server / router shows the device under its hostname.
- [ ] WPA3-only (SAE) network connects; WPA2/WPA3 transition network connects.
- [ ] Open network (`"password": ""`) connects.
- [ ] Hidden network (`"hidden": true`) connects.
- [ ] Two networks, the first absent: the scan skips it and the second connects without a 30 s wait.
- [ ] Wrong password: log says `(wrong password?)`, then backoff rounds 2 s, 4 s, 8 s ... capped near 60 s (±20 %).
- [ ] AP switched off while connected: `Lost "<ssid>"`, reconnects when it is back; `status` shows the uplink down meanwhile.
- [ ] Country `"US"` / tx_power_dbm 10 are applied (check `esp_wifi` log line or RSSI drop at the AP).

MicroLink
- [x] Not provisioned (no WiFi): MicroLink is not started; `status` says `not started (no WiFi configured)`.
- [x] No auth key: after WiFi is up, the log prints `Log in to add this device to your tailnet: https://login.tailscale.com/...`; opening it adds the device; state goes to `connected`.
- [ ] With an auth key (`set {"tailscale":{"auth_key":"tskey-auth-..."}}`): joins without interaction; `status` shows the 100.x address and peers.
- [ ] A revoked/expired key logs `auth failed` with the hint.
- [ ] LED: fast blink without uplink, slow blink while Tailscale connects, solid when connected. (Solid when connected: confirmed. Blink patterns: not yet watched.)
- [x] Subnet route: `set {"routing":{"subnet_routes":["<lan>/24"]}}` + `reboot`; the admin console shows the route; once approved, a tailnet client reaches a LAN host. (Phone on cellular loaded the router page at 192.168.7.1.)
- [x] Exit node: `set {"routing":{"exit_node":true}}` + `reboot`; offered in the admin console; once approved, a client using it browses with the LAN's public IP. (Phone on cellular showed the home IP; MicroLink advertises ::/0 too and forwards IPv6 via NAT66.)
- [x] Bad route `192.168.1.1/24` is rejected with `did you mean 192.168.1.0/24?`.
- [ ] Router reboots (DHCP may give a new address): `Network changed: rebinding MicroLink`, the tailnet address keeps working without a device reboot.
- [ ] Headscale: `ctrl_host` + `ctrl_noise_key` set; joins the Headscale server.
- [ ] `max_peers` and `priority_peer` honoured on a tailnet with more peers than the limit.
- [x] `status` stack headroom: every task keeps > 1 KB after WiFi + Tailscale have connected (connected, 14 peers: main 5928, pl_ts 3608, pl_wifi 3680, console 3436, sys_evt 2056, tiT 1808).
- [x] Reachable over the tailnet: a peer pings the 100.x address, 10/10 replies (~9 ms after path setup).
- [x] After a reboot, rejoins WiFi and Tailscale with the stored node key, no login (connected ~11 s after boot).
- [ ] Internal heap: ~96 KB free while connected; minimum ~54 KB after start-up, ~43 KB after routing phone traffic. Watch it over the soak. (After moving TLS buffers to PSRAM, 806968a: 126 KB free, minimum 92 KB. With the web server, phase 5: ~111 KB free, minimum ~71 KB after the API test runs.)
- [ ] Seen once: after the console `reboot` command, the USB serial link stopped answering (console and esptool) while the firmware kept running (LED solid); unplugging fixed it. An earlier `reboot` was fine. Repeat a few times; if it recurs, investigate the restart path (USB Serial/JTAG driver state).
- [ ] MicroLink logs `DISCO PONG for <peer> from an address we did not ping, ignoring` in bursts every ~60 s for one peer (an OPNsense router on the same LAN). Harmless but noisy; candidate for a log-level patch upstream.
- [ ] 24 h soak: no reboots, heap minimum (`status`) stable.

## Phase 4: live settings, MicroLink patches P1–P3, forwarding guard

Changes are made with `set` on the console and must apply without a reboot.

Live apply
- [x] `device.led` off/on: `Saved and applied: device`, the LED follows at once.
- [x] `tailscale.derp_region` 4: MicroLink restarts (~0.3 s teardown), logs `Preferred DERP region from config: 4`, `status` shows `DERP region 4, relay connected`; `null` restores region 9.
- [x] `tailscale.ctrl_transport` `"tls"` against Tailscale: connects to `controlplane.tailscale.com:443`, certificate verified (`TLS established ...`, ~2.3 s handshake), reaches `connected`; `"auto"` goes back to port 80. Cost: free internal heap 96 KB → 66 KB while TLS is up, back to 96 KB after.
- [x] `routing.exit_node` false: restarts advertising only the subnet; `status` shows the tailnet IPv6 address as `assigned, unused`; true again restores `...,0.0.0.0/0` and the IPv6 address in use.
- [x] Two Tailscale changes 2 s apart (second while the first was still connecting): clean teardown and restart.
- [x] `wifi.country` "US" + `tx_power_dbm` 15: `set country: cc=US`, WiFi reconnects in ~6 s, MicroLink **rebinds** (no restart) and is connected again; `null` restores `01`.
- [ ] Hostname change: the tailnet shows the new name after the restart; the router shows it after the next DHCP renewal.
- [ ] Custom control server (Headscale): `ctrl_host` + `ctrl_noise_key` joins it over TLS (auto); switching back to Tailscale clears the peer cache (`peer cache cleared`).

Forwarding guard
- [x] Normal traffic is not caught: `Forwarding guard: 0 packets dropped` after boot and the tests above.
- [x] Subnet route and exit node still work from an off-LAN client (phone on cellular) with the guard in place.
- [x] A LAN host that routes a tailnet address via the device is dropped (3 pings → no replies, `3 packets dropped`): on a Mac on the LAN, `sudo route -n add -host <tailnet peer IP> <device LAN IP>`, `ping` it: no replies, `status` counts drops, the log shows `Dropped a packet from <LAN host> to <peer>`; then `sudo route -n delete -host <tailnet peer IP>`.

## Phase 5: web server, API and UI

Tested from a Mac on the same LAN (192.168.7.x) and over the tailnet, with a scripted API test
(34 checks) run against both addresses, plus the UI in Chrome.

Server and checks
- [x] `GET /` serves the gzipped UI; security headers present; `If-None-Match` gives 304.
- [x] Reachable on the LAN address, the tailnet IPv4 and the tailnet IPv6 address.
- [x] Host check: a foreign name and a rebinding-style name (`deadbeef.cafe`) get 421; the hostname works; a MagicDNS FQDN works after adding it to `web.extra_hosts`; the LAN IP as Host on a tailnet connection gets 421.
- [x] CSRF: POST without `X-PilotLight`, or with `text/plain`, gets 403; DELETE without the header gets 403.
- [x] Sessions: wrong password 401; login ~0.65 s; token works; logout kills it; a reboot logs everyone out.
- [x] Rate limit: 6 wrong logins pass as 401, the 7th gets 429 with `Retry-After`; the right password is also refused while locked; fine after the wait.
- [x] `web.lan` off: a LAN connection is reset before any HTTP (tailnet still works); on again: LAN works. Both off: 422.
- [x] Admin password is never in the log ring (checked via `/api/logs`); `password reset` on the console prints a new one and ends sessions.

API
- [x] status (tailnet IPv4/IPv6, peers with online/direct, uplink, heap, firmware), settings GET redacted, PATCH no-op / 422 with field path / LED live, export redacted, export with secrets needs the password, import of an unchanged export is a no-op, logs, WiFi scan (7 networks, tailnet stayed up), ping (gateway, and a tailnet peer), TCP (by name to controlplane.tailscale.com:443; a closed port times out with a reason), coredump info.
- [ ] Coredump download/delete with a real crash present (provoke one with a debug build).
- [ ] Reboot and factory reset from the UI (factory reset erases the Tailscale key: the device must be removed and re-added in the admin console).
- [ ] WiFi change from the UI (reconnect while the page is open over the tailnet).
- [ ] Settings import from a file exported on another device.

UI
- [x] Login page, Status page (flame lit when connected, flickering while registering after a reboot), WiFi page, Logs page (streaming, colours by level), in Chrome on macOS (dark scheme).
- [ ] Every settings page saves and shows field errors from a 422.
- [ ] Phone browser, narrow layout (section list becomes a scrolling bar at <760 px).
- [ ] Light colour scheme.

Resources
- [x] Stack headroom after the API test runs: httpd 5.4 KB of 8 KB, lwIP thread 2.3 KB (raised to 4 KB stack), others unchanged.
- [x] Firmware image 1.17 MB (67 % of a slot free).

## Phase 6: OTA and strict confirm

Tested on the board with test images built from this tree (`PROJECT_VER=ota-good-1`, and
`ota-bad-1` with `ML_CTRL_TLS_SUPPORT` compiled out while the device was set to
`tailscale.ctrl_transport = tls`, so it could not reach the control server).

Upload refusals (each leaves the device running and healthy)
- [x] bootloader.bin → 422 "not an ESP-IDF app image"; a text file → 422 "not an ESP32 firmware image"; both refused after 288 bytes, before any flash write.
- [x] `Content-Type: application/json` → 403.
- [x] An image renamed to another project → 422 naming it; with `?force=1` it is written, then refused by `esp_ota_end` (the rename broke its hash, as expected).
- [x] A truncated image → 422 "failed verification".
- [x] Content-Length larger than the slot → 413 at once.
- [x] A client that stalls mid-upload: abandoned after the receive timeouts, `uploading` back to false, web server answers again. (httpd serves one request at a time, so the UI waits meanwhile; the stall limit is now 20 s.)
- [x] Upload while the running image is on probation → 409.

Round trips
- [x] `pl_ota_push.py` over the tailnet (100.110.85.8): 54ea4ac → ota-good-1, upload 9 s, confirmed 22 s after boot, script reports OK, exit 0. `last_update = confirmed`.
- [x] During probation `/api/ota` shows `pending_verify`, `confirm_left_s`, `confirm_waiting_for`, and the other slot's version.
- [x] Rollback: ota-bad-1 (can't reach the control server) stayed on probation for 300 s, restarted, and the bootloader returned to ota-good-1. On that boot: "Firmware ota-bad-1 didn't pass its checks and was rolled back", `last_update = rolled_back`, the other slot shows ota-bad-1, and `pl_ota_push.py` reported ROLLED-BACK with exit status 1.
- [x] `pl_ota_push.py` by MagicDNS short name (`pilotlight-a03ba8`): OK, confirmed 22 s after boot. No httpd warnings during probation (the loopback health check reads the whole response).
- [x] Stack headroom after an upload that ran `esp_ota_end` verification: httpd 4.5 KB of 8 KB.
- [ ] Firmware page in a browser: choose a .bin (shows project and version), an .elf is refused before upload, progress bar, the probation note on Status/Firmware, the rolled-back note.
- [ ] Power cut during probation → previous firmware on the next boot (bootloader behaviour, not yet exercised).
- [ ] LED double-blinks during an upload.
- [ ] A 2-device fleet push with `--parallel 2`.

## Phase 7: recovery ladder, auto-revert, rescue AP, Improv, LED and button

Host tests: boot decision (every K/R/prev/LKG case), ladder with simulated time (rung timings,
backoff, pauses, deferral, healthy, LKG promotion), auto-revert (connect, uplink-reconnect rule,
confirm, timeout), LED patterns and button holds, Improv framing (frames inside console noise,
bad checksum/version, RPC validation, result building).

On the board (revert window and ladder timings set to their minimums for the test, then back):
- [x] `/api/status` has the `recovery` block; the AP password is in it (authenticated only).
- [x] Web-access change: `revert_in_s` + `needs_confirm` in the PATCH response; a second risky change gets 409; a live change is still allowed; confirm keeps it; confirming again gets 404.
- [x] Unconfirmed web-access change: undone after 60 s with a restart, not counted as a failed start; `last_event` says why; *restore the undone settings* puts it back on trial; confirmed.
- [x] Tailscale change that can't connect (control server `ctrl.invalid`): undone after 60 s, Tailscale reconnects on the old settings.
- [x] Tailscale change that works (`max_peers`): kept 6 s after saving; 60 s later the settings became last-known-good.
- [x] Ladder (control server broken from the console, i.e. no auto-revert): Tailscale restarted at 60 s, device restarted at 120 s, twice; on the 2nd failed start the device went back to last-known-good, connected, and cleared the count. The broken settings are offered as "undone settings".
- [x] Boot counting: resets from the USB port, API/console restarts, OTA installs and reverts are not counted.
- [x] Rescue AP on via the API: reported on (manual, off in 30 min); the WiFi station and Tailscale stay up; stack headroom fine (pl_recovery raised to 5 KB after 1.7 KB was left; pl_dns 1.5 KB of 3 KB); internal heap minimum 56 KB with the AP running.
- [x] OTA install with phase 7 code: confirmed; the restart into it not counted.
- [ ] Join the rescue WiFi from a phone: captive-portal sheet opens the device page; login works there; nothing but the device is reachable (e.g. the LAN router's page doesn't load).
- [ ] First setup on the AP (needs a factory reset): scan list, save, progress page, the AP goes off a minute after Tailscale connects, admin password works.
- [ ] Improv Serial from ESP Web Tools / improv-wifi.com: device info, network list, set WiFi, URL reported.
- [ ] BOOT held 5 s → rescue AP (LED fast blink at 5 s); 15 s → factory reset (LED flicker at 15 s); a short press does nothing.
- [ ] LED patterns by eye: heartbeat when connected, double blink unprovisioned, triple blink needs login.
- [ ] Rescue AP comes on by itself after R failed starts; safe mode after R+2 (needs a crash loop: e.g. a debug build that panics after loading settings).
- [ ] Power cut while a change is on trial: the window resumes on the next start.
- [ ] Note: once, right after a flash and a quick USB reset, the board's USB serial stopped answering entirely (even esptool couldn't reset it) while the firmware kept running; unplugging fixed it and it didn't recur. Watch for it.

## Backlog round 1 (after phase 7)

UI checked against a local mock API at phone width (390 px) and desktop: no page scrolls
sideways; tables scroll inside their panel; the section bar keeps the current page in view; the
setup page, trial banner, recovery page and login box laid out correctly.

On the board:
- [x] MicroLink P5: status shows the MagicDNS name (`….tail1234.ts.net`) and the relay region by name ("Los Angeles"); `/api/derp-regions` lists 27 regions with names.
- [x] Host check: the full MagicDNS name (any case, trailing dot), its first label and `<hostname>.local` get 200 without being listed under *Web access*; a foreign name and another tailnet's name get 421. The UI loads over the tailnet at `http://<name>.ts.net/`.
- [x] mDNS: `<hostname>.local` resolves from a Mac and the page loads by that name; the web page is announced as `_http._tcp` under the hostname.
- [x] Memory with mDNS: internal heap free ~92 KB (was ~101 KB), minimum ~57 KB; mdns task 2.3 KB of 4 KB stack left.
- [x] Watchdog subscriptions: no watchdog trips with WiFi connected (the indefinite wait now in slices) over the run below; the loopback web self-check passes quietly.
- [ ] Watchdog actually fires on a stuck loop (needs a debug build that blocks one of the watched tasks).
- [ ] Web self-check restarts a device whose httpd is stuck (needs a debug build).
- [ ] Hostname change: `.local` name and the announced service follow it without a restart.
- [ ] Login link end to end on a fresh node (no auth key, device removed from the tailnet): button shown, Status switches to connected by itself after approval.
- [ ] DERP region dropdown: choosing a region by name saves the right number.
- [ ] Favicon shows in the browser tab.
