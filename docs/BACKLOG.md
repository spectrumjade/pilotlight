# Backlog

Enhancements that aren't built yet. Newest notes at the end of each item.

- **Update check / self-update** from GitHub releases: show that a newer version exists, later install
  it. Versions already sort correctly for this (docs/RELEASING.md). To settle first: signed images,
  and not updating every board at once.
- **Latency-based home DERP region** in MicroLink, as the full client does. Today the region
  setting is only a fallback for when the control server assigns none.
- **Zero-copy WireGuard receive.** Off for the reasons in docs/DESIGN.md §10; measure throughput
  through a subnet route first, and enable it only with a patch that binds its socket to the active
  uplink.
- **Reach the device at its LAN address through its own tunnel.** Replies currently leave over the uplink
  (docs/DESIGN.md §4.7). Needs a replacement for ESP-IDF's source-route hook that sends answers for
  tailnet addresses into the tunnel. The tailnet address works, so this is a convenience.
- **Exit-node DNS over TCP** to the upstream server when an answer comes back truncated.
- **Port mapping on UPnP routers that only take permanent mappings** (error 725). They are refused now,
  because nothing would remove the mapping if the device goes away.
- **Make tunnel traffic faster still.** Through the exit node, a client on the same WiFi gets about
  6 Mbit/s (docs/DESIGN.md §10). Core 0 is then about 85% busy, and every packet crosses the radio
  twice. Tried without a gain: normal instead of high WiFi priority for tunnel packets, faster
  ChaCha20 and Poly1305 code. Left to try: zero-copy receive (above). On the Waveshare ESP32-S3-ETH,
  Ethernet removes the radio limit: measure the exit node there. Measure through the exit node: a client talking to the device itself crosses its radio
  once and doesn't show the gain from AMPDU.
- **Failover on reachability, not only link.** An uplink counts as up with link and a DHCP address
  (docs/DESIGN.md §3.2). A switch or router that stays up while its internet goes would keep the
  device on it; checking that Tailscale's control server or a relay answers over each uplink would
  catch that.
- **Static IPv4 address on Ethernet** (and on WiFi), for networks without DHCP.
- **More Ethernet boards.** Another W5500 board is a row in `pl_board` (its pins, probed at start; each
  pin set probed adds a little risk on boards that use those pins for something else). The S3 has no
  internal Ethernet MAC, so other chips (DM9051, KSZ8851SNL) would need their drivers.
- **Faster forwarding over the W5500.** Forwarded TCP loses packets when bursts overflow the chip's
  16 KB receive buffer (docs/DESIGN.md §3.2). Considered and set aside: pause frames sent by the
  board (works only with switches that honour unnegotiated flow control) and clamping the TCP window
  of forwarded connections (packet rewriting in the forwarding path, caps each connection at
  window ÷ round-trip time). Smaller gains: register accesses without ESP-IDF's ~20 µs per-transfer
  overhead (driving the SPI peripheral directly while holding the bus), SPI at 40 MHz if a board's
  wiring allows.
