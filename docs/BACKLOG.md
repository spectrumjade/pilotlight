# Backlog

Enhancements to make after the initial plan (phases 1–8 in docs/DESIGN.md) is done. Newest
notes at the end of each item.

## Done

From the first list (December 2026), after phase 7: MagicDNS name allowed by default, mDNS
(`<hostname>.local`, measured: +36 KB flash, +2.4 KB static and a 4 KB task stack in internal RAM,
buffers in PSRAM), favicon, a prominent Tailscale login link, "Maximum peers" with a default of
64, DERP region by name, blocked-packet count moved to the Routing page, mobile layout, watchdog
coverage for deadlocks. Details in docs/DESIGN.md and docs/HARDWARE_TEST_CHECKLIST.md.

Still open from that list:
- **Latency-based home DERP region** in MicroLink, as the full client does (the region setting is
  only a fallback for when the control server assigns none).
- **Login link end to end on a fresh node:** the UI part is done; a run with no auth key and no
  stored node key (the device removed from the tailnet first) is still to do on hardware.
