#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

#include "xtank_motion.h"

namespace xtank {

inline const char* DirectionName(Direction d) {
    switch (d) {
        case Direction::Forward:
            return "前进";
        case Direction::Reverse:
            return "后退";
        case Direction::Left:
            return "左转";
        case Direction::Right:
            return "右转";
        default:
            return "方向未匹配";
    }
}

// Only literal labels and numeric metadata, never transcripts, credentials or raw USB data.
// Writers run under the board lock, without formatting or allocating in callbacks.
struct Diagnostics {
    struct Event {
        uint32_t at_ms;
        const char* stage;
        const char* result;
        uint32_t seq;
        int duration_ms;
    };
    std::array<Event, 24> events{};
    size_t next = 0;
    unsigned transcripts = 0, matches = 0, calls = 0, accepted = 0;
    unsigned sessions = 0, polls = 0, disconnects = 0, errors = 0, timeouts = 0, invalid = 0;
    unsigned open_misses = 0;
    int max_poll_ms = 0;
    Event last_usb_error{};

    void Add(int64_t now, const char* stage, const char* result = "", uint32_t seq = 0,
             int duration_ms = -1) {
        events[next] = {static_cast<uint32_t>(now / 1000), stage, result, seq, duration_ms};
        next = (next + 1) % events.size();
    }

    enum class Failure { Unplug, Transport, Timeout, Invalid };
    void FailureAt(int64_t now, Failure kind, const char* stage, const char* result,
                   uint32_t seq = 0, int duration_ms = -1) {
        switch (kind) {
            case Failure::Unplug:
                ++disconnects;
                break;
            case Failure::Transport:
                ++errors;
                break;
            case Failure::Timeout:
                ++timeouts;
                break;
            case Failure::Invalid:
                ++invalid;
                break;
        }
        Add(now, stage, result, seq, duration_ms);
        last_usb_error = events[(next + events.size() - 1) % events.size()];
    }

    std::string Report(int64_t now, const char* state) const {
        char buf[384];
        snprintf(
            buf, sizeof(buf),
            "开机%lldms，%s。收到识别文本%u次，匹配方向%u次，点动工具进入%u次，受理%u次。"
            "有线会话%u次，未打开串口桥%u次，状态有效%u次，最慢%dms，USB断开%u次，传输异常%u次，"
            "超时%u次，回执无效%u次。",
            static_cast<long long>(now / 1000), state, transcripts, matches, calls, accepted,
            sessions, open_misses, polls, max_poll_ms, disconnects, errors, timeouts, invalid);
        std::string out(buf);
        auto append = [&](const Event& e) {
            snprintf(buf, sizeof(buf), "\n%ums %s%s", static_cast<unsigned>(e.at_ms), e.stage,
                     e.result);
            out += buf;
            if (e.seq)
                out += " #" + std::to_string(e.seq);
            if (e.duration_ms >= 0)
                out += " " + std::to_string(e.duration_ms) + "ms";
        };
        if (last_usb_error.stage) {
            out += "最近通信异常";
            append(last_usb_error);
        }
        out += "\n最近事件（受理和回执均不能证明履带已转动）";
        for (size_t i = 0; i < events.size(); ++i) {
            const auto& e = events[(next + i) % events.size()];
            if (e.stage)
                append(e);
        }
        return out;
    }
};
}  // namespace xtank
