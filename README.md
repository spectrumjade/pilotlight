# Pilot Light

Open-source ESP-IDF firmware that turns a small ESP32-S3 board into an always-on
**Tailscale subnet router and/or exit node**, configured at runtime from a web UI. Leave it on
someone's network (a relative's home, a small office) and reach that network remotely over your
tailnet. The Tailscale stack is [MicroLink](https://github.com/CamM2325/microlink).

**Status: early development.** The design is in [docs/DESIGN.md](docs/DESIGN.md). The firmware
does not do anything useful yet.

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
