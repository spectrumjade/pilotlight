# Hardware test checklist

What can only be checked on a real board (Seeed XIAO ESP32-S3 unless noted; "N8R8" is a generic ESP32-S3 board with a NeoPixel and two USB ports). Everything else is
covered by the firmware build and the host tests in CI. Tick items off as they pass, and note the
firmware version you tested. Add items for new features under the matching section.

Results so far: XIAO ESP32-S3 (chip rev v0.2, 8 MB flash, 8 MB octal PSRAM), December 2026.

Most API checks are easiest with a small script that logs in and calls the endpoints
(docs/DESIGN.md §6.3); the console (`idf.py -p <port> monitor`, `help`) covers the rest.

## Board and boot

- [x] Flashes over the native USB port; the console appears on USB Serial/JTAG.
- [x] Boot banner shows the version, `Board: ESP32-S3`, the running slot and the reset reason.
- [x] PSRAM detected (8 MB octal at 80 MHz, no PSRAM errors in the boot log).
- [x] Partition table in the boot log matches `partitions.csv`.
- [x] The user LED (orange, GPIO21) is active-low; BOOT presses are seen.
- [x] N8R8: starts, finds 8 MB PSRAM, the NeoPixel (GPIO48) shows the setup pattern; console and Improv on the native USB port.
- [x] N8R8, port marked UART/COM: update from the install page, WiFi over Improv, *Visit Device*, login to Tailscale.
- [x] N8R8: with a WiFi network that isn't there, the LED state goes from connecting to no uplink after 60 s (read from the debug log).
- [x] N8R8, NeoPixel by eye: setup (blue), connecting (amber), login needed (blue, 3), connected (green).
- [ ] NeoPixel by eye: no WiFi (red, 1), no Tailscale (red, 2), login rejected (red, 3); BOOT held (white, then red).
- [ ] XIAO ESP32-S3 Sense with its camera: the log says GPIO48/38 are in use, or nothing bad happens.
- [x] A 16 MB board: the Waveshare ESP32-S3-ETH (16 MB) runs the image, which uses the first 8 MB.
- [ ] Holding BOOT while pressing RESET still enters the ROM download mode.
- [ ] No brownout or watchdog messages during 10 minutes of running.
- [x] ESP-IDF 6.1.1 image started by a 5.5.6 bootloader in the other slot, rollback armed: settings and Tailscale login kept, confirmed itself.
- [x] The same update over the network on two boards, one of them from release 0.3.0 (ESP-IDF 5.5.6).
- [ ] A rollback from an ESP-IDF 6.1.1 image to a 5.5.6 one.
- [x] WireGuard public key whose bytes 8-11 are no valid address (forced in a test build): crashes on ESP-IDF 6.1.1 without `CONFIG_ESP_NETIF_BRIDGE_EN`, connects with it.
- [ ] 24 h soak: no restarts, internal heap minimum (`status`) stable.
- [x] `/api/status` polled flat out for 9 minutes (9,500 requests): no restart (609516d). Repeat after changes to `pl_ota` or anything that maps flash.
- [ ] Watch for: twice, right after flashing or a quick USB reset, the board's USB serial stopped answering (even esptool couldn't reset it) while the firmware kept running; unplugging fixed it, and repeating the same steps didn't reproduce it. Likely the host's USB link to the S3's USB Serial/JTAG; investigate if it recurs.

## Ethernet (Waveshare ESP32-S3-ETH)

Tested on a Waveshare ESP32-S3-ETH (W5500, chip rev v0.2, 16 MB flash, 8 MB octal PSRAM) and a generic
ESP32-S3 dev board without Ethernet (8 MB flash, 8 MB PSRAM), December 2026, with the build of the
commit that added Ethernet.

- [x] Recognised at start: `W5500 Ethernet found`, `Board: Waveshare ESP32-S3-ETH`; the NeoPixel on GPIO21 shows the setup pattern (blue, 4 Hz).
- [x] Generic dev board with the same image: `Board: ESP32-S3`, no Ethernet lines, settings kept (WiFi, subnet route, exit node), Tailscale reconnects; free internal heap with Tailscale connected 66 KB (69 KB before the change: the DMA code the W5500 needs).
- [x] LEDs by eye with this image: the Waveshare's NeoPixel and the generic dev board's give the green heartbeat when connected.
- [ ] XIAO ESP32-S3 with this image (GPIO9 is on its header): not recognised as an Ethernet board; LEDs as before.
- [x] No cable: the driver starts without errors; `status` shows `ethernet down`.
- [x] Cable: link 100 Mbit/s full duplex, DHCP address, IPv6 (link-local, ULA, SLAAC); ping, the web UI, `<hostname>.local` and the announced `_http._tcp` service all work over Ethernet.
- [ ] No WiFi settings, cable only: Tailscale starts over Ethernet and the login link works.
- [x] Ethernet and WiFi on the same subnet: Ethernet in use, WiFi standing by connected; the web UI answers on both addresses; the device's own connections to the LAN leave from the Ethernet address (TCP test to a listener on a Mac).
- [x] Cable pulled with Tailscale connected: WiFi takes over in the same millisecond; pings to the tailnet address from the LAN stop for 4.5 s; Tailscale shows connected again after 8 s. Plugged back in: Ethernet is used 10 s after it has an address; no pings lost. No driver errors.
- [x] `ethernet.enabled` off and on over the web: the same switch both ways (Tailscale reconnected in 4.4 s and 5.3 s), both changes kept; turning it off logs no driver errors. From the console too.
- [x] A WiFi change while on Ethernet is kept 15 s later (Tailscale never drops).
- [x] Firmware updates over Ethernet with `pl_ota_push.py`: uploaded in 12 s, confirmed (several times).
- [x] Internal RAM with Tailscale connected: 57 KB free with Ethernet in use, 59 KB on WiFi with Ethernet off since boot (before the SPI driver left IRAM); Ethernet costs about 9 KB while on. `w5500_tsk` stack headroom about 2650 B.
- [x] Exit-node throughput (iPhone speed test): about 2 Mbit/s over Ethernet, 6 over WiFi on the same board. Unchanged by interrupt-driven SPI transfers, 26.67 MHz SPI and cheaper log calls. Cause: bursts of large pings from a Mac get at most 12 to 14 answers over Ethernet whatever their length (the W5500's 16 KB receive buffer), 32 of 32 over WiFi. Forcing the link to 10 Mbit/s (full or half duplex) left it down on the managed switch used.
- [x] Interrupt-driven SPI at 26.67 MHz with the bus held (0.5.1 build): Ethernet at 100 Mbit/s, no SPI errors; Ethernet off and on again over the web logs no driver error lines (log mute) and logging carries on; both changes kept; 57 KB internal RAM free with Ethernet in use and Tailscale connected.
- [ ] `w5500_tsk` stack headroom with interrupt transfers, the task on core 1 (console `status`; the board wasn't on USB).
- [x] Generic dev board with the 0.5.1 build (flashed over USB): `Board: ESP32-S3`, no Ethernet lines, settings kept, WiFi and Tailscale back with both routes; 66.9 KB internal RAM free with Tailscale connected (66.3 KB with 0.5.0); stack headroom as before.
- [ ] Cable only, no WiFi settings, cable pulled: the setup WiFi comes on after 20 s, offers the setup page while the admin password is still the generated one, and goes once the cable is back (a minute after, with nobody joined).
- [ ] Improv over USB with a cable in: reports the Ethernet address (with the first-password link while the password is generated); WiFi sent over Improv while on Ethernet reports success.
- [ ] Two networks with different DNS servers on Ethernet and WiFi: names resolve with the active uplink's servers after each switch (exit-node DNS too).
- [ ] Subnet route and exit node through Ethernet from a tailnet client off the LAN; throughput compared with WiFi.
- [ ] Hostname change: the router shows it for the Ethernet lease after the next renewal.
- [ ] 24 h on Ethernet with WiFi standing by: no restarts, heap minimum stable.

## Settings and console

- [x] On an erased device: logs `No settings stored`, hostname `pilotlight-xxxxxx` (last 3 bytes of the station MAC), rescue AP comes up for setup.
- [x] `settings` prints the settings with secrets as `{"set": false|true}`, never their values.
- [ ] After `set` with a WiFi password, the password appears nowhere in the log.
- [x] Bad values are refused with a path (host bits in a route with the corrected prefix, unknown field, `ctrl_host` without a Noise key); nothing is saved.
- [x] Settings survive a restart (a power cut not yet tried).
- [x] Changes apply without a restart: `device.led` and `log_level` at once; `derp_region`, `ctrl_transport` and routes restart MicroLink cleanly (also two changes 2 s apart); `wifi.country` + `tx_power_dbm` reconnect WiFi and MicroLink rebinds without restarting.
- [ ] Hostname change: the tailnet shows the new name after the restart, the router after the next DHCP renewal, and `<hostname>.local` and the announced web service follow at once.
- [ ] Settings import from a file exported on another device.

## WiFi

- [x] One network: connects in a few seconds; `status` shows SSID, IPv4, gateway, RSSI and IPv6 (link-local, ULA, SLAAC global); the device answers ping on IPv4 and IPv6.
- [ ] The router's DHCP list shows the device under its hostname.
- [ ] WPA3-only and WPA2/WPA3 transition networks connect.
- [ ] Open network (`"password": ""`) connects.
- [ ] Hidden network (`"hidden": true`) connects.
- [ ] Two networks, the first absent: the scan skips it and the second connects without waiting 30 s.
- [ ] Wrong password: log says `(wrong password?)`, then backoff rounds 2 s, 4 s, 8 s … capped near 60 s (±20%).
- [ ] Access point switched off while connected: `Lost "<ssid>"`, reconnects when it's back.
- [ ] Router restart with a new DHCP address: `Network changed: rebinding MicroLink`, the tailnet address keeps working without a device restart.
- [ ] WiFi change from the web UI while the page is open over the tailnet: reconnects, the change is kept.

## Tailscale

- [x] No WiFi settings: MicroLink isn't started.
- [x] No auth key: once WiFi is up, the log shows the login link; approving it adds the device and it connects.
- [x] Login link on a fresh node from the web UI (erased, WiFi set over Improv, no auth key): the *Log in to Tailscale* button worked and Status switched to connected without reloading.
- [ ] With an auth key: joins without interaction.
- [ ] A revoked or expired key: `auth failed` with a hint, triple-blink LED, Status says so.
- [x] After a restart, rejoins with the stored node key (connected ~11 s after boot).
- [x] Reachable over the tailnet: a peer pings the 100.x address.
- [x] Subnet route: advertised; once approved, a tailnet client (phone on cellular) reaches a LAN host.
- [x] Exit node: offered; once approved, a client browses with the LAN's public IP (IPv6 through NAT66 too). Turning it off leaves the tailnet IPv6 address assigned but unused.
- [x] Exit node from a phone on cellular, by IP address: `http://1.1.1.1/cdn-cgi/trace` shows the home IP and a LAN host's page loads (609516d).
- [x] Exit-node DNS: names resolve on a phone using the device as exit node (95 queries answered, none failed or refused).
- [ ] Exit-node DNS: names local to the LAN resolve too.
- [x] Internal memory under load: speed tests from a phone on the same WiFi (direct connection, exit node, 2-3 Mbit/s) leave at least 50 KB free, with no restart or Tailscale drop (b317d0b).
- [x] The same with the UART console, NeoPixel support, the 32 KB instruction cache, the packet path at `-O2` and AMPDU: exit-node speed tests, about 5.5 Mbit/s down and 6 up, leave at least 53 KB free (read every 3 s), no restart or Tailscale drop. Lowest since start 40 KB, at startup. With AMPDU off, tested before and after: about 3 Mbit/s.
- [ ] Exit-node DNS under load: many parallel lookups from a tailnet peer all answered, no restart; bad requests refused; port 8053 closed on the LAN address.
- [x] Subnet route: a phone on cellular (relayed), not using an exit node, reaches a LAN host through an advertised `/32`, and split DNS to that address works; the other router for the subnet was offline (b317d0b).
- [x] Subnet route for a whole subnet (`/24`): the same phone reaches two LAN hosts, and names resolve by split DNS to a server in the subnet; the other router was offline (b317d0b).
- [x] Direct connection over IPv6 to a phone on cellular, behind a difficult IPv4 NAT: direct about 12 s after leaving WiFi, and again about 10 s after a reconnect with a new address; no restart, at least 47 KB internal memory free.
- [x] Port mapping: OPNsense (MiniUPnPd) grants a port by PCP, NAT-PMP and UPnP (each tried alone), a different one as 51820 is taken there, and the same one after a restart.
- [x] Direct connection over IPv4: a phone on cellular connects directly in about 3 s to a test build without IPv6, with a UPnP-mapped port behind a difficult NAT.
- [x] Port mapping turned off in the settings: the router drops the port at once (PCP); turned on again: the same port is back. NAT-PMP and UPnP release not tried.
- [ ] Port mapping: comes back after the router restarts; a router that refuses or has none only logs it; double NAT.
- [ ] Direct connection over IPv4 without port mapping: a peer behind an ordinary NAT, and UDP 51820 forwarded by hand behind a difficult one.
- [ ] A `/32` takes priority over another online router's wider route.
- [x] `ctrl_transport = tls` against Tailscale: certificate verified, connected. Internal memory while up not measured since the TLS buffers moved to PSRAM.
- [x] Status shows the MagicDNS name and the relay region by name; `/api/derp-regions` lists the regions with names.
- [x] Relay region chosen by name on the Tailscale page (Los Angeles) saves and takes effect.
- [ ] Headscale: `ctrl_host` + `ctrl_noise_key` joins over TLS; switching back to Tailscale clears the peer cache.
- [ ] `max_peers` and `priority_peer` honoured on a tailnet with more peers than the limit.
- [ ] Noted: MicroLink logs `DISCO PONG for <peer> from an address we did not ping, ignoring` in bursts for one peer (a router on the same LAN). Harmless; a candidate for a quieter log level upstream.

## Clock

- [x] After a restart: `Clock set over NTP` within a few seconds of WiFi connecting, with the right time; console `status` agrees.
- [ ] The same after a power cut.
- [x] The relay connects both before the clock is set (clock cleared, `time.ntp_server` set to an address that doesn't answer) and after it, with certificate dates checked.
- [ ] A certificate outside its dates is refused once the clock is set.
- [x] Restart (console `reboot`): the clock is right at once, before the first NTP answer.
- [ ] Logs page shows local times, also for lines from before the clock was set; the download is in UTC.
- [x] `time.ntp_server` set to a LAN server (from the console) takes effect without a restart; cleared again goes back to the public ones. A server that doesn't answer is harmless.
- [ ] Still synced after a day (Status: under an hour ago), and within seconds of a WiFi outage ending.
- [x] Stack headroom of `tcpip` (lwIP, runs SNTP) with the console `status` command: ~2200 B with the rescue AP on.

## Forwarding guard

- [x] Normal traffic isn't caught (0 drops after boot and the tests above); subnet route and exit node work with the guard in place.
- [x] A LAN host that routes a tailnet address via the device is dropped and counted (on a Mac: `sudo route -n add -host <peer> <device LAN IP>`, ping, then `sudo route -n delete -host <peer>`).
- [ ] Rescue AP clients reach only the device (e.g. the LAN router's page doesn't load from a phone joined to it).

## Web server and UI

- [x] Serves the gzipped UI with the security headers; `If-None-Match` gives 304.
- [x] Reachable on the LAN address, the tailnet IPv4 and IPv6 addresses, `<hostname>.local` (mDNS, from a Mac) and the MagicDNS name over the tailnet.
- [x] Host check: a foreign or rebinding-style name (`deadbeef.cafe`) and another tailnet's name get 421; the hostname, `<hostname>.local`, the full MagicDNS name (any case, trailing dot) and its first label work; the LAN IP as Host on a tailnet connection gets 421.
- [x] CSRF: POST without `X-PilotLight`, or with `text/plain`, gets 403.
- [x] Sessions: wrong password 401; logout ends the session; a restart logs everyone out.
- [x] Password hashing on the SHA peripheral: 90 ms, same hash as Python's `hashlib` and the mbedTLS versions; a wrong password is refused in about 110 ms.
- [ ] Login with a password stored by a build that still used mbedTLS's PBKDF2.
- [x] Rate limit: the 7th wrong login gets 429 with `Retry-After`; the right password is refused while locked.
- [x] `web.lan` off: LAN connections are closed before any HTTP; tailnet still works. Both off: 422.
- [x] The admin password never reaches the log ring; `password reset` prints a new one and ends sessions.
- [x] API: status, settings (redacted), PATCH (no-op, 422 with field path, live change), export with and without secrets, import of an unchanged export, logs, WiFi scan (tailnet stays up), ping, TCP test, coredump info.
- [x] UI in Chrome on macOS (dark scheme): login, Status (flame lit / flickering), WiFi, Logs.
- [ ] Every settings page saves and shows field errors from a 422.
- [x] Tailscale settings saved twice in a row without reloading: each time the trial note appears at the top, the message by Save turns into "Tailscale reconnected" when the note goes, then fades.
- [x] Phone browser: the layout fits the screen (checked on a phone).
- [ ] Phone browser: tapping a text field doesn't zoom the page in (fields are 16 px on narrow screens; pinch zoom stays available on purpose, for accessibility).
- [ ] Light colour scheme.
- [x] Favicon shows in the browser tab.
- [ ] Coredump download and delete with a real crash present (provoke one with a debug build).
- [x] Restart from the UI.
- [ ] Factory reset from the UI (erases the node key: remove and re-add the device in the admin console).

## Network browser

- [ ] A scan finds the devices a computer on the same network sees (macOS: `dns-sd -B _services._dns-sd._udp`), with addresses. Partly: most service types match a Mac's count, but each scan misses some (often `_esphomelib`, `_lutron`, `_printer`, and most of 135 Matter entries).
- [ ] Network page with a real scan: takes about 20 s, progress shows, the rest of the UI answers meanwhile. (Scan time measured from the console: 17 to 20 s.)
- [ ] Web page links open over the tailnet with the LAN's subnet route approved.
- [x] Ten scans in a row: no restart, internal memory returns to what it was, `<hostname>.local` still answers.
- [x] Stack headroom during a scan: `pl_mdns_scan` 3456 B, `mdns` 1736 B.
- [ ] Without WiFi (over the rescue AP): says so instead of scanning.

## Firmware updates

Tested with images built from this tree: a good one, and a bad one that can't reach the control
server (TLS compiled out while the device was set to `ctrl_transport = tls`).

- [x] Refused before any flash write: bootloader.bin and a text file (422 after 288 bytes), JSON content type (403), another project's image (422 naming it), Content-Length over the slot size (413 at once).
- [x] With `?force=1` another project's image is written, then refused by verification; a truncated image → 422.
- [x] A client that stalls mid-upload is dropped after 20 s and the server answers again.
- [x] Upload while the running firmware is on probation → 409.
- [x] `pl_ota_push.py` over the tailnet and by MagicDNS short name: upload ~9 s, confirmed ~22 s after boot, OK, exit 0, `last_update = confirmed`; probation details visible in `/api/ota` meanwhile.
- [x] Rollback: the bad image stayed on probation for 300 s, restarted, and the bootloader returned to the good one; logged, `last_update = rolled_back`, push script reported ROLLED-BACK with exit 1; that boot wasn't counted as failed.
- [x] Firmware page in a browser: uploaded a .bin, the device restarted into it and confirmed.
- [ ] Firmware page details: an .elf is refused before upload; the rolled-back note after a failed update.
- [ ] Power cut during probation → previous firmware on the next boot.
- [ ] LED flickers (10 Hz) during an upload and probation.
- [ ] Fleet push to 2 devices with `--parallel 2`.

## Recovery

Timings shortened for the tests (revert window and ladder at their minimums), then restored.

- [x] `/api/status` has the `recovery` block (rescue AP password only with a session).
- [x] Web-access change: `revert_in_s` + `needs_confirm`; a second risky change gets 409; a live change still applies; confirm keeps it; confirming again gets 404.
- [x] Unconfirmed web-access change: undone after the window with a restart, not counted as failed; `last_event` says why; *Restore the undone settings* puts it back on trial.
- [x] Tailscale change that can't connect: undone after the window; Tailscale reconnects on the old settings.
- [x] Tailscale change that works: kept within seconds; becomes last-known-good after `lkg_promote_after_s`.
- [x] Ladder (control server broken from the console, so no trial): Tailscale restarted at 60 s, device restarted at 120 s, twice; at the 2nd failed start it went back to last-known-good, connected and cleared the count; the broken settings are offered for restore.
- [x] Not counted as failed: USB resets, API/console restarts, firmware installs, reverts.
- [ ] Rescue AP comes on by itself after R failed starts; safe mode after R+2 (needs a crash loop, e.g. a debug build that panics after loading settings), and restoring from safe mode.
- [ ] Power cut while a change is on trial: the window resumes on the next start.
- [x] No watchdog trips in normal running; the loopback web self-check passes quietly.
- [ ] The watchdog fires on a stuck loop (debug build that blocks a watched task).
- [ ] The web self-check restarts a device whose HTTP server is stuck (debug build).

## Rescue AP, setup, Improv, button and LED

- [x] Rescue AP on from the API: on (manual, off in 30 min) while WiFi and Tailscale stay up.
- [ ] Joined from a phone: the captive-portal sheet opens the device page; login works there.
- [ ] First setup on the AP (after a factory reset): network scan, save, progress; with the phone still joined, the AP stays until a minute after Tailscale connects (or a minute after the phone leaves); the chosen admin password works.
- [x] Flash from the browser with ESP Web Tools (merged image at offset 0, erase ticked), then WiFi over Improv Serial in the same dialog: flashed cleanly, WiFi set, connected.
- [x] Install page, board with settings, *Update*: WiFi and the Tailscale identity are kept, and the new version runs. (*Erase device* unticked, for a board that isn't recognized: not tried.)
- [x] Install page, *Erase User Data*: the whole flash is wiped (the other slot too) and the board starts unprovisioned. (*Erase device* ticked, for a board that isn't recognized: not tried.)
- [x] One-time password link: reported over Improv only while the password is a generated one, logs in, works once; wrong tokens get 403; token and password stay out of the log. (Generated state forced by a test build.)
- [x] After a wipe from the install page: WiFi in the dialog, then *Visit Device* asks for an admin password and logs in.
- [x] Right after an update without erase, the ESP Web Tools menu shows *Visit Device* and *Change Wi-Fi* without a refresh once WiFi is up.
- [ ] Release `-usb.zip` with `esptool write-flash @flash_args` (esptool 5): settings kept.
- [ ] After WiFi is set over Improv, the setup AP turns off about a minute after WiFi connects without a restart (it used to stay on until Tailscale connected).
- [ ] BOOT held 5 s → rescue AP (LED 4 Hz from 5 s); 15 s → factory reset (10 Hz from 15 s); a short press does nothing.
- [ ] LED patterns by eye: heartbeat when connected, 1 Hz while connecting, double blink without WiFi settings, triple blink when a login is needed, 4 Hz with the rescue AP on; `device.led = false` turns off the heartbeat and connecting blink.

## Resources

Figures with WiFi and Tailscale connected (14 peers), mDNS on, after the API tests (an older build; for
current figures see the Ethernet section):

- [x] Internal heap ~92 KB free, minimum ~50–57 KB (TLS control connection: ~30 KB less while up).
- [x] Stack headroom (bytes, `status`): main ~5900, pl_ts ~3400, pl_wifi ~3600, console ~3300, sys_evt ~2100, tiT ~2800, httpd ~4500 after an upload's verification, pl_recovery ~4000, pl_dns ~1500, mdns ~2300.
- [x] Firmware image ~1.2 MB (well under the 85% slot limit).
