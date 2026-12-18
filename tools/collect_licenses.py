#!/usr/bin/env python3
"""Write the license texts of the third-party code in the firmware to one file,
which has to accompany the published binaries. Needs IDF_PATH and a finished
build (managed_components/). Fails if a text is missing."""
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
ML = "third_party/microlink/"
WG = ML + "components/microlink/components/wireguard_lwip/"
IDF = [
    ("ESP-IDF (Apache-2.0)", "LICENSE"),
    ("FreeRTOS (MIT)", "components/freertos/FreeRTOS-Kernel/LICENSE.md"),
    ("lwIP (BSD-3-Clause)", "components/lwip/lwip/COPYING"),
    ("Mbed TLS (Apache-2.0 or GPL-2.0-or-later; used under Apache-2.0)", "components/mbedtls/mbedtls/LICENSE"),
    ("wpa_supplicant (BSD-3-Clause)", "components/wpa_supplicant/COPYING"),
    ("http_parser (MIT)", "components/http_parser/LICENSE.txt"),
    ("Picolibc", "components/esp_libc/COPYING.picolibc"),
    ("Newlib", "components/esp_libc/COPYING.NEWLIB"),
    ("ESP WiFi libraries", "components/esp_wifi/lib/LICENSE"),
    ("ESP PHY libraries", "components/esp_phy/lib/LICENSE"),
    ("ESP coexistence libraries", "components/esp_coex/lib/LICENSE"),
]
REPO = [
    ("MicroLink (MIT)", ML + "LICENSE"),
    ("wireguard-lwip (BSD-3-Clause)", WG + "LICENSE"),
    ("X25519", WG + "src/crypto/refc/x25519-license.txt"),
    ("cJSON (MIT)", "managed_components/espressif__cjson/cJSON/LICENSE"),
    ("mDNS component (Apache-2.0)", "managed_components/espressif__mdns/LICENSE"),
    ("Web UI libraries", "ui/vendor/LICENSES.txt"),
]


def main():
    out = sys.argv[1]
    files = [(t, os.path.join(os.environ["IDF_PATH"], p)) for t, p in IDF]
    files += [(t, os.path.join(ROOT, p)) for t, p in REPO]
    with open(out, "w", encoding="utf-8") as f:
        f.write("Third-party software in the Pilot Light firmware\n")
        for title, path in files:
            with open(path, encoding="utf-8", errors="replace") as src:
                f.write(f"\n{'=' * 78}\n{title}\n{'=' * 78}\n\n{src.read().strip()}\n")


if __name__ == "__main__":
    try:
        main()
    except (IndexError, KeyError, OSError) as e:
        sys.exit(f"collect_licenses.py: {e!r}")
