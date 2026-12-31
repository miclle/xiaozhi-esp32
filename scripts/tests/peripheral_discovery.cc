#include <cassert>
#include <cstring>
#include <vector>
#include "discovery_client.h"
#include "readonly_tools.h"

using Bytes = std::vector<uint8_t>;
using Frames = std::vector<Bytes>;
static bool save(void* ctx, const uint8_t* p, size_t n) {
    static_cast<Frames*>(ctx)->emplace_back(p, p + n);
    return true;
}
static Frames encode(xp_key key, const std::string& data) {
    Frames frames;
    assert(xp_send(key, data.data(), data.size(), save, &frames));
    return frames;
}
static void wire() {
    // Independent little-endian/CRC vector (Python struct.pack and zlib.crc32).
    const Bytes expected = {0x7e, 1, 1, 8, 7, 6,    5,    4,    3,    2,    1,    4,    3,   2,
                            1,    0, 1, 2, 0, 0x7b, 0x7d, 0x5d, 0xc0, 0x5b, 0x74, 0xc2, 0x7e};
    xp_key key{0x0102030405060708ULL, 0x01020304, XP_REQUEST};
    assert(encode(key, "{}")[0] == expected);
    xp_decoder rx{};
    std::vector<std::string> got;
    auto feed = [&](const Bytes& bytes, uint64_t now = 0) {
        xp_feed(
            &rx, bytes.data(), bytes.size(), now,
            [](void* ctx, xp_key, const uint8_t* data, size_t n) {
                static_cast<std::vector<std::string>*>(ctx)->emplace_back(
                    reinterpret_cast<const char*>(data), n);
            },
            &got);
    };
    for (auto b : expected)
        feed({b});
    assert(got.size() == 1 && got.back() == "{}");
    auto bad = expected;
    bad[12] ^= 1;
    feed(bad);
    bad = expected;
    bad[21] = 0x41;
    feed(bad);
    feed({0x7e, 0x7d, 0x7e});
    feed(Bytes(800, 0x41));
    feed({0x7e, 0x7e});
    assert(got.size() == 1);
    auto joined = expected;
    joined.insert(joined.end(), expected.begin(), expected.end());
    feed(joined);
    assert(got.size() == 3);
    const std::string max(XP_MAX, '~');
    auto frames = encode(key, max);
    assert(frames.size() == 16);
    assert(!xp_send(key, max.data(), XP_MAX + 1, save, &frames));
    assert(!xp_send({1, 1, XP_BLOCK}, max.data(), 257, save, &frames));
    for (auto& f : frames) {
        assert(f.size() <= XP_FRAME);
        feed(f);
        if (&f != &frames.back())
            feed(f);
    }
    assert(got.size() == 4 && got.back() == max);
    feed(frames[0]);
    feed(frames[2]);
    for (size_t i = 1; i < frames.size(); ++i)
        feed(frames[i]);
    auto conflicting = encode(key, std::string(XP_MAX, '}'));
    feed(frames[0]);
    feed(conflicting[0]);
    for (size_t i = 1; i < frames.size(); ++i)
        feed(frames[i]);
    assert(got.size() == 4);
    auto a = encode({1, 1, XP_EVENT}, std::string(257, 'a'));
    auto b = encode({1, 1, XP_REPLY}, std::string(257, 'b'));
    auto c = encode({2, 1, XP_EVENT}, std::string(257, 'c'));
    feed(a[0]);
    feed(b[0]);
    feed(c[0]);
    feed(expected);
    feed(b[1]);
    feed(a[1]);
    feed(c[1]);
    assert(got.size() == 7 && got[4] == "{}" && got[5][0] == 'b' && got[6][0] == 'a');
    feed(a[0]);
    feed(a[0], 999);
    feed(a[1], 1000);
    assert(got.size() == 7);
    feed(a[0], 1001);
    feed(a[1], 2000);
    assert(got.size() == 8);
    for (const char* bad_json :
         {"[]", "{}{}", "{\"a\":0,\"a\":1}", "{\"a\":\"\\u0000\"}", "{\"b\":\"\xc0\x80\"}",
          "{\"n\":1e999}", "{\"a\":[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]}"})
        assert(!xp_object(reinterpret_cast<const uint8_t*>(bad_json), strlen(bad_json)));
}

static void discovery() {
    peripheral::Discovery client(0);
    uint64_t epoch = 0;
    uint32_t id = 0;
    auto reply = [&](const std::string& result) {
        Frames requests;
        client.Poll(0, save, &requests);
        assert(requests.size() == 1);
        auto frames =
            encode({epoch, ++id, XP_REPLY}, R"({"state":"completed","result":)" + result + "}");
        for (auto& f : frames)
            client.Feed(f.data(), f.size(), 0);
    };
    auto start = [&](bool compact = false) {
        assert(client.Start(++epoch, 0));
        id = 0;
        reply(
            compact
                ? R"({"protocolVersion":1,"pingIntervalMs":300,"linkTimeoutMs":1500,"readingsV1":true})"
                : R"({"protocolVersion":1,"pingIntervalMs":300,"linkTimeoutMs":1500})");
        reply(
            R"({"protocolVersion":1,"bootId":1,"capRevision":1,"name":"test","deviceId":"1","model":"m","firmwareVersion":"v"})");
        assert(client.Connected() && !client.Info());
    };
    auto page = [&](std::string data, std::string cursor) {
        reply(R"({"bootId":1,"capRevision":1,"data":)" + data + ",\"nextCursor\":" + cursor + "}");
    };
    for (auto data : {R"({"methods":{},"statusFields":{"f":{"type":"boolean","maxAgeMs":100}}})",
                      R"({"events":[]})"}) {
        start();
        page(data, "\"a\"");
        page(data, "null");
        assert(!client.Connected() && !client.Capabilities());
    }
    start();
    page("{}", "\"a\"");
    page("{}", "\"a\"");
    assert(!client.Connected());
    start();
    for (int i = 0; i < 16; ++i)
        page("{}", "\"" + std::to_string(i) + "\"");
    assert(!client.Connected());
    start();
    for (int i = 0; i < 5; ++i) {
        std::string methods;
        for (int j = 0; j < 13; ++j) {
            if (j)
                methods += ",";
            methods += "\"m" + std::to_string(i * 13 + j) +
                       R"(":{"mode":"instant","access":"read","parameters":{},"returns":{}})";
        }
        page("{\"methods\":{" + methods + "}}", "\"" + std::to_string(i) + "\"");
    }
    assert(!client.Connected());
    start();
    page("{}", "\"a\"");
    reply(R"({"bootId":1,"capRevision":2,"data":{},"nextCursor":null})");
    assert(!client.Connected());
    start();
    page(
        R"({"methods":{},"statusFields":{"point":{"type":"object","maxAgeMs":100,"fields":{"x":{"type":"integer"}}}}})",
        "null");
    reply(R"({"receivedAtMs":1000,"sentAtMs":1000})");
    reply(R"({"faults":[],"lastCode":null,"lastAtMs":null})");
    reply(
        R"({"bootId":1,"capRevision":1,"snapshotAtMs":1000,"validForMs":120,"conditions":{},"faults":[],"values":{"point":{"valid":true,"value":{"x":3},"sampledAtMs":999}}})");
    assert(client.Ready() && client.Reading("point", 98) && !client.Reading("point", 99));
    auto change =
        encode({epoch, 1, XP_EVENT}, R"({"event":"capabilities.changed","eventId":1,"bootId":1})");
    client.Feed(change[0].data(), change[0].size(), 100);
    assert(!client.Connected() && !client.Info());
    // The compact view must never inherit control metadata, fill in missing
    // fields or transfer readings from another boot or capability revision.
    auto projected = [&](std::string values, unsigned revision = 1) {
        start(true);
        page(R"({"methods":{},"statusFields":{"f":{"type":"boolean","maxAgeMs":100}}})", "null");
        reply(R"({"receivedAtMs":1000,"sentAtMs":1000})");
        reply(R"({"faults":[],"lastCode":null,"lastAtMs":null})");
        reply(
            R"({"bootId":1,"capRevision":1,"snapshotAtMs":1000,"validForMs":120,"conditions":{},"faults":[],"values":{"f":{"valid":true,"value":true,"sampledAtMs":999}}})");
        assert(client.Status(0) && client.RefreshReadings(false));
        reply(R"({"bootId":1,"capRevision":)" + std::to_string(revision) +
              R"(,"snapshotAtMs":1000,"validForMs":120,"faults":[],"values":)" + values + "}");
    };
    projected(R"({"f":[39,false]})");
    assert(client.Ready() && !client.Status(0));
    assert(cJSON_IsFalse(client.Reading("f", 60)) && !client.Reading("f", 61));
    assert(client.Readings(119) && !client.Readings(120));
    projected(R"({"f":null})");
    assert(client.Ready() && !client.Reading("f", 0));
    projected(R"({"f":[0,true]})", 2);
    assert(!client.Connected());
    for (const char* values : {"{}", R"({"g":[0,true]})", R"({"f":[-1,true]})",
                               R"({"f":[1.5,true]})", R"({"f":[1001,true]})", R"({"f":[0,1]})",
                               R"({"f":[0,true,false]})", R"({"f":[0,true],"f":[0,false]})"}) {
        projected(values);
        assert(!client.Connected() && !client.Readings(0));
    }
    projected(std::string(256, ' ') + R"({"f":[0,true]})");
    assert(!client.Connected());

    start();
    Frames pending;
    client.Poll(0, save, &pending);
    for (auto f : encode({epoch - 1, id + 1, XP_REPLY}, "{}"))
        client.Feed(f.data(), f.size(), 0);
    for (auto f : encode({epoch, id + 2, XP_REPLY}, "{}"))
        client.Feed(f.data(), f.size(), 0);
    assert(client.Connected() && !client.Capabilities());
    client.Poll(1000, save, &pending);
    assert(!client.Connected() && !client.Start(epoch, 1001));
    start();
    client.Poll(0, [](void*, const uint8_t*, size_t) { return false; }, nullptr);
    assert(!client.Connected());
}

int main() {
    using peripheral::RejectCall;
    auto rejected = [](const std::string& text) {
        return text.find("INVALID_ARGUMENT") != std::string::npos;
    };
    for (auto data :
         {"[]", "null", "{}", R"([{"method":"motion.x","params":{},"id":1}])",
          R"([{"method":"device.ping","params":{}}])", R"([{"method":"a","params":{"seq":1}}])"})
        assert(rejected(RejectCall("", data, true)));
    for (auto data : {R"({"a":1,"a":2})", R"({"session":1})", "[]", "null", "{} trailing"})
        assert(rejected(RejectCall("motion.x", data, false)));
    assert(rejected(RejectCall("control.stop", "{}", false)));
    assert(RejectCall("motion.x", "{}", false).find("READ_ONLY") != std::string::npos);
    assert(RejectCall("", R"([{"method":"motion.x","params":{}}])", true).find("READ_ONLY") !=
           std::string::npos);
    wire();
    discovery();
}
