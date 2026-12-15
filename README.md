# Pilot Light

Open-source ESP-IDF firmware that turns a small ESP32-S3 board into an always-on
**Tailscale subnet router and/or exit node**, configured at runtime from a web UI. Leave it on
someone's network (a relative's home, a small office) and reach that network remotely over your
tailnet. The Tailscale stack is [MicroLink](https://github.com/CamM2325/microlink).

It is built to stay reachable without anyone on site: a bad settings change undoes itself, new
firmware rolls back if it can't reconnect, and repeated failures fall back to the last settings
that worked and then open a rescue WiFi.

## Hardware

An **ESP32-S3 board with at least 8 MB flash and 8 MB PSRAM**, and a USB power supply. Module names
ending in **R8**, such as N8R8 and N16R8, fit; so does the Seeed XIAO ESP32-S3. Boards with 2 MB PSRAM
(R2) or none don't work, nor do those with octal flash (N32R8V). One firmware image serves all of them.

The status LED works if it is the XIAO's, or a NeoPixel on GPIO48 or GPIO38, where most boards have it.

| NeoPixel | Meaning |
|---|---|
| green | connected (a short flash every 5 s) |
| amber | connecting, give it a moment |
| blue | waits for you: fast = join its setup WiFi, 3 blinks = log in to Tailscale |
| red | problem: 1 blink = no WiFi, 2 = Tailscale can't be reached, 3 = login rejected, 4 = safe mode |
| white | BOOT is held, or an update is running |

A single-color LED blinks the same way.

The serial console is on the board's USB port; if it has two ("USB" and "UART" or "COM"), on both.

## Installing

Open the [install page](https://pilotlight.gerace.dev/) in Chrome or Edge on a computer,
plug in the board and follow the steps. On a board that already runs Pilot Light, leave
*Erase device* unticked to keep its settings.

Or download the `-usb.zip` of a [release](https://github.com/spectrumjade/pilotlight/releases),
unpack it, and in that folder run `esptool --chip esp32s3 write_flash @flash_args` (this keeps the
settings too; run `esptool --chip esp32s3 erase_flash` first to erase them). Then go on with
[First setup](#first-setup).

## Building and flashing

Requirements: ESP-IDF **v5.5.6**.

```sh
git clone --recurse-submodules <this repo>
cd pilotlight
idf.py set-target esp32s3
idf.py build                       # fails if the app exceeds 85% of an OTA slot
idf.py -p <port> flash monitor
```

No credentials are compiled into the firmware; everything is set at runtime. Don't put secrets in
`sdkconfig.defaults`. Local build overrides (log levels and the like) go in `sdkconfig.local`,
which is git-ignored and applied when `sdkconfig` is created (run `idf.py fullclean` after editing
it).

To build exactly as CI does (pinned `espressif/idf:v5.5.6` container, needs Docker):

```sh
tools/ci_build.sh
```

## First setup

A freshly flashed device has no settings, so it opens the setup WiFi `PilotLight-XXXX`. Its
password is printed on the serial console (`idf.py monitor`, or any serial terminal) at every
start. Then either:
- join that WiFi and open `http://192.168.4.1/` (phones usually open it by themselves): choose the
  WiFi network, optionally paste a Tailscale auth key, and choose an admin password; or
- use [Improv Serial](https://www.improv-wifi.com/) over USB, as the install page does, to set the
  WiFi network, then open the link it reports: the page asks you to choose the admin password; or
- type into the serial console:
  `set {"wifi":{"networks":[{"ssid":"Home","password":"..."}]},"tailscale":{"auth_key":"tskey-auth-..."}}`

Without an auth key, a *Log in to Tailscale* button appears on the Status page once WiFi is
connected (the link is also printed on the console). A device set up from the console has
a generated admin password, printed there on the first start; `password reset` prints a new one at any
time.

## Tailscale setup

- **Auth key:** a tagged, reusable or one-off key with **key expiry disabled** for the device is
  the robust choice. A device added by interactive login can't renew an expired node key by
  itself.
- **Routes:** set them on the *Routing* page, then approve each subnet route and the exit node in
  the Tailscale admin console (Machines → the device → Edit route settings), or let
  `autoApprovers` do it. The client must accept subnet routes too: if an approved subnet isn't
  reachable, look for the subnet routing option in its Tailscale app's settings.
- **Access policy:** MicroLink enforces your tailnet policy, so with a custom policy the admins
  need access to port 80 on the device for the web UI. An example with a `tag:pilotlight` tag:

```jsonc
{
  "tagOwners": { "tag:pilotlight": ["autogroup:admin"] },
  "acls": [
    // the web UI, for admins
    { "action": "accept", "src": ["autogroup:admin"], "dst": ["tag:pilotlight:80"] },
    // the network behind it, and the exit node, for members
    { "action": "accept", "src": ["autogroup:member"], "dst": ["192.168.1.0/24:*", "autogroup:internet:*"] }
  ],
  "autoApprovers": {
    "routes":   { "192.168.1.0/24": ["tag:pilotlight"] },
    "exitNode": ["tag:pilotlight"]
  }
}
```

- **As an exit node,** the device also answers its clients' DNS, using the DNS servers of the
  network it is on. If the firewall or another device already routes the same subnet, Tailscale
  sends that subnet's traffic there instead.
- **Headscale:** set the control server and its Noise public key on the *Tailscale* page (the key
  is at `https://<server>/key?v=131`). A custom server is reached over HTTPS by default.

## Web UI

Open `http://<hostname>.local/` (or the device's address) from the same network, or from your
tailnet its MagicDNS name (`http://<hostname>/`, or the full `<hostname>.<tailnet>.ts.net` shown on
Status) or tailnet address, and log in with the admin password. It shows the connection state,
peers and network, and has every setting, a WiFi scan, ping and TCP tests, the device log, crash
reports, backup and restore of the settings, firmware updates, and restart / factory reset.

Plain HTTP on purpose: over the tailnet the traffic is already encrypted by WireGuard, and on the
LAN the password is sent once per session rather than with each request. Requests must name the
device by its address, hostname, `<hostname>.local`, its MagicDNS name or a name listed under
*Web access* (protection against DNS rebinding). Web access on the LAN or the tailnet can each be
turned off (not both). On the LAN the device answers mDNS for `<hostname>.local` and announces the
web page (`_http._tcp`) while LAN access is on.

## Recovery

The device looks after itself when left alone:
- If Tailscale stays disconnected it restarts Tailscale (after 5 min), then itself (after 15 min,
  waiting longer after each failed start, up to an hour).
- After 3 failed starts in a row it goes back to the last settings that worked (*last-known-good*:
  settings become that after 10 min connected), and after 4 it also opens the rescue WiFi. If even
  that keeps failing it starts in *safe mode* on defaults, with your settings kept for restoring.
- A change to WiFi, Tailscale or web access made over the web is **on trial** for 3 minutes: if
  Tailscale doesn't reconnect (or, for web access, the page can't reach the device any more), it
  is undone and the device restarts. The undone settings can be restored from *Recovery*.
- A watchdog restarts the device if one of its tasks or its web server stops responding.

All the timings are under *Settings › Recovery*. Restarts you ask for, firmware rollbacks and
resets from the USB port don't count as failed starts.

**Rescue WiFi.** `PilotLight-XXXX`, with a password shown on the *Recovery* page and printed on
the serial console at every start. It comes on when the device has no WiFi settings, after
repeated failed starts, or when you hold **BOOT for 5 seconds** (the LED switches to a fast blink:
let go). Join it and open `http://192.168.4.1/`. Holding BOOT for **15 seconds** (the LED
flickers) is a factory reset.

**LED:** heartbeat = connected; 1 Hz blink = connecting; double blink = no WiFi settings; triple
blink = Tailscale needs a login; fast blink = rescue WiFi on; flicker = firmware update. The
heartbeat and connecting blink can be turned off (*Settings › Device*).

**Serial console** (USB, 115200 baud, `help` lists the commands): `status`, `settings`,
`set <json>`, `password reset`, `rescue-ap on|off`, `reboot`, `factory-reset yes`.

## Firmware updates

Download `pilotlight-<version>.bin` from the
[releases](https://github.com/spectrumjade/pilotlight/releases) (or build `build/pilotlight.bin`) and
install it from the *Firmware* page, or from a terminal:

```sh
read -rs PL_PW; export PL_PW        # the admin password, typed silently
tools/pl_ota_push.py --image pilotlight-1.2.0.bin pilotlight-a03ba8 100.101.102.103
```

The device writes the image to its other slot and restarts into it. The new firmware is on
probation until it has been connected to Tailscale for 10 s and its web server answers (5 min by
default, `ota.confirm_timeout_s`). If that doesn't happen, or it crashes or loses power first, the
device goes back to the previous firmware by itself and says so on the Status and Firmware pages.
The push script reports each device as OK, ROLLED-BACK or FAILED (`--parallel N`, `--keep-going`
for fleets).

## Development

The pure-logic modules (`components/pl_core`) are unit-tested on the host with ASan/UBSan:

```sh
cmake -S test/host -B build-host
cmake --build build-host && ctest --test-dir build-host --output-on-failure
```

CI runs these tests and the firmware build on every push.

- [docs/DESIGN.md](docs/DESIGN.md): architecture, settings, API, recovery
- [docs/RELEASING.md](docs/RELEASING.md): versions, releases and the install page
- [docs/MICROLINK.md](docs/MICROLINK.md): the MicroLink fork and how to update it
- [docs/HARDWARE_TEST_CHECKLIST.md](docs/HARDWARE_TEST_CHECKLIST.md): what needs a real board
- [docs/BACKLOG.md](docs/BACKLOG.md): enhancements not built yet

## License

[MIT](LICENSE). The firmware contains third-party software under its own licenses; each release
includes their texts (`THIRD_PARTY_LICENSES.txt`). Not affiliated with Tailscale Inc.
