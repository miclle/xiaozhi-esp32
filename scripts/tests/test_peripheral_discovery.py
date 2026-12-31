"""Offline protocol v1 and discovery, without a board or a serial port."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DiscoveryTest(unittest.TestCase):
    def test_discovery(self):
        src = ROOT / "main/peripheral"
        json = ROOT / "managed_components/espressif__cjson/cJSON"
        cc = shlex.split(os.environ.get("CC", "cc"))
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        with tempfile.TemporaryDirectory() as temp:
            flags = ["-Wall", "-Wextra", "-Werror", f"-I{src}"]
            libs = []
            if (json / "cJSON.c").exists():
                flags.append(f"-I{json}")
                libs.append(Path(temp) / "json.o")
                subprocess.run(cc + ["-std=c11", "-c", json / "cJSON.c", "-o", libs[0]], check=True)
            elif Path("/usr/include/cjson/cJSON.h").exists():
                flags.append("-I/usr/include/cjson")
                libs.append("-lcjson")
            else:
                self.skipTest("configure ESP-IDF or install libcjson-dev")
            objects = []
            for name in ("xp_wire", "xp_json"):
                obj = Path(temp) / (name + ".o")
                subprocess.run(cc + flags + ["-std=c11", "-c", src / (name + ".c"), "-o", obj],
                               check=True)
                objects.append(obj)
            test = Path(temp) / "discovery"
            subprocess.run(cxx + flags + ["-std=c++17", src / "discovery_client.cc",
                                         Path(__file__).with_name("peripheral_discovery.cc"),
                                         *objects, *libs, "-o", test], check=True)
            subprocess.run([test], check=True)
