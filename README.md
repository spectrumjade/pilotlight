# Pilot Light

Open-source ESP-IDF firmware that turns a small ESP32-S3 board into an always-on
**Tailscale subnet router and/or exit node**, configured at runtime from a web UI. Leave it on
someone's network (a relative's home, a small office) and reach that network remotely over your
tailnet. The Tailscale stack is [MicroLink](https://github.com/CamM2325/microlink).

**Status: early development.** The design is in [docs/DESIGN.md](docs/DESIGN.md). A new device
gets its first WiFi network over the USB serial console; after that everything is in the web
UI. Settings changes apply at once (WiFi reconnects, Tailscale restarts); there is no automatic
undo for a bad change yet, and no firmware update over the network, so keep the USB cable handy.

## Building

Requirements: ESP-IDF **v5.5.6**, and a Seeed XIAO ESP32-S3 (8 MB flash, 8 MB PSRAM).

```sh
git clone --recurse-submodules <this repo>
cd pilotlight
idf.py set-target esp32s3
idf.py build                       # fails if the app exceeds 85% of an OTA slot
idf.py -p <port> flash monitor
```

No credentials are compiled into the firmware; everything is set at runtime. Don't put secrets
in `sdkconfig.defaults`. Local build overrides (log levels and the like) go in
`sdkconfig.local`, which is git-ignored and applied when `sdkconfig` is created (run
`idf.py fullclean` after editing it).

To build exactly as CI does (pinned `espressif/idf:v5.5.6` container, needs Docker):

```sh
tools/ci_build.sh
```

## First setup

A freshly flashed device has no settings, so it opens the setup WiFi `PilotLight-XXXX`. Its
password is printed on the serial console (`idf.py monitor`, or any serial terminal) along with
the web admin password. Then either:
- join that WiFi and open `http://192.168.4.1/`: choose the WiFi network, optionally paste a
  Tailscale auth key, and choose an admin password; or
- use [Improv Serial](https://www.improv-wifi.com/) over USB (e.g. ESP Web Tools) to set the
  WiFi network, then open the address it reports; or
- type into the serial console:
  `set {"wifi":{"networks":[{"ssid":"Home","password":"..."}]},"tailscale":{"auth_key":"tskey-auth-..."}}`

Without an auth key, a Tailscale login link appears on the Status page (and the serial console)
once WiFi is connected. `password reset` on the console prints a new admin password at any time.

## Web UI

Open `http://<hostname>.local/` (or the device's address) from the same network, or its MagicDNS
name (`http://<hostname>/`, or the full `<hostname>.<tailnet>.ts.net`) or tailnet address from
your tailnet, and log in with the admin password. The Status page shows the full name. It shows the
connection state, peers and network, and has every setting, a WiFi scan, ping and TCP tests,
the device log, crash reports, backup/restore of the settings, and restart / factory reset.

Plain HTTP on purpose: over the tailnet the traffic is already encrypted by WireGuard, and on the
LAN the login uses a session token rather than sending the password with each request. Requests
must name the device by its address, hostname, `<hostname>.local`, its MagicDNS name (short or
full, as the tailnet knows it) or a name listed under *Web access* (protection against DNS
rebinding). On the LAN the device answers mDNS for `<hostname>.local` and announces the web page
(`_http._tcp`) while LAN access to it is on.

The console stays useful: `password reset` for a lost password, `factory-reset yes` to start
over.

## Recovery

The device looks after itself when left alone:
- If Tailscale stays disconnected it restarts Tailscale (after 5 min), then itself (after 15 min,
  waiting longer after each failed start, up to an hour).
- After 3 failed starts in a row it goes back to the last settings that worked (*last-known-good*:
  settings become that after 10 min connected), and after 4 it also opens the rescue WiFi.
- A change to WiFi, Tailscale or web access made over the web is **on trial** for 3 minutes: if
  Tailscale doesn't reconnect (or, for web access, the page can't reach the device any more), it
  is undone and the device restarts. The undone settings can be restored from *Recovery*.

All the timings are under *Settings › Recovery*. Restarts you ask for, firmware rollbacks and
resets from the USB port don't count as failed starts.

**Rescue WiFi.** `PilotLight-XXXX`, with a password shown on the *Recovery* page and printed on
the serial console at every start. It comes on when the device has no WiFi settings, after
repeated failed starts, or when you hold **BOOT for 5 seconds** (the LED switches to a fast blink:
let go). Join it and open `http://192.168.4.1/` (phones usually open it by themselves). Holding
BOOT for **15 seconds** (the LED flickers) is a factory reset.

**LED:** heartbeat = connected; 1 Hz blink = connecting; double blink = no WiFi settings; triple
blink = Tailscale needs a login; fast blink = rescue WiFi on; flicker = firmware update.

## Firmware updates

Build, then install `build/pilotlight.bin` from the *Firmware* page, or from a terminal:

```sh
read -rs PL_PW; export PL_PW        # the admin password, typed silently
tools/pl_ota_push.py --image build/pilotlight.bin pilotlight-a03ba8 100.101.102.103
```

The device writes the image to its other slot and restarts into it. The new firmware is on
probation until it has been connected to Tailscale for 10 s and its web server answers (5 min by
default, `ota.confirm_timeout_s`). If that doesn't happen, or it crashes or loses power first, the
device goes back to the previous firmware by itself and says so on the Status and Firmware
pages. The push script reports each device as OK, ROLLED-BACK or FAILED.

## Host tests

The pure-logic modules (`components/pl_core`) are unit-tested on the host with ASan/UBSan:

```sh
cmake -S test/host -B build-host
cmake --build build-host && ctest --test-dir build-host --output-on-failure
```

## Docs

- [docs/DESIGN.md](docs/DESIGN.md): architecture, settings, API, recovery
- [docs/MICROLINK.md](docs/MICROLINK.md): the MicroLink fork and how to update it
- [docs/HARDWARE_TEST_CHECKLIST.md](docs/HARDWARE_TEST_CHECKLIST.md): what needs a real board
- [docs/BACKLOG.md](docs/BACKLOG.md): enhancements planned after the initial phases
