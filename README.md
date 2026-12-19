# Pilot Light

Pilot Light turns a small ESP32-S3 board into an always-on **Tailscale subnet router and exit node**.
Leave it plugged in at a relative's home or a small office, and reach that network from anywhere on
your tailnet. You set it up and manage it from a web page.

It is built to run without anyone on site: if a settings change or an update cuts it off, it undoes
the change by itself.

## Hardware

Any ESP32-S3 board with at least 8 MB of flash and 8 MB of PSRAM is supported. Recommended:

- **Seeed Studio XIAO ESP32-S3**
- **ESP32-S3 development board** (DevKitC-1 or compatible), in a version with 8 MB of PSRAM, such as
  N8R8 or N16R8
- **Waveshare ESP32-S3-ETH**, for a wired connection

**With Ethernet,** plug in a cable and the device uses it, with WiFi as a backup if you set it up too: if
the cable or its network goes, it carries on over WiFi, and moves back to the cable 10 seconds after it
returns. You can turn Ethernet off on the *Ethernet* page. One trade-off: through the exit node or a
shared network, the Waveshare passes on traffic more slowly over Ethernet (about 2 Mbit/s) than over
WiFi (about 6). The device's own connection, its web page and light use don't notice.

## Installing

1. Open the [install page](https://pilotlight.gerace.dev/) in Chrome or Edge on a computer, plug in the
   board and follow the steps.
2. When asked, connect the board to your WiFi, then choose *Visit Device*.
3. Choose an admin password.
4. Press *Log in to Tailscale* on the Status page.

If the board already runs Pilot Light, updating keeps its settings.

**With an Ethernet cable plugged in,** you can skip the WiFi step: *Visit Device* opens the page over the
cable. WiFi can be added later on the *WiFi* page.

**If you weren't asked for WiFi,** connect a phone or computer to the board's own WiFi, `PilotLight-XXXX`,
and open `http://192.168.4.1/`. The password for that WiFi is printed on the [serial
console](#serial-console) when the board starts. A board with Ethernet only opens that WiFi when it
has neither WiFi settings nor a working cable.

## Sharing a network

On the *Routing* page, enter the networks to share (such as `192.168.1.0/24`), or turn on the exit node.
Then approve them in the Tailscale admin console: *Machines*, the device, *Edit route settings*.

Good to know:
- **Turn off key expiry** for the device in the Tailscale admin console. Otherwise it drops off your
  tailnet when its key expires, until you log in again.
- **If a shared network isn't reachable,** check that the device you're connecting from accepts subnet
  routes. It's an option in some Tailscale apps.
- **If you use your own access rules,** allow yourself port 80 on the device, or you can't open its web
  page over the tailnet. See the [example](#example-access-rules).
- **Headscale** works too: enter your server and its key on the *Tailscale* page. The key is at
  `https://<server>/key?v=131`.

## Managing it

Open the device's name or address in a browser, from the same network (`http://<name>.local/`) or over
your tailnet (`http://<name>/`). The Status page shows both. From there you can change every setting,
install updates, back up the settings and look at the logs.

**What else is on the network:** the *Network* page under Diagnostics lists devices that announce
themselves, such as printers, speakers and file servers, with their addresses. Many devices don't, so it
isn't a full list.

**Time:** the device gets the time from the internet, for its logs and for checking certificates. If your
network blocks public time servers, enter your own on the *Device* page.

**Updates:** download the `.bin` file of the latest
[release](https://github.com/spectrumjade/pilotlight/releases) and install it on the *Firmware* page. If
the new version can't connect, the device goes back to the old one.

**Forgot the password?** Type `password reset` on the [serial console](#serial-console).

## Status light

| Color | Meaning |
|---|---|
| green | connected (a short flash every 5 s) |
| amber | connecting, give it a moment |
| blue | waits for you: fast = join its setup WiFi, 3 blinks = log in to Tailscale |
| red | problem: 1 blink = no network (no WiFi, no cable), 2 = Tailscale can't be reached, 3 = login rejected, 4 = safe mode |
| white | BOOT is held, or an update is running |

On boards with a single-color light, the blinking is the same.

## If something goes wrong

Left alone, the device keeps trying: it restarts its Tailscale connection, then itself. If it keeps
failing to start, it goes back to the last settings that worked, then opens its rescue WiFi. As a last resort it starts in safe
mode, on default settings, and keeps yours so that you can restore them.

**A settings change that cuts the device off** is undone after 3 minutes.

**Rescue WiFi:** hold the BOOT button for 5 seconds, until the light blinks fast, and let go. Join
`PilotLight-XXXX` and open `http://192.168.4.1/`. Its password is on the *Recovery* page, so note it down
before you leave the device somewhere.

**Factory reset:** hold BOOT for 15 seconds, until the light flickers, and let go. This erases
everything.

### Serial console

Connect the board to a computer over USB and open *Logs & Console* on the install page, or any serial
terminal at 115200 baud. Type `help` for the commands.

### Example access rules

These let admins open the device's web page, and members use the network behind it and the exit node.
They assume that the device has the tag `tag:pilotlight`.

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

## Development

[docs/BUILDING.md](docs/BUILDING.md) explains how to build, flash and test the firmware, and how to update
several devices from a terminal. [docs/DESIGN.md](docs/DESIGN.md) describes how it works.

The Tailscale part is [MicroLink](https://github.com/CamM2325/microlink).

## License

[MIT](LICENSE). The firmware contains third-party software under its own licenses; each release
includes their texts (`THIRD_PARTY_LICENSES.txt`). Not affiliated with Tailscale Inc.
