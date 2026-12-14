# Backlog

Enhancements to make after the initial plan (phases 1–8 in docs/DESIGN.md) is done. Newest
notes at the end of each item.

## Web UI and access

- **MagicDNS name allowed by default.** Accept the device's own MagicDNS FQDN (e.g.
  `pilotlight-a03ba8.tail1234.ts.net`) in the Host check without listing it under *Web access*.
  Needs the tailnet domain: the netmap has it (self node name); expose it from MicroLink (a getter
  like P3) and add it to the Host-check names next to the hostname.
- **mDNS** (`<hostname>.local` on the LAN), unless the cost is too high. The Host check already
  accepts `<hostname>.local`. Measure the IDF `mdns` component's RAM (a task and some buffers),
  flash and its multicast traffic before deciding.
- **Favicon:** the flame logo (an SVG favicon, served gzipped like the rest).
- **Tailscale login link in the UI when needed.** The Status page shows `login_url` in
  NEEDS_LOGIN, but the flow should be checked end to end with no auth key and no stored node key
  (fresh device): link shown prominently, page updates when the login completes. The web UI is
  the main admin interface; the console is for debugging and recovery.
- **"Most peers" wording** → "Maximum peers". Also raise the default `max_peers` from 32 to 64:
  MicroLink's peer arrays are compiled for 64 (`CONFIG_ML_MAX_PEERS`, the Kconfig maximum) and
  already live in PSRAM, so the memory is spent either way. Above 64 needs a MicroLink patch to
  widen the Kconfig range (and check per-peer CPU/traffic: handshakes, DISCO).
- **DERP region as a dropdown by name**, filled from the DERP map the control plane sends (region
  ID, code, name), with "Automatic (default)" first. Needs a MicroLink getter for the regions it
  parsed. Later, maybe: latency-based home region selection in MicroLink, as the full client does.
- **Status page: drop "Blocked LAN packets".** Keep counting and keep it in `/api/status`
  (`device.forwarding_guard_drops`); it doesn't deserve a place on the page. Perhaps under
  Diagnostics.
- **Mobile layout.** On a phone in portrait the UI overflows and scrolls sideways (tables, long
  IPv6 addresses, the fact lists, the section bar). Rework the narrow layout.

## Robustness

- **Watchdog coverage for deadlocks.** The task watchdog (30 s, panic) and interrupt watchdog are
  on, but the task watchdog only watches the idle tasks, so a deadlock between our tasks with
  the CPU otherwise idle never trips it. Phase 7's ladder (not connected for N s → restart
  MicroLink → reboot) covers deadlocks that break connectivity. Add a backstop: subscribe our own
  loops (pl_ts, pl_wifi, the status loop, perhaps httpd via a periodic self-check) to the task
  watchdog, or one supervisor that checks heartbeats from each and stops feeding the watchdog
  when one goes quiet.
