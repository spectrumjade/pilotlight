"""Tests for the release tools:  python3 -m unittest discover -s test/tools"""
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import package_release as pr   # noqa: E402
import version as v            # noqa: E402

PARTITIONS = pr.read_partitions(os.path.join(ROOT, "partitions.csv"))
GOOD = [("bootloader.bin", 0x0, 20000), ("partition-table.bin", 0x8000, 0xC00),
        ("ota_data_initial.bin", 0x19000, 0x2000), ("pilotlight.bin", 0x20000, 1300000)]


class Version(unittest.TestCase):
    def test_from_describe(self):
        for args, want in [
            (("v1.2.0", 0, "a1b2c3d", False), "1.2.0"),
            (("v1.2.0", 5, "a1b2c3d", False), "1.2.1-dev.5+a1b2c3d"),
            (("v1.2.0", 0, "a1b2c3d", True), "1.2.1-dev.0+a1b2c3d.dirty"),
            (("v1.3.0-rc.1", 0, "a1b2c3d", False), "1.3.0-rc.1"),
            (("v1.3.0-rc.1", 5, "a1b2c3d", False), "1.3.0-rc.1.dev.5+a1b2c3d"),
            ((None, 40, "a1b2c3d", False), "0.0.0-dev.40+a1b2c3d"),
        ]:
            self.assertEqual(v.from_describe(*args), want)
            self.assertLessEqual(len(want), v.MAX_LEN)
        self.assertEqual(v.from_describe("v10.20.30-beta.1", 1234, "a1b2c3d", True), "10.20.30-beta.1.dev.1234")

    def test_tags(self):
        for ok in ("0.1.0", "1.2.3-rc.1", "10.0.0-beta"):
            self.assertIsNotNone(v.parse_release(ok))
        for bad in ("1.2", "1.2.3.4", "01.2.3", "1.2.3-", "1.2.3-rc.01", "1.2.3+x", "v1.2.3", "1.2.3\n", "1.2.3-" + "a" * 30):
            self.assertIsNone(v.parse_release(bad), bad)
        with self.assertRaises(ValueError):
            v.from_describe("v1.2.3.4", 1, "a1b2c3d", False)

    def test_git(self):
        with tempfile.TemporaryDirectory() as d:
            def git(*a):
                subprocess.run(["git", "-C", d, "-c", "user.name=t", "-c", "user.email=t@example.com", "-c",
                                "commit.gpgsign=false", "-c", "tag.gpgsign=false", *a], check=True, capture_output=True)
            git("init", "-q")
            git("commit", "-q", "--allow-empty", "-m", "a")
            self.assertRegex(v.from_git(d), r"^0\.0\.0-dev\.1\+[0-9a-f]{7}$")
            git("tag", "v1.0.0-rc.1")
            self.assertEqual(v.from_git(d), "1.0.0-rc.1")
            git("tag", "-a", "v1.0.0", "-m", "x")       # the release of the same commit wins
            git("tag", "vendor-9")
            self.assertEqual(v.from_git(d), "1.0.0")
            git("commit", "-q", "--allow-empty", "-m", "b")
            self.assertRegex(v.from_git(d), r"^1\.0\.1-dev\.1\+[0-9a-f]{7}$")


class Layout(unittest.TestCase):
    def test_our_layout_keeps_settings(self):
        pr.check_layout(GOOD, PARTITIONS)

    def refuses(self, parts, why):
        with self.assertRaisesRegex(ValueError, why):
            pr.check_layout(parts, PARTITIONS)

    def test_refuses_to_touch_data(self):
        self.refuses([("merged.bin", 0x0, 1400000)], "partition")
        self.refuses(GOOD + [("x", 0x9000, 1)], "nvs partition")
        self.refuses(GOOD + [("x", 0x1C000, 1)], "nvs_keys partition")
        self.refuses(GOOD + [("x", 0x720000, 1)], "coredump partition")
        # One byte too many erases the next sector, where the settings start
        self.refuses([GOOD[0], ("partition-table.bin", 0x8000, 0x1001)] + GOOD[2:], "nvs partition")

    def test_refuses_broken_sets(self):
        self.refuses(GOOD[:3], "no app image")
        self.refuses(GOOD[:2] + GOOD[3:], "otadata")
        self.refuses(GOOD[:3] + [("pilotlight.bin", 0x20000, 0x380001)], "fit")
        self.refuses([("bootloader.bin", 0x0, 0x8001)] + GOOD[1:], "partition table")

    def test_manifest(self):
        m = pr.manifest("1.2.0", GOOD)
        self.assertIs(m["new_install_prompt_erase"], True)
        with open(os.path.join(ROOT, "main", "pl_console.c")) as f:     # must match what Improv reports
            self.assertIn(f'{{ "{m["name"]}", esp_app_get_description()->version, "ESP32-S3"', f.read())


if __name__ == "__main__":
    unittest.main()
