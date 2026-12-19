# Building

Requires ESP-IDF **v6.1.1**.

```sh
git clone --recurse-submodules https://github.com/spectrumjade/pilotlight
cd pilotlight
idf.py set-target esp32s3
idf.py build                       # fails if the app exceeds 85% of an OTA slot
idf.py -p <port> flash monitor     # keeps the settings on the board
```

No credentials are compiled into the firmware; everything is set at runtime. Don't put secrets in
`sdkconfig.defaults`. Local build overrides (log levels and the like) go in `sdkconfig.local`,
which is git-ignored and applied when `sdkconfig` is created (run `idf.py fullclean` after editing
it).

To build exactly as CI does (pinned `espressif/idf:v6.1.1` container, needs Docker):

```sh
tools/ci_build.sh
```

## Flashing a release without the install page

Unpack the `-usb.zip` of a [release](https://github.com/spectrumjade/pilotlight/releases) and run in that
folder (esptool 5 or newer):

```sh
esptool --chip esp32s3 erase-flash                # only to erase the settings too
esptool --chip esp32s3 write-flash @flash_args
```

## Setting up from the serial console

```
set {"wifi":{"networks":[{"ssid":"Home","password":"..."}]},"tailscale":{"auth_key":"tskey-auth-..."}}
```

The admin password is then a generated one, printed on the first start; `password reset` prints a new
one. Commands: DESIGN.md §9.4.

## Updating devices from a terminal

```sh
read -rs PL_PW; export PL_PW        # the admin password, typed silently
tools/pl_ota_push.py --image pilotlight-1.2.0.bin pilotlight-a1b2c3 100.101.102.103
```

It reports each device as OK, ROLLED-BACK or FAILED. For many devices: `--parallel N`, `--keep-going`.

## Tests

The logic in `components/pl_core` is tested on the host with ASan/UBSan:

```sh
cmake -S test/host -B build-host
cmake --build build-host && ctest --test-dir build-host --output-on-failure
python3 -m unittest discover -s test/tools        # the release tools
```

CI runs these and the firmware build on every push.

## Measuring CPU load

For performance work, put these two lines in `sdkconfig.local` and delete `sdkconfig`:

```
CONFIG_FREERTOS_USE_TRACE_FACILITY=y
CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y
```

The board then logs, every 5 s while a core is more than 25% busy, the load of each core and of the
busiest tasks (`tcpip/0 70%`: pinned to core 0, 70% of it), readable on the Logs page or with
`/api/logs`. The statistics cost about 9 KB of internal RAM, enough for an update to fail its
40 KB check on a busy board: remove the lines again afterwards.

## Other documents

- [DESIGN.md](DESIGN.md): architecture, settings, API, recovery
- [RELEASING.md](RELEASING.md): versions, releases and the install page
- [MICROLINK.md](MICROLINK.md): the MicroLink fork and how to update it
- [HARDWARE_TEST_CHECKLIST.md](HARDWARE_TEST_CHECKLIST.md): what needs a real board
- [BACKLOG.md](BACKLOG.md): enhancements not built yet
