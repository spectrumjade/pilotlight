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

Connect the board over USB and open the console (`idf.py -p <port> monitor`, or any serial
terminal). On its first start the device prints a **web admin password** once, in a banner; note
it. (Missed it? `password reset` on the console prints a new one.) Then give it a WiFi network;
settings are JSON, changed with merge-patches (`help` lists the commands):

```text
> set {"wifi":{"networks":[{"ssid":"HomeWiFi","password":"..."}]}}
Saved and applied: WiFi (reconnecting)
> set {"tailscale":{"auth_key":"tskey-auth-..."}}
> set {"routing":{"subnet_routes":["192.168.1.0/24"],"exit_node":true}}
> status
```

Without an auth key the device prints a login URL on the console instead; open it to add the
device to your tailnet. Advertised routes and the exit node still need approving in the
Tailscale admin console (or an `autoApprovers` policy). `settings` shows the current settings with
secrets hidden. Up to 8 WiFi networks can be listed; they are tried in order.

## Web UI

Open `http://<device address>/` from the same network, or `http://<tailnet address>/` (or the
device's MagicDNS name) from your tailnet, and log in with the admin password. It shows the
connection state, peers and network, and has every setting, a WiFi scan, ping and TCP tests,
the device log, crash reports, backup/restore of the settings, and restart / factory reset.

Plain HTTP on purpose: over the tailnet the traffic is already encrypted by WireGuard, and on the
LAN the login uses a session token rather than sending the password with each request. Requests
must name the device by its address, hostname or a name listed under *Web access* (protection
against DNS rebinding). The short MagicDNS name is the hostname and works as is; the full
`<host>.<tailnet>.ts.net` name works once added there.

The console stays useful: `password reset` for a lost password, `factory-reset yes` to start
over.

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
