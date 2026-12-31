"""Exercise the XAtom USB line reader, chassis reply parser and spoken status offline."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class XAtomStatusTest(unittest.TestCase):
    def test_status(self):
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not shutil.which(cxx[0]) or not shutil.which(cc[0]):
            self.skipTest("requires host C and C++ compilers")
        cjson = ROOT / "managed_components/espressif__cjson/cJSON"
        with tempfile.TemporaryDirectory() as tmp:
            test = Path(tmp) / "status"
            if (cjson / "cJSON.c").is_file():
                obj = Path(tmp) / "cjson.o"
                subprocess.run(cc + ["-std=c99", "-c", str(cjson / "cJSON.c"),
                                     "-o", str(obj)], check=True)
                flags = [f"-I{cjson}", str(obj)]
            elif Path("/usr/include/cjson/cJSON.h").is_file():
                flags = ["-I/usr/include/cjson", "-lcjson"]
            else:
                self.skipTest("requires the managed cJSON component or libcjson-dev")

            source = Path(tmp) / "status.cc"
            source.write_text(r'''
#include <cassert>
#include "xtank_status.h"
using namespace xtank;

int main() {
    LineReader reader;
    auto feed = [&](std::string data) {
        const Line* result = nullptr;
        for (unsigned char c : data) result = reader.Feed(c);
        return result;
    };
    assert(!feed("boot log\r\nPRE"));
    assert(!strcmp(feed("VIEW1\r\n")->text, "PREVIEW1"));
    assert(!strcmp(feed("ACK 1 0 0\n")->text, "ACK 1 0 0"));
    assert(!feed("ACK 1 1 0\n"));
    assert(!feed("@" + std::string(1800, 'A') + "\n"));
    assert(!feed("@bad\rdata\n"));
    assert(!feed("@old"));
    reader.Reset();
    assert(!feed("data\n"));

    std::string frame = R"(@000000AB {"attached":true,"owner":"wired","left":-15,"right":100,)"
                        R"("ssid":"private","nfcId":"card","name":"中文[[[[[[[[[[[",)"
                        R"("wheels":{"stopped":false,"fault":true,"headingReady":false}})";
    Status s{};
    assert(!feed(frame.substr(0, 40)));
    auto line = feed(frame.substr(40) + "\r\n");
    assert(line && ParseStatus(line->text, 0xab, s));
    assert(s.left == -15 && s.right == 100 && !s.stopped && s.fault && !s.heading_ready);
    s.received_us = 10;
    auto spoken = Describe(Link::Ready, s, 999999);
    assert(spoken.find("未确认停稳") != std::string::npos);
    assert(spoken.find("有故障") != std::string::npos);
    for (auto word : {"private", "card", "中文"}) assert(spoken.find(word) == std::string::npos);
    assert(Describe(Link::Ready, s, 1000010).find("过期") != std::string::npos);
    for (auto state : {Link::Starting, Link::Computer, Link::Failed, Link::Waiting,
                       Link::Handshake, Link::Invalid})
        assert(Describe(state, s, 11).find("-15%") == std::string::npos);

    assert(!ParseStatus(frame.c_str(), 0xac, s));
    assert(!ParseStatus("@000000AB busy", 0xab, s));
    assert(!ParseStatus((frame + "x").c_str(), 0xab, s));
    for (auto replacement : {"101", "0.5", "null", "true", "[[[[[[[[[0]]]]]]]]]"}) {
        auto bad = frame;
        bad.replace(bad.find("-15"), 3, replacement);
        assert(!ParseStatus(bad.c_str(), 0xab, s));
    }
    assert(!ParseStatus("@000000AB {}", 0xab, s));
    frame.replace(frame.find("wired"), 5, "web");
    assert(!ParseStatus(frame.c_str(), 0xab, s));
}
''', encoding="utf-8")
            subprocess.run(cxx + ["-std=c++17", f"-I{ROOT}/scripts/tests/fixtures/xatom-legacy",
                                  str(source), *flags, "-o", str(test)], check=True)
            subprocess.run([str(test)], check=True)

            # The transport test supplies its own USB/RTOS doubles and a fake clock.
            for header in ("driver/usb_serial_jtag", "esp_log", "esp_timer", "freertos/FreeRTOS",
                           "freertos/queue", "freertos/task", "usb/cdc_acm_host"):
                stub = Path(tmp) / (header + ".h")
                stub.parent.mkdir(exist_ok=True)
                stub.touch()
            motion = Path(tmp) / "motion"
            subprocess.run(cxx + ["-std=c++20", f"-I{tmp}", f"-I{ROOT}/scripts/tests/fixtures/xatom-legacy",
                                  str(ROOT / "scripts/tests/xatom_motion.cc"), *flags,
                                  "-o", str(motion)], check=True)
            subprocess.run([str(motion)], timeout=10, check=True)
