#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace xtank {

enum class Direction { None, Forward, Reverse, Left, Right };

struct Targets {
    int left;
    int right;
};

constexpr Targets Wheels(Direction direction) {
    switch (direction) {
        case Direction::Forward:
            return {15, 15};
        case Direction::Reverse:
            return {-15, -15};
        case Direction::Left:
            return {-20, 20};
        case Direction::Right:
            return {20, -20};
        default:
            return {0, 0};
    }
}

inline Direction ParseDirection(std::string_view word) {
    if (word == "前进")
        return Direction::Forward;
    if (word == "后退")
        return Direction::Reverse;
    if (word == "左转")
        return Direction::Left;
    if (word == "右转")
        return Direction::Right;
    return Direction::None;
}

// Match the complete utterance, never a keyword embedded in a question, negation or list.
inline Direction SpokenDirection(std::string_view text) {
    auto prefix = [&](std::string_view s) {
        if (!text.starts_with(s))
            return false;
        text.remove_prefix(s.size());
        return true;
    };
    for (auto end : {"。", "！", "!", "."}) {
        if (text.ends_with(end)) {
            text.remove_suffix(std::string_view(end).size());
            break;
        }
    }
    if (!prefix("请让") && !prefix("请"))
        prefix("让");
    if (!prefix("坦克") && !prefix("小坦克") && !prefix("XTank") && !prefix("X坦克"))
        return Direction::None;
    if (!prefix("，") && !prefix(","))
        prefix(" ");
    for (std::string_view suffix : {"一下", "一点"}) {
        if (text.ends_with(suffix)) {
            text.remove_suffix(suffix.size());
            break;
        }
    }
    return ParseDirection(text);
}

inline bool HasDirection(std::string_view text) {
    for (auto word : {"前进", "后退", "左转", "右转"})
        if (text.find(word) != std::string_view::npos)
            return true;
    return false;
}

// Speech activity supplies timing only. Once a complete direction matches,
// background speech cannot revoke it, extend its deadline or create a new jog.
struct VoiceTurn {
    int64_t started = 0;
    int64_t ended = 0;
    int64_t recognized = 0;
    int64_t expires = 0;
    Direction direction = Direction::None;

    void Activity(bool speaking, int64_t now) {
        if (speaking) {
            started = now;
            ended = 0;
        } else if (started && !ended && now > started && now - started <= 4000000) {
            ended = now;
        } else {
            started = ended = 0;
        }
    }

    const char* Transcript(Direction spoken, int64_t now) {
        if (spoken == Direction::None) {
            // An unrelated transcript consumes its own timing, never the pending command.
            started = ended = 0;
            return "整句未匹配";
        }
        const auto start = started;
        const auto end = ended;
        const bool pending = recognized && now < expires;
        *this = {};
        if (pending)
            return "收到重复或冲突口令";
        if (!start || now < start)
            return "没有近期语音记录";
        if (end) {
            if (now < end || now - end > 1500000)
                return "识别超时";
            expires = end + 2500000;
        } else {
            // The recognizer may finalize before the room goes quiet. Still
            // require a recent local onset and a short, non-renewable window.
            if (now - start >= 4000000)
                return "本轮语音已过期";
            expires = std::min(start + 4000000, now + 1500000);
        }
        recognized = now;
        direction = spoken;
        return nullptr;
    }

    int64_t Consume(Direction requested, int64_t received, int64_t now, const char*& reason) {
        reason = nullptr;
        if (requested == Direction::None)
            reason = "方向参数无效";
        else if (!recognized)
            reason = "没有匹配到本轮的完整口令";
        else if (requested != direction)
            reason = "方向与识别不符";
        else if (received < recognized || now < received)
            reason = "工具请求顺序异常";
        else if (now - received >= 300000)
            reason = "工具调度超时";
        else if (now >= expires)
            reason = "口令过期";
        const auto deadline = std::min(expires, received + 350000);
        *this = {};
        return reason ? 0 : deadline;
    }
};

constexpr int64_t kPulseUs = 600000;
constexpr int64_t kIntervalUs = 100000;
constexpr int64_t kAckUs = 80000;
constexpr int64_t kMaxLatenessUs = 20000;
constexpr uint32_t kMaxFrames = kPulseUs / kIntervalUs;
static_assert(kPulseUs % kIntervalUs == 0 && kMaxFrames <= 6);
static_assert(kAckUs + kMaxLatenessUs <= kIntervalUs);
static_assert(kIntervalUs + kMaxLatenessUs + kAckUs < 350000);

}  // namespace xtank
