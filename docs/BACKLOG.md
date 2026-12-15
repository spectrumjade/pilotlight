# Backlog

Enhancements that aren't built yet. Newest notes at the end of each item.

- **Browser install page.** An ESP Web Tools manifest (`web/install/`) served from GitHub Pages,
  so a board can be flashed and given WiFi (Improv, already supported) from a browser without
  ESP-IDF. Needs a release workflow that publishes the binaries.
- **Latency-based home DERP region** in MicroLink, as the full client does. Today the region
  setting is only a fallback for when the control server assigns none.
- **Ethernet uplink** (`pl_uplink_eth.c`: internal EMAC or W5500 via `esp_eth`, ifkey `ETH_DEF`,
  registered ahead of WiFi). The uplink interface is ready for it (docs/DESIGN.md §3.2).
- **IPv6 DISCO socket on rebind.** `microlink_rebind()` doesn't recreate MicroLink's IPv6 DISCO
  socket. A small upstream patch, worth doing only if that socket proves to go stale after a
  network change.
- **Zero-copy WireGuard receive.** Off for the reasons in docs/DESIGN.md §10; measure throughput
  through a subnet route first, and enable it only with a patch that binds its socket to the active
  uplink.
- **Reach the device at its LAN address through its own tunnel.** Replies currently leave over WiFi
  (docs/DESIGN.md §4.7). Needs a replacement for ESP-IDF's source-route hook that sends answers for
  tailnet addresses into the tunnel. The tailnet address works, so this is a convenience.
- **Exit-node DNS over TCP** to the upstream server when an answer comes back truncated.
- **Find out why tailnet traffic is relayed (DERP) instead of direct.** Seen with a phone on cellular
  using the exit node. The device logs `Symmetric NAT detected: port 9415 vs 11152`: the router
  (OPNsense) gives each destination a different source port. Check its outbound NAT (static port) and
  NAT-PMP/UPnP first, then MicroLink's NAT detection and endpoint reporting.
- **Make tunnel traffic faster, if possible.** A speed test from a phone on the same WiFi, using the
  exit node over a direct connection, gives 2-3 Mbit/s. Measure where the time goes first (decryption,
  queue hops, WiFi), then try: WiFi AMPDU (off), `-O2` instead of `-Os` for the packet path, queue
  depths and task priorities, zero-copy receive (above). Traffic crosses the same radio twice, so part
  of the limit is airtime. Re-check the internal memory low point after each change.
- **Keep internal memory free under heavy traffic.** During that test the low point fell from 40 KB to
  3.5 KB, with no restart or dropped connection. Likely cause: MicroLink queues up to 64 received
  packets (`ML_WG_RX_QUEUE_DEPTH`), each in a buffer of about 1.4 KB that `malloc` places in internal
  memory, because `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` is 4096. Try 1024, which sends these buffers to
  PSRAM, and repeat the test.
