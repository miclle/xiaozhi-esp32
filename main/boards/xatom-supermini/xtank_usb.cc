#include "xtank_usb.h"

#include <mutex>

#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "usb/cdc_acm_host.h"
#include "xtank_diagnostics.h"
#include "xtank_status.h"

namespace xtank {
namespace {
constexpr char kTag[] = "XTank";
std::mutex lock;
Link link = Link::Starting;
Status latest{};
LineReader reader;
QueueHandle_t replies;
Line reply;

// The worker owns USB transmission. Callbacks only revoke or submit one pulse.
enum class Phase { Idle, Queued, Arming, Moving, Stopping };
Phase phase = Phase::Idle;
VoiceTurn turn;
Diagnostics diag;
int64_t first_move = 0;
bool new_session = false;
int64_t awaiting_rest_since = 0;
bool channel_open = false;
bool lid_down = false;
Direction pending = Direction::None;
int64_t queued_at = 0;
int64_t start_by = 0;
TaskHandle_t worker = nullptr;

void CancelLocked(bool explicit_stop, const char* cause) {
    if (phase != Phase::Idle && phase != Phase::Stopping)
        diag.Add(esp_timer_get_time(), "中止", cause);
    else if (turn.direction != Direction::None)
        diag.Add(esp_timer_get_time(), "取消待执行口令", cause);
    turn = {};
    if (link == Link::Ready && (explicit_stop || phase != Phase::Idle)) {
        phase = Phase::Stopping;
        xTaskNotifyGive(worker);
    }
}

const char* BlockedLocked(int64_t now) {
    if (!channel_open)
        return "语音会话关闭";
    if (lid_down)
        return "顶盖按下";
    if (link != Link::Ready)
        return "有线会话未就绪";
    if (phase != Phase::Idle)
        return "已有动作或正在停车";
    if (now < latest.received_us || now - latest.received_us >= 650000)
        return "底盘状态过期";
    return latest.drive_ready ? nullptr : latest.block;
}

bool ReadyLocked(int64_t now) { return !BlockedLocked(now); }

void SetLinkLocked(Link state) {
    first_move = 0;
    new_session = state == Link::Handshake;
    awaiting_rest_since = 0;
    turn = {};
    phase = Phase::Idle;
    link = state;
    latest = {};
}

void SetLink(Link state) {
    std::lock_guard guard(lock);
    SetLinkLocked(state);
}

bool Receive(const uint8_t* data, size_t size, void*) {
    for (size_t i = 0; i < size; ++i) {
        if (Line* line = reader.Feed(data[i])) {
            line->received_us = esp_timer_get_time();
            xQueueOverwrite(replies, line);
        }
    }
    return true;
}

void OnEvent(const cdc_acm_host_dev_event_data_t* event, void*) {
    if (event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED || event->type == CDC_ACM_HOST_ERROR) {
        std::lock_guard guard(lock);
        const bool unplug = event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED;
        auto now = esp_timer_get_time();
        diag.FailureAt(now, unplug ? Diagnostics::Failure::Unplug : Diagnostics::Failure::Transport,
                       "USB", unplug ? "设备断开" : "主机错误", 0,
                       first_move ? (now - first_move) / 1000 : -1);
        SetLinkLocked(Link::Waiting);
    }
}

bool SessionActive() {
    std::lock_guard guard(lock);
    return link == Link::Handshake || link == Link::Ready;
}

using Failure = Diagnostics::Failure;
bool Failed(Failure kind, const char* stage, const char* reason, uint32_t seq, int64_t sent) {
    std::lock_guard guard(lock);
    const auto now = esp_timer_get_time();
    if (link != Link::Waiting)
        diag.FailureAt(now, kind, stage, reason, seq, (now - sent) / 1000);
    return false;
}

// One bounded exchange at a time. Only this worker touches the open handle.
bool Exchange(cdc_acm_dev_hdl_t device, const char* request, const char* stage, uint32_t seq,
              const char* expected = nullptr) {
    if (!SessionActive())
        return false;
    xQueueReset(replies);
    auto sent = esp_timer_get_time();
    if (cdc_acm_host_data_tx_blocking(device, reinterpret_cast<const uint8_t*>(request),
                                      strlen(request), 250) != ESP_OK)
        return Failed(Failure::Transport, stage, "发送失败", seq, sent);
    if (xQueueReceive(replies, &reply, pdMS_TO_TICKS(450)) != pdTRUE)
        return Failed(Failure::Timeout, stage, "等待超时", seq, sent);
    if (expected && strcmp(reply.text, expected))
        return Failed(Failure::Invalid, stage, "回执不符", seq, sent);
    return SessionActive();
}

const char* Stage(char verb) { return verb == 'A' ? "预备A" : verb == 'M' ? "运动M" : "停车D"; }

// Never retry an unconfirmed frame. The previous M must have been acknowledged
// before another is even scheduled. Revalidate cancellation at the point of dispatch.
bool Command(cdc_acm_dev_hdl_t device, char verb, uint32_t seq, Targets target, int64_t& sent,
             int64_t due = 0) {
    char frame[48], expected[48];
    snprintf(frame, sizeof(frame), "%c %u %d %d\n", verb, static_cast<unsigned>(seq), target.left,
             target.right);
    snprintf(expected, sizeof(expected), "ACK %u %d %d", static_cast<unsigned>(seq), target.left,
             target.right);
    xQueueReset(replies);
    {
        std::lock_guard guard(lock);
        sent = esp_timer_get_time();
        if (link != Link::Ready)
            return false;
        if (verb != 'D') {
            if (!channel_open || lid_down || phase != (due ? Phase::Moving : Phase::Arming))
                return false;
            if (due && (sent < due || sent - due > kMaxLatenessUs)) {
                diag.Add(sent, "续帧调度超时", "", seq, (sent - due) / 1000);
                return false;
            }
            if (!due && sent >= start_by) {
                diag.Add(sent, Stage(verb), "起步超时", seq);
                return false;
            }
            if (verb == 'A') {
                start_by = std::min(start_by, sent + kAckUs);
            } else if (!due) {
                phase = Phase::Moving;
                first_move = sent;
                diag.Add(sent, "开始发送", DirectionName(pending), seq);
            }
        } else {
            diag.Add(sent, "发送停车D", first_move ? "，距首帧" : "", seq,
                     first_move ? (sent - first_move) / 1000 : -1);
            first_move = 0;
        }
    }
    if (cdc_acm_host_data_tx_blocking(device, reinterpret_cast<const uint8_t*>(frame),
                                      strlen(frame), 40) != ESP_OK)
        return Failed(Failure::Transport, Stage(verb), "发送失败", seq, sent);
    while (esp_timer_get_time() - sent < kAckUs) {
        {
            std::lock_guard guard(lock);
            if (link != Link::Ready || (verb != 'D' && phase == Phase::Stopping))
                return false;
        }
        if (xQueueReceive(replies, &reply, 1) != pdTRUE)
            continue;
        auto now = esp_timer_get_time();
        if (now - sent >= kAckUs)
            break;
        if (reply.received_us < sent || strcmp(reply.text, expected))
            return Failed(Failure::Invalid, Stage(verb),
                          !strcmp(reply.text, "STOPPED") ? "底盘拒绝" : "回执不符", seq, sent);
        std::lock_guard guard(lock);
        if (link != Link::Ready || (verb != 'D' && phase == Phase::Stopping))
            return false;
        diag.Add(now, Stage(verb), "确认", seq, (now - sent) / 1000);
        return true;
    }
    return Failed(Failure::Timeout, Stage(verb), "回执超时", seq, sent);
}

bool StopAndConfirm(cdc_acm_dev_hdl_t device, uint32_t& sequence) {
    int64_t sent;
    {
        std::lock_guard guard(lock);
        if (link != Link::Ready)
            return false;
        phase = Phase::Stopping;
        turn = {};
    }
    if (!Command(device, 'D', ++sequence, {}, sent))
        return false;
    std::lock_guard guard(lock);
    if (link != Link::Ready)
        return false;
    // A zero echo confirms the command, not physical standstill. Wait for a fresh V.
    awaiting_rest_since = sent;
    latest = {};
    link = Link::Handshake;
    phase = Phase::Idle;
    return true;
}

// Only local time advances a pulse. A delayed task never catches up by
// sending a burst. A new notification can only shorten a pulse.
bool WaitUntil(int64_t deadline) {
    for (;;) {
        {
            std::lock_guard guard(lock);
            if (link != Link::Ready || phase != Phase::Moving)
                return false;
        }
        const auto left = deadline - esp_timer_get_time();
        if (left <= 0)
            return true;
        ulTaskNotifyTake(pdTRUE, std::max<TickType_t>(1, pdMS_TO_TICKS(left / 1000)));
    }
}

void Pulse(cdc_acm_dev_hdl_t device, uint32_t& sequence, Direction direction) {
    int64_t sent;
    const auto target = Wheels(direction);
    if (!Command(device, 'A', ++sequence, {}, sent) ||
        !Command(device, 'M', ++sequence, target, sent))
        return;
    const auto start = sent;
    for (uint32_t n = 1; n < kMaxFrames; ++n) {
        const auto due = start + n * kIntervalUs;
        if (!WaitUntil(due) || !Command(device, 'M', ++sequence, target, sent, due))
            return;
    }
    if (WaitUntil(start + kPulseUs)) {
        std::lock_guard guard(lock);
        if (phase == Phase::Moving)
            diag.Add(esp_timer_get_time(), "点动计时到期");
    }
}

void Poll(cdc_acm_dev_hdl_t device, uint32_t& sequence) {
    // WCH modem lines control reset/download. Keep them deasserted.
    const cdc_acm_line_coding_t coding = {.dwDTERate = 115200, .bDataBits = 8};
    const auto opened = esp_timer_get_time();
    if (cdc_acm_host_line_coding_set(device, &coding) != ESP_OK ||
        cdc_acm_host_set_control_line_state(device, false, false) != ESP_OK) {
        Failed(Failure::Transport, "串口", "配置失败", 0, opened);
        return;
    }
    if (!Exchange(device, "\nP\n", "握手P", 0, "PREVIEW1") ||
        !Exchange(device, "D 1 0 0\n", "握手归零", 1, "ACK 1 0 0"))
        return;

    // Never reuse a query ID on reconnect. Only the zero handshake reuses ID 1.
    // The wired session expires after one second without a valid request.
    // Reserve IDs for V, A, all bounded M frames and D.
    while (SessionActive()) {
        if (sequence > UINT32_MAX - (kMaxFrames + 3)) {
            sequence = 1;
            return;
        }
        char request[12];
        snprintf(request, sizeof(request), "@%08XV\n", static_cast<unsigned>(++sequence));
        Status status{};
        const auto requested = esp_timer_get_time();
        if (!Exchange(device, request, "状态V", sequence))
            return;
        if (!ParseStatus(reply.text, sequence, status)) {
            const bool matching = !strncmp(request, reply.text, 9) && reply.text[9] == ' ';
            Failed(Failure::Invalid, "状态V", matching ? "内容无效" : "序号或帧类型不符", sequence,
                   requested);
            return;
        }
        Direction direction = Direction::None;
        bool stopping;
        {
            std::lock_guard guard(lock);
            if (link == Link::Waiting)
                return;
            status.received_us = reply.received_us;
            latest = status;
            const auto now = esp_timer_get_time();
            ++diag.polls;
            diag.max_poll_ms =
                std::max(diag.max_poll_ms, static_cast<int>((now - requested) / 1000));
            if (new_session) {
                ++diag.sessions;
                diag.Add(now, "有线会话就绪", "", sequence);
                new_session = false;
            }
            if (awaiting_rest_since && status.drive_ready) {
                diag.Add(now, "停车后复核停稳", "", sequence, (now - awaiting_rest_since) / 1000);
                awaiting_rest_since = 0;
            }
            if (!status.drive_ready) {
                if (turn.direction != Direction::None)
                    diag.Add(now, "取消待执行口令", status.block, sequence);
                turn = {};
            }
            link = Link::Ready;
            stopping = phase == Phase::Stopping;
            if (phase == Phase::Queued) {
                // A background poll already in flight when the tool ran cannot
                // authorize motion. Get a new snapshot within the original deadline.
                if (status.drive_ready && now < start_by && requested < queued_at)
                    continue;
                if (status.drive_ready && now - requested < 300000 && now < start_by) {
                    diag.Add(now, "起步复核通过", "", sequence, (now - requested) / 1000);
                    phase = Phase::Arming;
                    direction = pending;
                } else {
                    diag.Add(now, "起步复核拒绝",
                             !status.drive_ready ? status.block
                             : now >= start_by   ? "起步超时"
                                                 : "状态往返超时",
                             sequence, (now - requested) / 1000);
                    phase = Phase::Idle;
                }
            }
        }
        if (direction != Direction::None) {
            Pulse(device, sequence, direction);
            stopping = true;
        }
        if (stopping) {
            if (!StopAndConfirm(device, sequence))
                return;
            continue;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(400));
        {
            std::lock_guard guard(lock);
            stopping = phase == Phase::Stopping;
        }
        if (stopping && !StopAndConfirm(device, sequence))
            return;
    }
}

void HostEvents(void*) {
    for (;;) {
        uint32_t flags;
        if (usb_host_lib_handle_events(portMAX_DELAY, &flags) == ESP_OK &&
            (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)) {
            usb_host_device_free_all();
        }
    }
}

esp_err_t RunHost() {
    const usb_host_config_t host = {.skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL1};
    esp_err_t err = usb_host_install(&host);
    if (err != ESP_OK)
        return err;
    err = cdc_acm_host_install(nullptr);
    if (err != ESP_OK) {
        usb_host_uninstall();
        return err;
    }
    if (xTaskCreate(HostEvents, "xtank_events", 4096, nullptr, 9, nullptr) != pdPASS) {
        cdc_acm_host_uninstall();
        usb_host_uninstall();
        return ESP_ERR_NO_MEM;
    }

    const cdc_acm_host_open_config_t config = {
        .vid = 0x1A86,
        .pid = 0x55D3,
        .interface_idx = 0,
        .dev_addr = CDC_HOST_ANY_DEV_ADDR,
        .connection_timeout_ms = 1000,
        .out_buffer_size = 64,
        .in_buffer_size = 256,
        .event_cb = OnEvent,
        .data_cb = Receive,
    };
    worker = xTaskGetCurrentTaskHandle();
    uint32_t sequence = 1;
    for (;;) {
        cdc_acm_dev_hdl_t device = nullptr;
        reader.Reset();
        SetLink(Link::Waiting);
        if (cdc_acm_host_open(&config, &device) != ESP_OK) {
            {
                std::lock_guard guard(lock);
                ++diag.open_misses;
            }
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        SetLink(Link::Handshake);
        Poll(device, sequence);
        {
            std::lock_guard guard(lock);
            if (link != Link::Waiting) {
                SetLinkLocked(Link::Invalid);
            }
        }
        cdc_acm_host_close(device);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void Worker(void*) {
    // Super Mini has just one port. Leave it in Serial/JTAG mode for a PC boot.
    for (int i = 0; i < 60; ++i) {
        vTaskDelay(pdMS_TO_TICKS(20));
        if (usb_serial_jtag_is_connected()) {
            SetLink(Link::Computer);
            vTaskDelete(nullptr);
            return;
        }
    }
    replies = xQueueCreate(1, sizeof(Line));
    esp_err_t err = replies ? RunHost() : ESP_ERR_NO_MEM;
    if (replies)
        vQueueDelete(replies);
    ESP_LOGE(kTag, "USB unavailable: %s", esp_err_to_name(err));
    SetLink(Link::Failed);
    vTaskDelete(nullptr);
}
}  // namespace

void StartUsb() {
    if (xTaskCreate(Worker, "xtank_status", 6144, nullptr, 5, nullptr) != pdPASS) {
        SetLink(Link::Failed);
    }
}

void VoiceChannel(bool open) {
    std::lock_guard guard(lock);
    CancelLocked(false, open ? "语音会话重开" : "语音会话关闭或断网");
    channel_open = open;
}

void VoiceActivity(bool speaking) {
    std::lock_guard guard(lock);
    const auto now = esp_timer_get_time();
    if (speaking && (phase == Phase::Queued || phase == Phase::Arming || phase == Phase::Moving ||
                     (turn.recognized && now < turn.expires))) {
        diag.Add(now, "再次检测到声音，原时限不变");
    }
    if (ReadyLocked(now))
        turn.Activity(speaking, now);
}

void Transcript(std::string_view text) {
    std::lock_guard guard(lock);
    const auto now = esp_timer_get_time();
    ++diag.transcripts;
    auto command = text;
    for (auto end : {std::string_view("。"), std::string_view("！"), std::string_view("!")}) {
        if (command.ends_with(end)) {
            command.remove_suffix(end.size());
            break;
        }
    }
    if (text.find("停") != std::string_view::npos || text.find("取消") != std::string_view::npos ||
        text.find("别动") != std::string_view::npos ||
        text.find("不要动") != std::string_view::npos || command == "不要" || command == "算了" ||
        command == "不动" || command == "stop" || command == "Stop" || command == "STOP") {
        diag.Add(now, "识别到停车或取消词");
        CancelLocked(false, "语音停车");
        return;
    }
    const auto spoken = SpokenDirection(text);
    if (spoken == Direction::None && HasDirection(text)) {
        diag.Add(now, "方向词所在整句未匹配");
        CancelLocked(false, "指令不明确");
        return;
    }
    if (spoken != Direction::None) {
        ++diag.matches;
        diag.Add(now, "识别", DirectionName(spoken), 0,
                 turn.ended ? (now - turn.ended) / 1000 : -1);
        if (auto block = BlockedLocked(now)) {
            diag.Add(now, "未执行", block);
            CancelLocked(false, "收到其他动作口令");
            return;
        }
    }
    if (auto reason = turn.Transcript(spoken, now); spoken != Direction::None && reason)
        diag.Add(now, "未执行", reason);
}

std::string Jog(std::string_view word, int64_t received_us, bool in_dialog) {
    const auto direction = ParseDirection(word);
    std::lock_guard guard(lock);
    const auto now = esp_timer_get_time();
    ++diag.calls;
    diag.Add(now, "点动工具", DirectionName(direction), 0,
             turn.recognized ? (now - turn.recognized) / 1000 : -1);
    if (!in_dialog) {
        diag.Add(now, "拒绝点动", "对话已结束");
        CancelLocked(true, "对话已结束");
        return "对话已结束，拒绝点动。";
    }
    const char* reason;
    const auto deadline = turn.Consume(direction, received_us, now, reason);
    if (auto block = BlockedLocked(now))
        reason = block;
    if (reason) {
        diag.Add(now, "拒绝点动", reason);
        return std::string("未执行，") + reason + "。请简短说明一次，不要追问或重试。";
    }
    ++diag.accepted;
    diag.Add(now, "受理，等待底盘复核");
    phase = Phase::Queued;
    pending = direction;
    queued_at = now;
    start_by = deadline;
    xTaskNotifyGive(worker);
    return "已提交一次低速点动，尚未确认执行，不能报告已移动，不要重复调用。";
}

void LidPressed(bool down) {
    std::lock_guard guard(lock);
    lid_down = down;
    if (down)
        CancelLocked(false, "顶盖按下");
}

bool Stop() {
    std::lock_guard guard(lock);
    diag.Add(esp_timer_get_time(), "停车工具", link == Link::Ready ? "请求归零" : "连接未就绪");
    CancelLocked(true, "停车工具");
    return link == Link::Ready;
}

std::string GetDiagnostics() {
    Diagnostics snapshot;
    const char* state;
    int64_t now;
    {
        std::lock_guard guard(lock);
        snapshot = diag;
        now = esp_timer_get_time();
        state = link == Link::Failed                 ? "USB主机启动失败"
                : link == Link::Computer             ? "电脑调试模式"
                : link != Link::Ready                ? "底盘未就绪"
                : phase != Phase::Idle               ? "点动或停车处理中"
                : now - latest.received_us >= 650000 ? "状态不新鲜"
                : latest.drive_ready                 ? "底盘已就绪"
                                                     : "底盘不满足起步条件";
    }
    return snapshot.Report(now, state);
}

std::string GetStatus() {
    Link state;
    Status snapshot;
    {
        std::lock_guard guard(lock);
        if (link == Link::Ready && phase != Phase::Idle)
            return phase == Phase::Stopping ? "正在请求停车，尚未确认停稳。"
                                            : "点动处理中，稍后请重新查询。";
        state = link;
        snapshot = latest;
    }
    return Describe(state, snapshot, esp_timer_get_time());
}
}  // namespace xtank
