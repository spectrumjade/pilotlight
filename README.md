# Pilot Light

Open-source ESP-IDF firmware that turns a small ESP32-S3 board into an always-on
**Tailscale subnet router and/or exit node**, configured at runtime from a web UI. Leave it on
someone's network (a relative's home, a small office) and reach that network remotely over your
tailnet. The Tailscale stack is [MicroLink](https://github.com/CamM2325/microlink).

**Status: early development.** The design is in [docs/DESIGN.md](docs/DESIGN.md). The web UI
doesn't exist yet: for now a device is set up over its USB serial console (below). Settings
changes apply at once (WiFi reconnects, Tailscale restarts); there is no automatic undo for a
bad change yet, so keep the USB cable handy.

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

## First setup (serial console, until the web UI arrives)

Connect the board over USB and open the console (`idf.py -p <port> monitor`, or any serial
terminal). Type `help` for the commands. Settings are JSON, changed with merge-patches:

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
