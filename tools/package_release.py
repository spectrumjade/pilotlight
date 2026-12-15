#!/usr/bin/env python3
"""Turn a finished build/ into the files of a release (docs/RELEASING.md).

  pilotlight-<version>.bin       the app image: web UI > Firmware, tools/pl_ota_push.py
  pilotlight-<version>-usb.zip   the images for a USB flash, each with its own offset, and the
                                 ESP Web Tools manifest.json the install page uses
  pilotlight-<version>.elf       symbols, to decode crash reports
  LICENSE, THIRD_PARTY_LICENSES.txt, SHA256SUMS

There is deliberately no single merged image: its filler would overwrite the
settings between the partitions. Packaging fails if a part touches a partition
that holds data to keep.
"""
import argparse
import csv
import hashlib
import json
import os
import shutil
import struct
import sys
import zipfile

SECTOR = 0x1000                     # flash is erased in these
PARTITION_TABLE = 0x8000
MAY_OVERWRITE = {"otadata"}         # data partitions an install writes: "boot the first slot"
FLASH_SIZE = 8 * 1024 * 1024


def read_partitions(path):
    """[(name, type, offset, size)]"""
    with open(path, newline="") as f:
        rows = [[c.strip() for c in r] for r in csv.reader(f) if r and not r[0].strip().startswith("#")]
    return [(r[0], r[1], int(r[3], 0), int(r[4], 0)) for r in rows]


def check_layout(parts, partitions):
    """parts: [(name, offset, size)]. Raises ValueError unless every sector that
    flashing them erases is free to be overwritten."""
    if not parts:
        raise ValueError("nothing to flash")
    first_app = min(off for _, typ, off, _ in partitions if typ == "app")
    spans = []
    for name, off, size in parts:
        if size <= 0 or off % SECTOR:
            raise ValueError(f"{name}: empty, or not at a sector boundary")
        end = (off + size + SECTOR - 1) // SECTOR * SECTOR
        if end > FLASH_SIZE:
            raise ValueError(f"{name}: past the end of flash")
        if off < PARTITION_TABLE < end:
            raise ValueError(f"{name}: overlaps the partition table")
        for pname, ptype, poff, psize in partitions:
            if off < poff + psize and poff < end:
                if ptype != "app" and pname not in MAY_OVERWRITE:
                    raise ValueError(f"{name} (0x{off:x}-0x{end:x}) would overwrite the {pname} partition")
                if off < poff or end > poff + psize:
                    raise ValueError(f"{name} (0x{off:x}-0x{end:x}) doesn't fit in {pname}")
        for oname, ooff, oend in spans:
            if off < oend and ooff < end:
                raise ValueError(f"{name} overlaps {oname}")
        spans.append((name, off, end))
    if first_app not in [off for _, off, _ in spans]:
        raise ValueError("no app image in the first slot")
    if not any(off == poff for _, off, _ in spans for p, _, poff, _ in partitions if p == "otadata"):
        raise ValueError("otadata isn't reset: the board could go on running its old firmware")


def app_description(image):
    """(project, version) from an app image's esp_app_desc_t"""
    if len(image) < 288 or image[0] != 0xE9 or struct.unpack_from("<I", image, 32)[0] != 0xABCD5432:
        raise ValueError("not an ESP-IDF app image")
    text = lambda off: image[off:off + 32].split(b"\0")[0].decode()
    return text(32 + 48), text(32 + 16)


def manifest(version, parts):
    """ESP Web Tools manifest. `name` is what the firmware reports over Improv:
    a board that answers with it is updated without erasing. For any other
    board new_install_prompt_erase asks (the box starts unticked); without it
    ESP Web Tools erases everything without asking."""
    return {
        "name": "Pilot Light",
        "version": version,
        "new_install_prompt_erase": True,
        "builds": [{"chipFamily": "ESP32-S3",
                    "parts": [{"path": name, "offset": off} for name, off, _ in parts]}],
    }


def main():
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default=os.path.join(here, "build"))
    ap.add_argument("--partitions", default=os.path.join(here, "partitions.csv"))
    ap.add_argument("--out", default=os.path.join(here, "dist"))
    ap.add_argument("--expect-version", help="fail unless the image has this version")
    a = ap.parse_args()
    try:
        with open(os.path.join(a.build, "pilotlight.bin"), "rb") as f:
            project, version = app_description(f.read())
        if project != "pilotlight":
            raise ValueError(f"the image is of project {project}")
        if a.expect_version and version != a.expect_version:
            raise ValueError(f"the image says version {version}, expected {a.expect_version}")
        with open(os.path.join(a.build, "flasher_args.json")) as f:
            flash = json.load(f)
        files = sorted((int(off, 0), path) for off, path in flash["flash_files"].items())
        parts = [(os.path.basename(p), off, os.path.getsize(os.path.join(a.build, p))) for off, p in files]
        check_layout(parts, read_partitions(a.partitions))
    except (OSError, KeyError, ValueError) as e:
        sys.exit(f"package_release.py: {e}")

    shutil.rmtree(a.out, ignore_errors=True)
    os.makedirs(a.out)
    base = os.path.join(a.out, f"pilotlight-{version}")
    shutil.copy(os.path.join(a.build, "pilotlight.bin"), base + ".bin")
    shutil.copy(os.path.join(a.build, "pilotlight.elf"), base + ".elf")
    licenses = os.path.join(a.build, "THIRD_PARTY_LICENSES.txt")
    shutil.copy(licenses, a.out)
    own_license = os.path.join(here, "LICENSE")
    shutil.copy(own_license, a.out)
    with zipfile.ZipFile(base + "-usb.zip", "w", zipfile.ZIP_DEFLATED) as z:
        for off, p in files:
            z.write(os.path.join(a.build, p), os.path.basename(p))
        z.writestr("manifest.json", json.dumps(manifest(version, parts), indent=2) + "\n")
        z.writestr("flash_args", " ".join(flash["write_flash_args"]) + "\n" +
                   "".join(f"0x{off:x} {name}\n" for name, off, _ in parts))
        z.write(licenses, "THIRD_PARTY_LICENSES.txt")
        z.write(own_license, "LICENSE")
    names = sorted(os.listdir(a.out))
    with open(os.path.join(a.out, "SHA256SUMS"), "w") as out:
        for n in names:
            with open(os.path.join(a.out, n), "rb") as f:
                out.write(f"{hashlib.sha256(f.read()).hexdigest()}  {n}\n")
    for name, off, size in parts:
        print(f"  0x{off:06x}  {size:>8}  {name}")
    print(f"Pilot Light {version}: {', '.join(names)}, SHA256SUMS in {os.path.normpath(a.out)}")


if __name__ == "__main__":
    main()
