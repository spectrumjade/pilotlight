#!/usr/bin/env python3
"""Fail if the app image uses more than a given share of its OTA slot.

Used by the firmware build (CMake target pl_size_check) and CI, so there is
always room to ship a fix over the air.

  check_app_size.py --bin build/pilotlight.bin --partitions partitions.csv \
                    --slot ota_0 --limit-percent 85
"""
import argparse
import csv
import os
import sys


def parse_size(text):
    t = text.strip().upper()
    mult = 1
    if t.endswith("K"):
        mult, t = 1024, t[:-1]
    elif t.endswith("M"):
        mult, t = 1024 * 1024, t[:-1]
    return int(t, 0) * mult


def slot_size(csv_path, slot):
    with open(csv_path, newline="") as f:
        for row in csv.reader(f):
            if not row or row[0].strip().startswith("#"):
                continue
            fields = [c.strip() for c in row]
            if fields[0] == slot:
                if len(fields) < 5 or not fields[4]:
                    sys.exit(f"check_app_size: partition {slot} has no explicit size")
                return parse_size(fields[4])
    sys.exit(f"check_app_size: partition {slot} not found in {csv_path}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--bin", required=True)
    ap.add_argument("--partitions", required=True)
    ap.add_argument("--slot", default="ota_0")
    ap.add_argument("--limit-percent", type=float, default=85.0)
    args = ap.parse_args()

    if not os.path.exists(args.bin):
        sys.exit(f"check_app_size: {args.bin} not found (build the app first)")
    size = os.path.getsize(args.bin)
    slot = slot_size(args.partitions, args.slot)
    pct = 100.0 * size / slot
    limit = int(slot * args.limit_percent / 100.0)
    print(f"App image {size} bytes = {pct:.1f}% of {args.slot} ({slot} bytes); "
          f"limit {args.limit_percent:g}% = {limit} bytes, headroom {limit - size} bytes")
    if size > limit:
        print(f"ERROR: app image exceeds {args.limit_percent:g}% of the OTA slot", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
