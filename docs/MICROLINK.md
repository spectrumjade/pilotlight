# MicroLink in Pilot Light

Pilot Light uses [MicroLink](https://github.com/CamM2325/microlink) as a git submodule at
`third_party/microlink`. The project's CMake adds `third_party/microlink/components` to
`EXTRA_COMPONENT_DIRS` (the component itself is `components/microlink` inside that repo).

The submodule points at the fork **https://github.com/spectrumjade/microlink**, branch
**`pilotlight`**: the pinned upstream commit plus our patches, one commit each, each written so it
can be sent upstream unchanged (docs/DESIGN.md section 9).

| | Commit |
|---|---|
| Upstream base | `ebfd26a` (2026-11-26, MicroLink 2.3.0) |
| Patches on `pilotlight` | none yet (P1–P3 arrive in phase 4) |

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
# edit, build Pilot Light, run MicroLink's own host tests:
#   cmake -S test/host -B build-host -DLWIP_INCLUDE_DIR=$IDF_PATH/components/lwip/lwip/src/include
#   cmake --build build-host && ctest --test-dir build-host --output-on-failure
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
