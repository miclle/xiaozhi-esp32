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
            subprocess.run(cxx + flags + ["-std=c++17", src / "discovery_client.cc", src / "readonly_tools.cc",
                                         Path(__file__).with_name("peripheral_discovery.cc"),
                                         *objects, *libs, "-o", test], check=True)
            subprocess.run([test], check=True)

            # Compile the actual board adapter against deterministic USB/RTOS doubles.
            for header in ("driver/usb_serial_jtag", "esp_log", "esp_timer", "esp_heap_caps",
                           "esp_random", "freertos/FreeRTOS", "freertos/queue", "freertos/task",
                           "usb/cdc_acm_host", "usb/usb_helpers", "mcp_server"):
                stub = Path(temp) / (header + ".h")
                stub.parent.mkdir(exist_ok=True)
                stub.touch()
            board = ROOT / "main/boards/xatom-supermini"
            adapter = Path(temp) / "adapter"
            subprocess.run(cxx + flags + ["-std=c++20", f"-I{temp}", f"-I{board}", f"-I{src.parent}",
                                         src / "discovery_client.cc", src / "readonly_tools.cc",
                                         Path(__file__).with_name("xatom_readonly.cc"),
                                         *objects, *libs, "-o", adapter], check=True)
            subprocess.run([adapter], check=True, timeout=10)
