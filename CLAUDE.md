# CLAUDE.md

Pilot Light: ESP-IDF firmware for ESP32-S3 boards (8 MB flash, 8 MB octal PSRAM) that runs a Tailscale subnet router /
exit node (via MicroLink) and is configured from a built-in web UI. Read docs/DESIGN.md for the
architecture; it describes the current system and is the reference for behaviour and API.

## Commands

```sh
# Host unit tests (pure C in components/pl_core, ASan/UBSan) — fast, run after every change
cmake -S test/host -B build-host && cmake --build build-host && ctest --test-dir build-host --output-on-failure

# Firmware (ESP-IDF v6.1.1 activated in the shell)
idf.py build                         # also fails if the app exceeds 85% of an OTA slot
idf.py -p <port> flash monitor

# Exactly as CI (Docker, espressif/idf:v6.1.1); afterwards: rm -rf build sdkconfig
tools/ci_build.sh

# Release tools' tests; version of this checkout
python3 -m unittest discover -s test/tools; tools/version.py

# Install over the network (admin password in PL_PW, never on the command line)
tools/pl_ota_push.py --image build/pilotlight.bin <host>
```

`sdkconfig` is generated from `sdkconfig.defaults` (+ git-ignored `sdkconfig.local`); delete it
after changing the defaults. `managed_components/` is fetched from `dependencies.lock`.

## Layout

- `components/pl_core/` — **pure C, no ESP-IDF headers**: settings schema, validation, routes,
  web checks, sessions, rate limiter, PBKDF2, recovery state machines, LED patterns, Improv framing.
  Logic goes here when it can, with host tests in `test/host/`.
- Other `components/pl_*` are thin ESP-IDF shells: `pl_settings` (NVS), `pl_uplink` (WiFi,
  rescue AP, forwarding guard, mDNS), `pl_ts` (MicroLink), `pl_web` (HTTP/API/UI), `pl_ota`,
  `pl_recovery`, `pl_diag`, `pl_board`. `main/` wires them up and holds the console.
- `ui/` — Preact + htm, no build step; `tools/pack_ui.py` gzips it into the firmware.
- `site/` — the browser install page; `tools/package_release.py` and `tools/build_site.py` make the
  release files and the page (docs/RELEASING.md).
- `third_party/microlink` — submodule on the fork's `pilotlight` branch (docs/MICROLINK.md).

## Rules

- **No credentials in the source, `sdkconfig.defaults` or commits.** Secrets never come back from
  the API (`{"set": bool}`), are never logged, and the console never prints them. Code that copies
  `pl_settings_t` wipes it after use (`memset` before `free`); keep doing that.
- **Every settings write goes through `pl_recovery_apply()`** (web: `PL_APPLY_REMOTE`, which may
  start an auto-revert trial; console/Improv/setup: `PL_APPLY_LOCAL`). Don't write settings or
  NVS keys around it.
- **Adding a setting** touches: defaults, to-JSON, the key lists, parsing and validation in
  `pl_core/src/pl_settings_schema.c`; host tests in `test/host/test_settings.c`; its change class
  (`PL_CHANGE_*`); the UI page; the schema in docs/DESIGN.md §5.2. Some defaults are overridden
  by Kconfig in `components/pl_settings/Kconfig` (`PL_DEFAULT_*`), so change both. A
  backward-incompatible change bumps `PL_SETTINGS_VERSION` with a migration step and fixture.
- **Adding an endpoint:** a handler starting with `pl_web_begin(req, flags, body, &r)` and an entry
  in the table in `pl_web_api.c` (`max_uri_handlers` is 40). Document it in DESIGN §6.3. Non-GET
  requests need `X-PilotLight: 1` and a JSON content type; the UI's `api()` helper sends both.
- **Adding a UI file:** list it in `UI_FILES` in `components/pl_web/CMakeLists.txt`. Text inputs
  need `type="text"` (the CSS matches on it). Check phone width (390 px) as well as desktop.
- **Task watchdog (30 s, panics):** `pl_ts`, `pl_wifi`, `pl_recovery` and the main LED loop are
  subscribed and reset it each pass. Don't block those loops for long; slice long waits (see
  `wait_bits()` in `pl_uplink_wifi.c`). Only call `esp_task_wdt_reset()` from subscribed tasks
  (otherwise IDF logs an error).
- **Don't read the OTA state or map flash from several tasks.** `esp_ota_get_state_partition()`
  and its relatives map the otadata partition on every call, and IDF's mappings aren't reference
  counted: two tasks doing it at once can panic with a cache error. Use `pl_ota_pending()`, which
  is a flag read once at boot.
- **Internal RAM is the scarce resource** (~55–65 KB free with Tailscale connected, less with Ethernet in use; the
  OTA confirm needs 40 KB; 8 MB PSRAM is mostly idle). Check `idf.py size` for options that put code in IRAM.
  Put buffers over a few KB in PSRAM; check stack headroom with the console `status` command
  after changes that add work to a task. CPU load per task: docs/BUILDING.md.
- **Logging has no per-tag levels** (`CONFIG_LOG_TAG_LEVEL_IMPL_NONE`: with them every dropped
  log call cost ~10 µs). `esp_log_level_set()` only works with `"*"`, and setting any other tag
  changes the global level; hold back known noise with `pl_diag_log_mute()`.
- **MicroLink changes** are separate, upstreamable commits on the fork's `pilotlight` branch,
  pushed there, then the submodule pointer is bumped here; update docs/MICROLINK.md. Its files use
  **CRLF** line endings: preserve them (rewriting a file with LF turns the diff into every line).
- **Flashing must keep settings:** never publish a merged image, never move `nvs`, and keep
  `new_install_prompt_erase` in the install manifest (docs/RELEASING.md).
- **Restarts:** use `pl_recovery_restart()` for deliberate ones (not counted as failed starts);
  a bare `esp_restart()` counts as a failed start and feeds the recovery ladder.

## Docs

Keep them describing the current state, with no development history:
- docs/DESIGN.md — architecture, settings schema, API, recovery; update with behaviour changes.
- docs/HARDWARE_TEST_CHECKLIST.md — what only a real board can verify; add unchecked items for
  new hardware-facing behaviour and tick what was verified (say what wasn't).
- docs/BACKLOG.md — enhancements not built yet.
- docs/RELEASING.md — versions (git tags), releases, install page.
- README.md — the user guide: plain words, no internals.
- docs/BUILDING.md — building, flashing and testing.

## Workflow

Commit directly to `main`; CI (host tests + firmware build) must pass. Commit messages say what
was verified on hardware and what only by build or host tests.

Hardware testing: the board's console is on its USB port. The web admin password is printed on
the console at first boot or by `password reset`; keep it out of logs, files in the repo and
command lines. Flashing and quick serial resets in succession have occasionally wedged the USB
link (the firmware keeps running): pause a few seconds after flashing before opening the port; an
unplug clears it.
