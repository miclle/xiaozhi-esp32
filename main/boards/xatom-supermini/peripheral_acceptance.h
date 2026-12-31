#pragma once

// Dedicated read-only bench build. Single USB writer; the reporter only reads counters.
#include <atomic>
#include <cstdio>
#include "peripheral/readonly_tools.h"

namespace acceptance {
using peripheral::Discovery;
struct Metric {
    std::atomic<unsigned> count{0}, maximum{0};
    void Add(unsigned elapsed) {
        if (elapsed > maximum)
            maximum = elapsed;
        ++count;
    }
};
inline Metric all, ping, readings, full;
inline std::atomic<unsigned> lines{0}, sent{0}, checks{0}, linked{0}, dropped{0};
inline std::atomic<unsigned> paused{0}, ack{0}, stale{0}, expired{0}, resumed{0}, interrupted{0};
inline std::atomic<unsigned> check_frames{0}, open_ms{0}, ready_ms{0};

inline void Received(Discovery::Timing before, const Discovery& core, uint64_t now) {
    if (!core.Connected())
        return;
    const auto after = core.RequestTiming();
    if (before.pending && !after.pending) {
        const unsigned elapsed = now - before.sent;
        all.Add(elapsed);
        if (before.status)
            (before.compact ? readings : full).Add(elapsed);
    }
    if (before.ping && !after.ping)
        ping.Add(now - before.ping_sent);
}

// No injected frames. After a second successful discovery, let the normal
// heartbeat deadline elapse with no outstanding requests, once per boot.
struct SessionProbe {
    uint64_t opened;
    uint64_t ready = 0;
    bool silent = false;

    bool Hold(Discovery& core, uint64_t now) {
        if (!core.Ready())
            return false;
        if (!ready) {
            ready = now;
            open_ms = opened;
            ready_ms = now;
            ++linked;
            if (expired && !resumed)
                resumed = now;
        }
        if (!silent) {
            const auto timing = core.RequestTiming();
            if (linked < 2 || paused || now >= 1800000 || now - ready < 3500 || timing.ping ||
                !core.Readings(now) || !core.Alive(now))
                return false;
            silent = true;
            ack = timing.last_ack;
            paused = now;
        }
        if (!core.Readings(now) && !stale)
            stale = now;
        // At expiry call the normal Poll(), which clears the client before sending.
        return core.Alive(now);
    }
    void End(bool link_lost, uint64_t now) {
        if (ready)
            ++dropped;
        if (silent) {
            if (link_lost)
                interrupted = now;
            else
                expired = now;
        }
    }
};

inline void Details(char* buf, size_t capacity) {
    int n = snprintf(
        buf, capacity,
        R"("probe":{"lines":%u,"sent":%u,"checks":%u,"checkFrames":%u,"linked":%u,"dropped":%u,"open":%u,"ready":%u,"paused":%u,"ack":%u,"stale":%u,"expired":%u,"resumed":%u,"interrupted":%u,"replies":%u,"maxMs":%u,"pings":%u,"pingMs":%u,"brief":%u,"briefMs":%u,"full":%u,"fullMs":%u},)",
        lines.load(), sent.load(), checks.load(), check_frames.load(), linked.load(),
        dropped.load(), open_ms.load(), ready_ms.load(), paused.load(), ack.load(), stale.load(),
        expired.load(), resumed.load(), interrupted.load(), all.count.load(), all.maximum.load(),
        ping.count.load(), ping.maximum.load(), readings.count.load(), readings.maximum.load(),
        full.count.load(), full.maximum.load());
    if (n < 0 || static_cast<size_t>(n) >= capacity)
        buf[0] = 0;
}
}  // namespace acceptance
