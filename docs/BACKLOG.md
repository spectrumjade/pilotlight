# Backlog

Enhancements that aren't built yet. Newest notes at the end of each item.

- **Browser install page.** An ESP Web Tools manifest (`web/install/`) served from GitHub Pages,
  so a board can be flashed and given WiFi (Improv, already supported) from a browser without
  ESP-IDF. Needs a release workflow that publishes the binaries.
- **Latency-based home DERP region** in MicroLink, as the full client does. Today the region
  setting is only a fallback for when the control server assigns none.
- **Ethernet uplink** (`pl_uplink_eth.c`: internal EMAC or W5500 via `esp_eth`, ifkey `ETH_DEF`,
  registered ahead of WiFi). The uplink interface is ready for it (docs/DESIGN.md §3.2).
- **Zero-copy WireGuard receive.** Off for the reasons in docs/DESIGN.md §10; measure throughput
  through a subnet route first, and enable it only with a patch that binds its socket to the active
  uplink.
- **Reach the device at its LAN address through its own tunnel.** Replies currently leave over WiFi
  (docs/DESIGN.md §4.7). Needs a replacement for ESP-IDF's source-route hook that sends answers for
  tailnet addresses into the tunnel. The tailnet address works, so this is a convenience.
- **Exit-node DNS over TCP** to the upstream server when an answer comes back truncated.
- **Setting to turn port mapping off** (docs/DESIGN.md §4.8), for networks where devices shouldn't open
  ports on the router.
- **Port mapping on UPnP routers that only take permanent mappings** (error 725). They are refused now,
  because nothing would remove the mapping if the device goes away.
- **Make tunnel traffic faster, if possible.** A speed test from a phone on the same WiFi, using the
  exit node over a direct connection, gives 2-3 Mbit/s. Measure where the time goes first (decryption,
  queue hops, WiFi), then try: WiFi AMPDU (off), `-O2` instead of `-Os` for the packet path, queue
  depths and task priorities, zero-copy receive (above). Traffic crosses the same radio twice, so part
  of the limit is airtime. Re-check the internal memory low point after each change.
