#!/usr/bin/env python3
"""Build the install page (GitHub Pages) from site/ and one release's files.

  tools/build_site.py --usb-zip dist/pilotlight-1.2.0-usb.zip --out _site
  python3 -m http.server -d _site        # http://localhost:8000 can use Web Serial too

The images are served from the page itself: browsers can't fetch them from
GitHub releases (no CORS). ESP Web Tools is downloaded at a pinned version and
hash and served from the page too, so nothing on it comes from a third party.
"""
import argparse
import base64
import hashlib
import html
import io
import json
import os
import shutil
import sys
import tarfile
import urllib.request
import zipfile

from package_release import check_layout, read_partitions

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
EWT_VERSION = "10.5.2"
EWT_URL = f"https://registry.npmjs.org/esp-web-tools/-/esp-web-tools-{EWT_VERSION}.tgz"
EWT_SHA512 = "i5qsHv1bnrb/9gmKEN7qIaDTMOMy6OctrgFVXStrU2s79erY2Z7IKydveNk0eDhQTarfwyR4eXspOUIF6kYawg=="


def add_esp_web_tools(out):
    with urllib.request.urlopen(EWT_URL, timeout=60) as r:
        data = r.read()
    if base64.b64encode(hashlib.sha512(data).digest()).decode() != EWT_SHA512:
        raise ValueError("esp-web-tools: wrong hash")
    os.makedirs(out)
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        for m in t.getmembers():
            if m.isfile() and (m.name.startswith("package/dist/web/") or m.name == "package/LICENSE"):
                with open(os.path.join(out, os.path.basename(m.name)), "wb") as f:
                    f.write(t.extractfile(m).read())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--usb-zip", required=True)
    ap.add_argument("--out", default=os.path.join(ROOT, "_site"))
    ap.add_argument("--repo-url", default="https://github.com/spectrumjade/pilotlight")
    a = ap.parse_args()

    shutil.rmtree(a.out, ignore_errors=True)
    shutil.copytree(os.path.join(ROOT, "site"), a.out)
    shutil.copy(os.path.join(ROOT, "ui", "favicon.svg"), a.out)
    with zipfile.ZipFile(a.usb_zip) as z:
        m = json.loads(z.read("manifest.json"))
        parts = [(p["path"], p["offset"], z.getinfo(p["path"]).file_size) for p in m["builds"][0]["parts"]]
        # Checked again here: this is what a visitor's browser will write
        check_layout(parts, read_partitions(os.path.join(ROOT, "partitions.csv")))
        if m.get("new_install_prompt_erase") is not True:
            raise ValueError("the manifest would erase boards without asking")
        fw = os.path.join(a.out, "firmware", m["version"])
        os.makedirs(fw)
        for name in [p[0] for p in parts] + ["manifest.json", "THIRD_PARTY_LICENSES.txt"]:
            with open(os.path.join(fw, os.path.basename(name)), "wb") as f:
                f.write(z.read(name))
    add_esp_web_tools(os.path.join(a.out, "esp-web-tools"))

    index = os.path.join(a.out, "index.html")
    with open(index, encoding="utf-8") as f:
        page = f.read()
    page = page.replace("{{version}}", html.escape(m["version"])).replace("{{repo}}", html.escape(a.repo_url))
    if "{{" in page:
        raise ValueError("unknown placeholder in index.html")
    with open(index, "w", encoding="utf-8") as f:
        f.write(page)
    print(f"Install page for Pilot Light {m['version']} in {os.path.normpath(a.out)}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, KeyError, ValueError) as e:
        sys.exit(f"build_site.py: {e}")
