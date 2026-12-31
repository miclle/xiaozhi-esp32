// Run the board's actual USB worker loop against a deterministic clock and
// serial bridge. No ESP-IDF runtime, network or connected hardware is used.
#include <cassert>
#include <string>
#include <tuple>
#include <vector>

#include "xtank_status.h"

using esp_err_t = int;
using cdc_acm_dev_hdl_t = void*;
using TaskHandle_t = void*;
using TickType_t = unsigned;
using QueueHandle_t = bool;
constexpr int CDC_ACM_HOST_DEVICE_DISCONNECTED = 1, CDC_ACM_HOST_ERROR = 2, ESP_OK = 0,
              ESP_ERR_NO_MEM = 1, ESP_INTR_FLAG_LEVEL1 = 1, USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS = 1,
              CDC_HOST_ANY_DEV_ADDR = 0, pdPASS = 1, pdTRUE = 1, portMAX_DELAY = 99999;
#define ESP_LOGE(...) ((void)err)
struct cdc_acm_host_dev_event_data_t {
    int type;
};
struct cdc_acm_line_coding_t {
    int dwDTERate, bDataBits;
};
struct usb_host_config_t {
    bool skip_phy_setup;
    int intr_flags;
};
struct cdc_acm_host_open_config_t {
    int vid, pid, interface_idx, dev_addr, connection_timeout_ms, out_buffer_size, in_buffer_size;
    void (*event_cb)(const cdc_acm_host_dev_event_data_t*, void*);
    bool (*data_cb)(const uint8_t*, size_t, void*);
};

static int64_t now_us = 100000;
int64_t esp_timer_get_time() { return now_us; }
bool usb_serial_jtag_is_connected() { return true; }
int pdMS_TO_TICKS(int n) { return n / 10; }
bool ready = false;
xtank::Line buffer;
void xQueueOverwrite(bool, const xtank::Line* line) {
    buffer = *line;
    ready = true;
}
void xQueueReset(bool) { ready = false; }
bool xQueueReceive(bool, xtank::Line* out, int ticks) {
    if (!ready) {
        now_us += ticks * 10000;
        return false;
    }
    *out = buffer;
    ready = false;
    return true;
}
int cdc_acm_host_line_coding_set(void*, const cdc_acm_line_coding_t* c) {
    assert(c->dwDTERate == 115200 && c->bDataBits == 8);
    return 0;
}
int cdc_acm_host_set_control_line_state(void*, bool a, bool b) {
    assert(!a && !b);
    return 0;
}
int cdc_acm_host_data_tx_blocking(void*, const uint8_t*, size_t, int);
void ulTaskNotifyTake(int, TickType_t);
void xTaskNotifyGive(void*) {}
void* xTaskGetCurrentTaskHandle() { return nullptr; }
void vTaskDelay(int) {}
int usb_host_lib_handle_events(...) { abort(); }
int usb_host_install(...) { abort(); }
int cdc_acm_host_install(...) { abort(); }
void usb_host_uninstall() {}
void cdc_acm_host_uninstall() {}
void usb_host_device_free_all() {}
int cdc_acm_host_open(...) { abort(); }
void cdc_acm_host_close(...) {}
int xTaskCreate(...) { abort(); }
void vTaskDelete(...) {}
bool xQueueCreate(...) { return true; }
void vQueueDelete(...) {}
#include "xtank_usb.cc"

namespace {
using namespace xtank;
constexpr char kStationary[] =
    R"({"owner":"wired","attached":true,"left":0,"right":0,"liveMotors":true,)"
    R"("settings":{"chassis":"tracked"},"wheels":{"mode":"closed","duty":[0,0],)"
    R"("fault":false,"headingReady":false,"stopped":true}})";
std::string scenario, word;
std::vector<std::string> commands;
int64_t start, stop;
std::vector<int64_t> sent_at;
bool submitted;

void Disconnect() {
    cdc_acm_host_dev_event_data_t event{CDC_ACM_HOST_DEVICE_DISCONNECTED};
    OnEvent(&event, nullptr);
}

void Speak() {
    VoiceActivity(true);
    now_us += 100000;
    VoiceActivity(false);
    Transcript("坦克" + word + "一下。");
}

void Run(std::string mode, std::string direction = "前进") {
    scenario = mode;
    word = direction;
    commands.clear();
    sent_at.clear();
    diag = {};
    start = stop = 0;
    submitted = false;
    uint32_t seq = 1;
    SetLink(Link::Handshake);
    VoiceChannel(true);
    Poll(nullptr, seq);
    assert(submitted);
    assert(commands.size() <= kMaxFrames + 2);
}
}  // namespace

void ulTaskNotifyTake(int, TickType_t ticks) {
    if (phase == Phase::Moving) {
        assert(start && !stop);
        if (scenario == "voice stop")
            Transcript("停车！");
        if (scenario == "button")
            LidPressed(true);
        if (scenario == "network")
            VoiceChannel(false);
        if (scenario == "unplug")
            Disconnect();
        if (scenario == "new voice" && sent_at.size() == 3) {
            VoiceActivity(true);
            VoiceActivity(false);
            Transcript("下午开会。");
        }
        if (scenario == "negative" && sent_at.size() == 3)
            Transcript("不要动！");
        if (scenario == "conflict" && sent_at.size() == 3)
            Transcript("坦克后退");
        if (scenario == "stop tool" && sent_at.size() == 4)
            Stop();
        if (scenario == "late worker")
            now_us += 150000;
        if (scenario == "stall")
            now_us += 500000;
        if (phase == Phase::Moving)
            now_us += ticks * 10000;
        return;
    }
    if (submitted) {
        SetLink(Link::Waiting);
        return;
    }
    if (scenario == "in flight")
        return;
    submitted = true;
    assert(phase == Phase::Idle && link == Link::Ready);
    if (scenario == "no silence" || scenario == "too old") {
        VoiceActivity(true);
        now_us += scenario == "too old" ? 4100000 : 400000;
        latest.received_us = now_us;
        Transcript("坦克" + word);
    } else {
        Speak();
    }
    if (scenario == "talking" || scenario == "stale voice") {
        now_us += 94000;
        VoiceActivity(true);
        now_us += 50000;
        VoiceActivity(false);
        Transcript("要不要喝水？");
    }
    if (scenario == "overlap")
        Transcript("坦克左转");
    if (scenario == "revoked")
        Transcript("取消！");
    if (scenario == "ambiguous")
        Transcript("不要让坦克前进");
    if (scenario == "no tool")
        return;
    auto receipt = now_us;
    if (scenario == "delayed")
        now_us += 300000;
    if (scenario == "stale voice") {
        now_us += 2500000;
        latest.received_us = now_us;
        receipt = now_us;
    }
    if (scenario == "stop before")
        Stop();
    if (scenario == "reconnect") {
        auto saved = latest;
        Disconnect();
        SetLink(Link::Ready);
        latest = saved;
    }
    Jog(scenario == "mismatch" ? "右转" : word, receipt, scenario != "ended");
    if (scenario == "stop queued")
        Stop();
    if (scenario == "duplicate")
        assert(Jog(word, receipt).find("已提交") == std::string::npos);
}

int cdc_acm_host_data_tx_blocking(void*, const uint8_t* bytes, size_t size, int) {
    std::string request(reinterpret_cast<const char*>(bytes), size);
    std::string response;
    if (request == "\nP\n")
        response = "log\r\nPREVIEW1\r\n";
    else if (request == "D 1 0 0\n")
        response = "ACK 1 0 0\n";
    else if (request[0] == '@') {
        assert(request.substr(9) == "V\n");
        response = request.substr(0, 9) + " " + kStationary + "\r\n";
        if (scenario == "in flight" && request == "@00000003V\n") {
            // A valid but older idle poll overlaps the tool request. The
            // subsequent, post-request snapshot must veto it.
            submitted = true;
            Speak();
            assert(Jog(word, now_us).find("已提交") != std::string::npos);
        } else if (submitted && (scenario == "fault" || scenario == "in flight"))
            response.replace(response.find("false"), 5, "true");
        if (submitted && scenario == "bad V")
            response = "@0000000A {}\n";
        if (submitted && scenario == "malformed V")
            response = request.substr(0, 9) + " {}\n";
        if (submitted && scenario == "lost V")
            return 0;
        if (submitted && scenario == "error V")
            return 1;
        if (submitted && scenario == "late check")
            now_us += 360000;
    } else {
        commands.push_back(request);
        assert(commands.size() <= kMaxFrames + 2);
        response = "ACK" + request.substr(1);
        if (request[0] == 'A') {
            if (scenario == "stop arm")
                Stop();
            if (scenario == "bad arm")
                response = "ACK 404 0 0\n";
            if (scenario == "late arm")
                now_us += 80000;
        } else if (request[0] == 'M') {
            if (!start)
                start = now_us;
            sent_at.push_back(now_us - start);
            if (scenario == "late stop" && sent_at.size() == 4)
                Transcript("停车！");
            if (scenario == "drop third" && sent_at.size() == 3)
                return 0;
            if (scenario == "unplug third" && sent_at.size() == 3)
                Disconnect();
            if (scenario == "old echo" && sent_at.size() == 2)
                response = "ACK 5 15 15\n";
            if (scenario == "reject third" && sent_at.size() == 3)
                response = "STOPPED\r\n";
            if (scenario == "lost ack")
                return 0;
            if (scenario == "wrong ack")
                response = "ACK 5 15 -15\n";
            if (scenario == "tx error")
                return 1;
        } else {
            assert(request[0] == 'D' && request.ends_with(" 0 0\n"));
            stop = now_us;
            if (scenario == "lost stop")
                return 0;
        }
    }
    now_us += 20000;
    for (auto c : response)
        Receive(reinterpret_cast<const uint8_t*>(&c), 1, nullptr);
    return 0;
}

int main() {
    Worker(nullptr);
    assert(GetStatus().find("电脑") != std::string::npos && !Stop());
    for (auto s : {"不要让坦克前进", "坦克前进吗？", "坦克前进再左转", "坦克一直前进", "前进",
                   "坦克前进三次", "他说坦克左转", "坦克前进十秒", "坦克加速"})
        assert(SpokenDirection(s) == Direction::None);
    assert(SpokenDirection("请让坦克左转一点。") == Direction::Left);
    VoiceTurn test;
    test.Transcript(Direction::Forward, 10);
    const char* reason;
    assert(!test.Consume(Direction::Forward, 11, 12, reason) && reason);
    auto contains = [](const char* s) { return GetDiagnostics().find(s) != std::string::npos; };
    Transcript("保密信息，坦克前进吗？");
    assert(contains("整句未匹配") && !contains("保密信息"));
    static_assert(kMaxFrames == 6 && kPulseUs == 600000 && kIntervalUs == 100000);
    // Delays from the bench trace: text after speech end, background
    // onset after text and tool dispatch after text. No live device involved.
    for (auto [d, stt, noise, tool] : std::initializer_list<std::tuple<Direction, int, int, int>>{
             {Direction::Forward, 40, 94, 1333},
             {Direction::Forward, 440, 100, 564},
             {Direction::Reverse, 27, 169, 477},
             {Direction::Left, 435, 104, 665}}) {
        VoiceTurn v;
        v.Activity(true, 100000);
        v.Activity(false, 500000);
        auto recognized = 500000 + stt * 1000;
        assert(!v.Transcript(d, recognized));
        auto expires = v.expires;
        v.Activity(true, recognized + noise * 1000);
        v.Activity(false, recognized + noise * 1000 + 100000);
        assert(v.expires == expires);
        auto receipt = recognized + tool * 1000;
        assert(v.Consume(d, receipt, receipt, reason) > receipt && !reason);
        assert(!v.Consume(d, receipt, receipt, reason));
    }
    VoiceTurn late;
    late.Activity(true, 1);
    assert(!late.Transcript(Direction::Right, 500000));
    assert(!late.Consume(Direction::Right, 8174000, 8174000, reason));
    for (auto mode : {"new voice", "talking", "no silence"}) {
        Run(mode);
        assert(diag.accepted == 1 && sent_at.size() == 6 && stop - start == 600000);
    }
    for (auto mode : {"overlap", "revoked", "ambiguous", "too old"}) {
        Run(mode);
        assert(!start && diag.accepted == 0 && !contains("授权"));
    }
    Run("no tool");
    assert(contains("识别前进") && diag.calls == 0 && !start && commands.empty());
    Run("duplicate");
    assert(diag.calls == 2 && diag.accepted == 1 && sent_at.size() == 6 && stop - start == 600000);
    for (auto [name, targets] : {std::pair{"前进", "15 15"},
                                 {"后退", "-15 -15"},
                                 {"左转", "-20 20"},
                                 {"右转", "20 -20"}}) {
        Run("normal", name);
        assert(commands.size() == 8 && commands.front() == "A 4 0 0\n" &&
               commands.back() == "D 11 0 0\n");
        assert(sent_at.size() == 6);
        for (size_t i = 0; i < sent_at.size(); ++i) {
            assert(commands[i + 1] == "M " + std::to_string(5 + i) + " " + targets + "\n");
            assert(sent_at[i] == static_cast<int64_t>(i) * 100000);
        }
        assert(stop - start == 600000);
        assert(contains("点动计时到期") && contains("距首帧 #11 600ms") && contains("停车D确认"));
        assert(contains("停车后复核停稳"));
        assert(diag.sessions == 1 && diag.calls == 1 && diag.accepted == 1 && diag.polls == 3);
    }
    for (auto [mode, text] : {std::pair{"lost V", "状态V等待超时"},
                              {"bad V", "状态V序号或帧类型不符"},
                              {"malformed V", "状态V内容无效"},
                              {"error V", "状态V发送失败"},
                              {"fault", "轮速故障"},
                              {"mismatch", "方向与识别不符"},
                              {"late check", "起步超时"},
                              {"stale voice", "口令过期"},
                              {"delayed", "工具调度超时"}}) {
        Run(mode);
        assert(commands.empty() && contains(text));
    }
    for (auto mode : {"in flight", "reconnect"}) {
        Run(mode);
        assert(commands.empty());
    }
    for (auto mode : {"stop before", "stop queued", "stop arm", "late arm", "bad arm", "ended"}) {
        Run(mode);
        assert(!start && stop);
    }
    for (auto mode : {"voice stop", "network", "tx error", "lost ack", "wrong ack", "button"}) {
        Run(mode);
        assert(start && stop >= start && stop - start <= 80000);
        LidPressed(false);
    }
    for (auto [mode, count, text] :
         std::initializer_list<std::tuple<const char*, size_t, const char*>>{
             {"negative", 3, "中止语音停车"},
             {"conflict", 3, "中止收到其他动作口令"},
             {"stop tool", 4, "中止停车工具"},
             {"late stop", 4, "中止语音停车"},
             {"drop third", 3, "运动M回执超时"},
             {"old echo", 2, "运动M回执不符"},
             {"reject third", 3, "运动M底盘拒绝"},
             {"late worker", 1, "续帧调度超时"},
             {"stall", 1, "续帧调度超时"}}) {
        Run(mode);
        assert(sent_at.size() == count && stop && contains(text) && !contains("点动计时到期"));
    }
    Run("lost V");
    assert(diag.timeouts == 1 && diag.disconnects == 0);
    SetLink(Link::Handshake);
    uint32_t retry_seq = 10;
    scenario = "restored";
    Poll(nullptr, retry_seq);
    assert(diag.sessions == 2 && commands.empty() && contains("状态V等待超时"));
    cdc_acm_host_dev_event_data_t error{CDC_ACM_HOST_ERROR};
    OnEvent(&error, nullptr);
    assert(contains("USB主机错误") && diag.errors == 1 && diag.disconnects == 0);
    Run("unplug third");
    assert(!stop && sent_at.size() == 3 && diag.disconnects == 1 && contains("USB设备断开"));
    for (int i = 0; i < 30; ++i)
        Transcript("停车");
    assert(contains("USB设备断开") && !contains("开始发送"));
    Run("unplug");
    assert(start && !stop && link == Link::Waiting);
    Run("lost stop");
    assert(start && stop - start == 600000 && phase == Phase::Stopping &&
           contains("停车D回执超时"));
}
