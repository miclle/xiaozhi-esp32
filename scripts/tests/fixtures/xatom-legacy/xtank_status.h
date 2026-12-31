#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "cJSON.h"

namespace xtank {

// Match the chassis panel's maximum reply, including the sequence and terminator.
struct Line {
    char text[1792];
    int64_t received_us;
};

class LineReader {
public:
    // The bridge mixes boot logs with replies. Drop a damaged line through its newline.
    Line* Feed(uint8_t byte) {
        if (byte == '\n') {
            line_.text[used_] = '\0';
            bool accept =
                !discard_ &&
                (line_.text[0] == '@' || !strcmp(line_.text, "PREVIEW1") ||
                 (!strncmp(line_.text, "ACK ", 4) &&
                  (strncmp(line_.text, "ACK 1 ", 6) || !strcmp(line_.text, "ACK 1 0 0"))) ||
                 !strcmp(line_.text, "STOPPED"));
            Reset();
            return accept ? &line_ : nullptr;
        }
        if (cr_ || byte == '\r') {
            discard_ |= cr_;
            cr_ = true;
        } else if (byte < 32 || byte == 127 || used_ + 1 >= sizeof(line_.text)) {
            discard_ = true;
        } else {
            line_.text[used_++] = static_cast<char>(byte);
        }
        return nullptr;
    }

    void Reset() {
        used_ = 0;
        discard_ = cr_ = false;
    }

private:
    Line line_{};
    size_t used_ = 0;
    bool discard_ = false;
    bool cr_ = false;
};

struct Status {
    int left;
    int right;
    bool stopped;
    bool fault;
    bool heading_ready;
    int64_t received_us;
    bool drive_ready = false;
    const char* block = "无有效底盘状态";
};

// Limit parser recursion on the USB task stack. Ignore brackets in quoted strings.
inline bool BoundedJson(const char* p) {
    int depth = 0;
    bool quoted = false;
    for (; *p; ++p) {
        if (quoted && *p == '\\' && p[1]) {
            ++p;
        } else if (*p == '"') {
            quoted = !quoted;
        } else if (!quoted && (*p == '{' || *p == '[')) {
            if (++depth > 8)
                return false;
        } else if (!quoted && (*p == '}' || *p == ']')) {
            if (--depth < 0)
                return false;
        }
    }
    return !quoted && depth == 0;
}

inline bool ParseStatus(const char* reply, uint32_t sequence, Status& out) {
    char prefix[11];
    snprintf(prefix, sizeof(prefix), "@%08X ", static_cast<unsigned>(sequence));
    if (strncmp(reply, prefix, 10) != 0 || !BoundedJson(reply + 10))
        return false;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(
        cJSON_ParseWithOpts(reply + 10, nullptr, true), cJSON_Delete);
    if (!cJSON_IsObject(root.get()))
        return false;
    auto field = cJSON_GetObjectItemCaseSensitive;
    auto target = [](const cJSON* n) {
        return cJSON_IsNumber(n) && n->valuedouble == n->valueint && n->valueint >= -100 &&
               n->valueint <= 100;
    };
    const auto* owner = cJSON_GetStringValue(field(root.get(), "owner"));
    const auto* left = field(root.get(), "left");
    const auto* right = field(root.get(), "right");
    const auto* wheels = field(root.get(), "wheels");
    const auto* stopped = field(wheels, "stopped");
    const auto* fault = field(wheels, "fault");
    const auto* heading = field(wheels, "headingReady");
    if (!cJSON_IsTrue(field(root.get(), "attached")) || !owner || strcmp(owner, "wired") ||
        !target(left) || !target(right) || !cJSON_IsObject(wheels) || !cJSON_IsBool(stopped) ||
        !cJSON_IsBool(fault) || !cJSON_IsBool(heading))
        return false;
    // Do not expose the full V reply (network settings, card IDs, etc.) to the model.
    out = {left->valueint,        right->valueint,         !!cJSON_IsTrue(stopped),
           !!cJSON_IsTrue(fault), !!cJSON_IsTrue(heading), 0};
    // Older panels can still report status but cannot authorize a pulse without
    // fresh closed-loop, tracked-chassis and zero-output evidence.
    const auto* mode = cJSON_GetStringValue(field(wheels, "mode"));
    const auto* chassis = cJSON_GetStringValue(field(field(root.get(), "settings"), "chassis"));
    const auto* duty = field(wheels, "duty");
    const auto zero = [](const cJSON* n) { return cJSON_IsNumber(n) && n->valuedouble == 0; };
    if (out.fault)
        out.block = "轮速故障";
    else if (!out.stopped || out.left || out.right)
        out.block = "未停稳或目标非零";
    else if (!cJSON_IsTrue(field(root.get(), "liveMotors")))
        out.block = "实车驱动未开启";
    else if (!mode || strcmp(mode, "closed"))
        out.block = "非闭环模式";
    else if (!chassis || strcmp(chassis, "tracked"))
        out.block = "非履带底盘";
    else if (!cJSON_IsArray(duty) || cJSON_GetArraySize(duty) != 2 ||
             !zero(cJSON_GetArrayItem(duty, 0)) || !zero(cJSON_GetArrayItem(duty, 1)))
        out.block = "输出非零或未知";
    else {
        out.drive_ready = true;
        out.block = nullptr;
    }
    return true;
}

enum class Link { Starting, Computer, Failed, Waiting, Handshake, Ready, Invalid };

inline std::string Describe(Link link, const Status& status, int64_t now) {
    switch (link) {
        case Link::Starting:
            return "正在检测 XTank 连接，底盘状态未知。";
        case Link::Computer:
            return "USB 口处于电脑调试模式，无法查询底盘。";
        case Link::Failed:
            return "USB 主机初始化失败，底盘状态未知。";
        case Link::Waiting:
            return "未连接到支持的 XTank 底盘，车辆状态未知。";
        case Link::Handshake:
            return "检测到 USB 串口桥，正在确认 XTank 底盘。";
        case Link::Invalid:
            return "底盘未返回有效状态，请检查连接后重试。";
        case Link::Ready:
            break;
    }
    const auto age = now - status.received_us;
    if (age < 0 || age >= 1000000)
        return "底盘状态已过期，无法确认当前车况。";
    char result[320];
    snprintf(result, sizeof(result),
             "XTank 底盘已连接。%ld 毫秒前的回执显示，左右履带速度目标分别为 %d%% 和 %d%%，"
             "编码器%s，轮速控制%s，航向辅助%s。",
             static_cast<long>(age / 1000), status.left, status.right,
             status.stopped ? "确认停稳" : "未确认停稳", status.fault ? "有故障" : "未报告故障",
             status.heading_ready ? "已就绪" : "未就绪");
    return result;
}

}  // namespace xtank
