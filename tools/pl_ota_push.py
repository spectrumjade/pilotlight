#!/usr/bin/env python3
"""Push a firmware image to one or more Pilot Light devices over HTTP.

    pl_ota_push.py --image build/pilotlight.bin --password-env PL_PW host1 [host2 ...]

For each host: log in, record the running firmware, upload the image, wait
for the device to restart and confirm the new firmware (it must reconnect
to Tailscale within ota.confirm_timeout_s or it rolls back), then report:

    OK           the new image is running and confirmed
    ROLLED-BACK  the device went back to its previous firmware
    FAILED       anything else (upload refused, device unreachable, ...)

Images are compared by their ELF SHA-256 (in the app description), not
just the version string: two builds of one commit share a version.

Hosts are the device's address or name as you'd type it in a browser (the
device refuses names it doesn't know: add a MagicDNS name under Web access
first). The admin password is read from the environment variable named by
--password-env, never from the command line. Standard library only.

Exit status: 0 if every host is OK, 1 otherwise.
"""
import argparse
import concurrent.futures
import http.client
import json
import os
import struct
import sys
import time

APP_DESC_OFF = 32           # image header (24) + first segment header (8)
APP_DESC_MAGIC = 0xABCD5432


def image_info(data):
    """version, project name and ELF SHA-256 (hex) from an app image."""
    if len(data) < APP_DESC_OFF + 256 or data[0] != 0xE9:
        raise ValueError("not an ESP-IDF app image (use the .bin from build/, not the .elf)")
    d = data[APP_DESC_OFF:APP_DESC_OFF + 256]
    if struct.unpack_from("<I", d, 0)[0] != APP_DESC_MAGIC:
        raise ValueError("no app description in the image")
    text = lambda off, n: d[off:off + n].split(b"\0", 1)[0].decode("ascii", "replace")
    return {"version": text(16, 32), "project": text(48, 32), "elf_sha": d[144:176].hex()}


def parse_host(host):
    """address and port from "a.b.c.d", "name:81", "fd7a::1" or "[fd7a::1]:81"."""
    if host.startswith("["):
        addr, _, rest = host[1:].partition("]")
        return addr, int(rest[1:]) if rest.startswith(":") else 80
    if host.count(":") == 1:
        addr, _, port = host.partition(":")
        return addr, int(port)
    return host, 80


class Device:
    def __init__(self, host, password, timeout=30):
        self.host = host
        self.password = password
        self.timeout = timeout
        self.token = None
        self.addr, self.port = parse_host(host)
        # the Host header names the device as a browser would: [IPv6] in brackets
        self.host_hdr = f"[{host}]" if host.count(":") > 1 and not host.startswith("[") else host

    def request(self, method, path, body=None, ctype="application/json", timeout=None):
        conn = http.client.HTTPConnection(self.addr, self.port, timeout=timeout or self.timeout)
        headers = {"X-PilotLight": "1", "Host": self.host_hdr}
        if self.token:
            headers["Authorization"] = "Bearer " + self.token
        if body is not None:
            headers["Content-Type"] = ctype
            if ctype == "application/json":
                body = json.dumps(body).encode()
        try:
            conn.request(method, path, body=body, headers=headers)
            resp = conn.getresponse()
            raw = resp.read()
        finally:
            conn.close()
        try:
            data = json.loads(raw) if raw else None
        except ValueError:
            data = None
        return resp.status, data

    def login(self):
        self.token = None
        status, data = self.request("POST", "/api/login", {"password": self.password})
        if status == 200:
            self.token = data["token"]
            return
        msg = (data or {}).get("error", "")
        if status == 421:
            msg += " (the device doesn't know this name: use its address, or add the name under Web access)"
        raise RuntimeError(f"login failed: HTTP {status} {msg}".strip())

    def status(self):
        status, data = self.request("GET", "/api/status")
        if status != 200:
            raise RuntimeError(f"status: HTTP {status}")
        return data


def log(host, msg):
    print(f"[{host}] {msg}", flush=True)


def push(host, password, image, info, wait_s):
    dev = Device(host, password)
    try:
        dev.login()
        before = dev.status()["firmware"]
        log(host, f"running {before['version']} ({before['elf_sha']}) in {before['running_slot']}")
        if info["elf_sha"].startswith(before["elf_sha"]):
            log(host, "already running this image; nothing to do")
            return "OK"
        if before.get("pending_verify"):
            return fail(host, "its current firmware is still being confirmed; try again later")

        log(host, f"uploading {len(image)} bytes ({info['version']})")
        t0 = time.time()
        status, data = dev.request("POST", "/api/ota", image, ctype="application/octet-stream", timeout=300)
        if status != 200:
            return fail(host, f"upload refused: HTTP {status} {(data or {}).get('error', '')}")
        log(host, f"uploaded in {time.time() - t0:.0f} s; device restarting")
    except (OSError, RuntimeError, http.client.HTTPException) as e:
        return fail(host, str(e))

    # Wait for it to go down, come back, and settle (confirmed or rolled back).
    time.sleep(5)
    deadline = time.time() + wait_s
    last, last_t = None, 0.0
    while time.time() < deadline:
        try:
            if not dev.token:
                dev.login()
            fw = dev.status()["firmware"]
        except (OSError, RuntimeError, http.client.HTTPException, KeyError, TypeError):
            dev.token = None
            time.sleep(3)
            continue
        running_new = info["elf_sha"].startswith(fw["elf_sha"])
        if running_new and not fw.get("pending_verify"):
            log(host, f"OK: {fw['version']} confirmed")
            return "OK"
        if not running_new and fw["elf_sha"] == before["elf_sha"]:
            lu = fw.get("last_update") or {}
            if lu.get("result") == "rolled_back":
                log(host, f"ROLLED-BACK: back on {fw['version']}; see the device log for why")
                return "ROLLED-BACK"
        if running_new:
            waiting = fw.get("confirm_waiting_for") or "..."
            if waiting != last or time.time() - last_t >= 60:
                log(host, f"confirming: waiting for {waiting}, {fw.get('confirm_left_s', '?')} s left")
                last, last_t = waiting, time.time()
        time.sleep(3)
    return fail(host, f"no confirmed result within {wait_s} s")


def fail(host, msg):
    log(host, f"FAILED: {msg}")
    return "FAILED"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("hosts", nargs="+", help="device addresses or names")
    ap.add_argument("--image", default="build/pilotlight.bin", help="app image (default: %(default)s)")
    ap.add_argument("--password-env", default="PL_PW", help="environment variable holding the admin password (default: %(default)s)")
    ap.add_argument("--parallel", type=int, default=1, help="hosts to update at once (default: 1)")
    ap.add_argument("--wait", type=int, default=420, help="seconds to wait for a result per host (default: confirm timeout 300 + 120)")
    ap.add_argument("--keep-going", action="store_true", help="carry on after a host fails (default: stop)")
    args = ap.parse_args()

    password = os.environ.get(args.password_env)
    if not password:
        sys.exit(f"Set the admin password in ${args.password_env} (e.g. read -rs {args.password_env}; export {args.password_env})")
    with open(args.image, "rb") as f:
        image = f.read()
    try:
        info = image_info(image)
    except ValueError as e:
        sys.exit(f"{args.image}: {e}")
    if info["project"] != "pilotlight":
        sys.exit(f"{args.image} is \"{info['project']}\", not Pilot Light")
    print(f"Image {args.image}: {info['version']}, ELF SHA-256 {info['elf_sha'][:16]}…, {len(image)} bytes")

    results = {}
    if args.parallel <= 1:
        for host in args.hosts:
            results[host] = push(host, password, image, info, args.wait)
            if results[host] != "OK" and not args.keep_going:
                print("Stopping (use --keep-going to continue past failures)")
                break
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.parallel) as ex:
            futs = {ex.submit(push, h, password, image, info, args.wait): h for h in args.hosts}
            for f in concurrent.futures.as_completed(futs):
                results[futs[f]] = f.result()

    print()
    for host in args.hosts:
        print(f"{results.get(host, 'SKIPPED'):12} {host}")
    sys.exit(0 if results and all(r == "OK" for r in results.values()) and len(results) == len(args.hosts) else 1)


if __name__ == "__main__":
    main()
