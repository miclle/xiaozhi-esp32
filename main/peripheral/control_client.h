#pragma once

#include <cstdint>

namespace peripheral {

// Host-only scheduling core. Discovery supplies a new local generation for
// every change of device, boot or capability set. No wire or tool bindings.
struct ControlPeer {
    uint64_t generation, device, boot, revision;
};

struct ControlClock {
    uint64_t sent, received, device_rx, device_tx;
    uint32_t drift_ms;  // Current upper bound, including drift since sync.
};

struct ControlBudget {
    uint32_t max_age, interval, timeout, start_roundtrip, query_roundtrip, stop_reserve;
};

struct Input {
    uint64_t epoch, number, sampled;
    uint32_t error;
};

enum class Intent {
    None,
    Acquire,
    CancelRequest,
    Neutral,
    Sample,
    Query,
    End,
    Stop,
    ReleaseStop,
    Release
};

struct ControlMessage {
    Intent kind{};
    ControlPeer peer{};
    uint64_t epoch{}, session{}, sampled{}, input{};
    uint32_t request{}, id{}, seq{}, order{}, error{};
    bool remote{}, held{};
};

class ControlClient {
public:
    // All times in ms. Pass a fresh, increasing local task epoch even for
    // local control. Match retained payloads using the returned input number.
    void Disconnect();
    bool Connect(ControlPeer peer, ControlBudget budget);
    ControlMessage Acquire(uint64_t epoch, bool remote);
    // A NOT_STOPPED reply never becomes a grant. Only the original task
    // may retry after the caller has verified a new stationary observation.
    ControlMessage RetryAfterStop(const ControlMessage& rejected, bool stationary);
    bool Grant(const ControlMessage& request, uint64_t session);
    ControlMessage Neutral(Input zero, const ControlClock& clock, uint64_t now);
    bool Queue(Input sample);
    ControlMessage Poll(uint64_t now, const ControlClock& clock);
    bool Confirm(const ControlMessage& reply, uint64_t now);
    ControlMessage End(uint64_t epoch, uint64_t boundary);
    ControlMessage Stop(uint64_t epoch, uint64_t boundary, bool held = false);
    ControlMessage ReleaseStop(uint64_t epoch, uint32_t request, uint64_t boundary);
    ControlMessage Abandon(uint64_t epoch);
    // A stop receipt alone cannot re-arm control. Supply the subsequent
    // full, fresh safety check correlated with this exact stop or release.
    bool VerifySafe(const ControlMessage& operation, bool safe);
    ControlMessage RemoteLost(uint64_t epoch);

private:
    enum class State {
        Off,
        Idle,
        Pending,
        Granted,
        Centering,
        Ready,
        Starting,
        Checking,
        Running,
        Updating,
        Ending,
        Blocked,
        Stopped,
        Leaving
    };
    State state_ = State::Off;
    ControlPeer peer_{};
    ControlBudget budget_{};
    Input queued_{};
    uint64_t generation_ = 0, epoch_ = 0, session_ = 0, boundary_ = 0;
    uint64_t confirmed_until_ = 0, deadline_ = 0, query_at_ = 0, last_sample_ = 0;
    uint32_t request_ = 0, seq_ = 0, id_ = 0, order_ = 0, stop_ = 0;
    bool remote_ = false, held_ = false, released_ = false;

    bool Matches(const ControlMessage& m) const;
    ControlMessage Message(Intent kind);
    bool Convert(Input input, const ControlClock& clock, uint64_t now, ControlMessage& out) const;
};
}  // namespace peripheral
