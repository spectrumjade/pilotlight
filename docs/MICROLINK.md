# MicroLink in Pilot Light

Pilot Light uses [MicroLink](https://github.com/CamM2325/microlink) as a git submodule at
`third_party/microlink`. The project's CMake adds `third_party/microlink/components` to
`EXTRA_COMPONENT_DIRS` (the component itself is `components/microlink` inside that repo).

The submodule points at the fork **https://github.com/spectrumjade/microlink**, branch
**`pilotlight`**: the pinned upstream commit plus our patches, one commit each, each written so it
can be sent upstream unchanged.

| | Commit |
|---|---|
| Upstream base | `ebfd26a` (2026-11-26, MicroLink 2.3.0) |
| Patches on `pilotlight` | `a5bf1b3` P1, `c5888d3` P2, `b655bb8` P3, `676af9c` P5, `dc4ab0a` P6, `ad6558a` P7, `d79d020` P8, `b6b33af` P9, `e47f466` P10, `dde9294` P11 (below) |

| Patch | What it adds | Used by |
|---|---|---|
| **P1** `a5bf1b3` | `microlink_config_t.derp_region` (0 = `CONFIG_ML_DERP_REGION`) | `tailscale.derp_region` |
| **P2** `c5888d3` | `CONFIG_ML_CTRL_TLS_SUPPORT` (TLS compiled in, not the default) and `microlink_config_t.ctrl_transport` (default / TLS / plain) | `tailscale.ctrl_transport` |
| **P3** `b655bb8` | `microlink_get_vpn_ip6()`, `microlink_get_derp_status()` | status (console and web), the web server's tailnet IPv6 check |
| **P5** `676af9c` | the node's own MagicDNS name and the DERP region names, kept from the netmap: `microlink_get_self_dns_name()`, `microlink_get_derp_regions()` | Host check, Status, relay region by name |
| **P6** `dc4ab0a` | `microlink_config_t.exit_dns_port`: advertises a DNS service for exit-node clients (`Hostinfo.Services`) and opens its port in the packet filter; `microlink_exit_dns_allowed()` checks a client against the policy | `pl_exitdns` |
| **P7** `ad6558a` | direct paths over IPv6: an IPv6 DISCO/WireGuard socket, peers' IPv6 endpoints, the public IPv6 address advertised | always on (DESIGN §4.8) |
| **P8** `d79d020` | NAT traversal: endpoints learned from pings, CallMeMaybe repeated while relayed, the port-forward guess | always on (DESIGN §4.8) |
| **P9** `b6b33af` | `microlink_config_t.port_mapping`: asks the router for a UDP port (PCP, NAT-PMP, UPnP) and advertises it; `microlink_get_port_mapping()` | `tailscale.port_mapping`, Status |
| **P10** `e47f466` | the router's port is given back when MicroLink stops | port mapping turned off (DESIGN §4.8) |
| **P11** `dde9294` | with `CONFIG_MBEDTLS_HAVE_TIME_DATE`, TLS certificate dates are checked, but only once the clock is set | relays and a TLS control server (DESIGN §3.4) |

(There is no P4.)

P1–P6 and P9–P11 are opt-in: with the new fields left at 0, the date check off and the getters unused, a build behaves exactly as
upstream. P7 and P8 change how every peer is reached. The commits keep MicroLink's CRLF line endings (its `.gitattributes`); edit with tools that preserve
them, or a patch rewrites every line of the file.

## Setup

```sh
git clone --recurse-submodules <pilotlight repo>
# or, in an existing clone:
git submodule update --init --recursive
```

## Working on a patch

```sh
cd third_party/microlink
git remote add upstream https://github.com/CamM2325/microlink.git   # once
git checkout pilotlight
# edit, build Pilot Light, run MicroLink's own host tests. They need Linux (on macOS the
# system headers and lwIP both define htons and -Werror stops the build), e.g. in the IDF image:
#   docker run --rm -v "$PWD":/ml:ro espressif/idf:v5.5.6 bash -c 'cmake -S /ml/test/host -B /tmp/b \
#     -DLWIP_INCLUDE_DIR=$IDF_PATH/components/lwip/lwip/src/include && cmake --build /tmp/b -j8 && ctest --test-dir /tmp/b'

git commit            # one patch = one commit, message in MicroLink's style
git push origin pilotlight
cd ../..
git add third_party/microlink && git commit -m "microlink: <what the patch does>"
```

## Rebasing onto a newer upstream

```sh
cd third_party/microlink
git fetch upstream
OLD=<upstream commit the branch is based on>      # see the table above
NEW=<new upstream commit, e.g. upstream/main>
git tag pilotlight-$(date +%Y%m%d) pilotlight      # keep the old pin reachable
git rebase --onto "$NEW" "$OLD" pilotlight
# resolve conflicts, then build Pilot Light + run both test suites
git push --force-with-lease origin pilotlight
git push origin --tags
cd ../..
git add third_party/microlink                       # bump the pointer
# update the table above, then commit both together
```

The tags matter: a force-pushed branch would otherwise orphan the commit that older Pilot
Light revisions pin, and `git submodule update` would fail for them.

## Sending a patch upstream

Each patch commit applies on upstream `main` by itself:
`git format-patch -1 <sha>`, or push it to its own branch off `upstream/main` on the fork and
open a PR against CamM2325/microlink. Once it is merged upstream, drop it from `pilotlight` in
the next rebase.
