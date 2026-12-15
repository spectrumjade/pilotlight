# Versions and releases

## Versions

[Semantic Versioning](https://semver.org), from git tags only: there is no version number in the
source to keep in step. `tools/version.py` works it out when CMake configures and it goes into the
image, so the web UI, the console, Improv and the update checks all show the same one.

| Build of | Version |
|---|---|
| tag `v1.2.0` | `1.2.0` |
| 5 commits later | `1.2.1-dev.5+a1b2c3d` |
| tag `v1.3.0-rc.1` | `1.3.0-rc.1` |
| with uncommitted changes | `...dirty` at the end |

For Pilot Light the numbers mean:
- **major:** someone has to do something when updating (settings that can't be migrated, a USB flash).
- **minor:** new features; settings are migrated. Going back to an older minor version may not read
  settings saved by the newer one (docs/DESIGN.md §5.1).
- **patch:** fixes only.

While the major version is 0, a minor version may do either.

## Making a release

1. Check that CI passed for the commit on `main`, and that a board runs it.
2. Tag it and push the tag:

   ```sh
   git tag -a v1.2.0 -m "Pilot Light 1.2.0"
   git push origin v1.2.0
   ```

`release.yml` then checks the tag (valid version, on `main`), runs the same tests and build as CI,
checks that the image carries the tag's version, and creates the GitHub release. Its notes list the
commits since the last release; edit them on GitHub if they need more. `v1.2.0-rc.1` makes a
pre-release, which the install page doesn't offer.

A release that has been published is not replaced: fix it with a new patch version.

| File | For |
|---|---|
| `pilotlight-<version>.bin` | updating a running board (web UI, `tools/pl_ota_push.py`) |
| `pilotlight-<version>-usb.zip` | flashing over USB: the images, `flash_args`, the install page's manifest |
| `pilotlight-<version>.elf` | decoding crash reports |
| `LICENSE`, `THIRD_PARTY_LICENSES.txt`, `SHA256SUMS` | |

## Install page

`pages.yml` publishes `site/` with the latest release's images to GitHub Pages, after each release
and when the page changes. Its address is <https://pilotlight.gerace.dev/>, the custom domain set in
*Settings › Pages* (a CNAME to `spectrumjade.github.io`; no `CNAME` file is needed). The images and
ESP Web Tools (pinned in `tools/build_site.py`) are served from the page itself.

**Flashing without erasing keeps the settings.** Three things together make sure of that:
- The images are separate parts. A single merged image would fill the space between them and wipe
  NVS (settings, WiFi, Tailscale keys), so none is published.
- `tools/package_release.py` fails if the flash sectors of a part touch any data partition except
  `otadata`, which is reset so that the board starts the new image. The page build checks again.
- The manifest sets `new_install_prompt_erase`. Without it ESP Web Tools erases the whole flash,
  without asking, on any board it doesn't recognize.

Moving or shrinking `nvs` in `partitions.csv` would lose settings on an update: don't.

To try the page: `tools/ci_build.sh && tools/package_release.py && tools/build_site.py --usb-zip
dist/*-usb.zip`, then `python3 -m http.server -d _site` and open `http://localhost:8000`.
