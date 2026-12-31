#include "control_client.h"

#include <algorithm>
#include <limits>

namespace peripheral {
namespace {
// Bound arithmetic before converting time differences to signed offsets.
constexpr uint64_t kTimeLimit = uint64_t{1} << 60;
constexpr uint32_t kMax = std::numeric_limits<uint32_t>::max();
}  // namespace

void ControlClient::Disconnect() {
    const auto generation = generation_;
    const auto epoch = epoch_;
    *this = ControlClient{};
    generation_ = generation;
    epoch_ = epoch;
}

bool ControlClient::Connect(ControlPeer peer, ControlBudget b) {
    Disconnect();
    if (peer.generation <= generation_ || !peer.device || !peer.boot || !b.max_age ||
        !b.start_roundtrip || !b.query_roundtrip || !b.stop_reserve ||
        uint64_t{b.start_roundtrip} + b.query_roundtrip + b.stop_reserve >= b.interval ||
        b.interval >= b.timeout)
        return false;
    generation_ = peer.generation;
    peer_ = peer;
    budget_ = b;
    state_ = State::Idle;
    return true;
}

ControlMessage ControlClient::Message(Intent kind) {
    ControlMessage m{};
    m.kind = kind;
    m.peer = peer_;
    m.epoch = epoch_;
    m.remote = remote_;
    m.session = session_;
    if (kind == Intent::Acquire || kind == Intent::CancelRequest)
        m.request = request_;
    else
        m.seq = ++seq_;
    if (kind == Intent::Sample || kind == Intent::Query || kind == Intent::End)
        m.id = id_;
    if (kind == Intent::Sample)
        m.order = ++order_;
    if (kind == Intent::Stop) {
        m.request = ++stop_;
        m.held = held_;
    }
    return m;
}

bool ControlClient::Matches(const ControlMessage& m) const {
    return m.epoch == epoch_ && m.remote == remote_ && m.peer.generation == generation_ &&
           m.peer.device == peer_.device && m.peer.boot == peer_.boot &&
           m.peer.revision == peer_.revision;
}

ControlMessage ControlClient::Acquire(uint64_t epoch, bool remote) {
    if (state_ != State::Idle || epoch <= epoch_ || request_ == kMax || stop_ == kMax ||
        order_ == kMax)
        return {};
    remote_ = remote;
    epoch_ = epoch;
    ++request_;
    state_ = State::Pending;
    return Message(Intent::Acquire);
}

ControlMessage ControlClient::RetryAfterStop(const ControlMessage& rejected, bool stationary) {
    if (!stationary || state_ != State::Pending || !Matches(rejected) ||
        rejected.kind != Intent::Acquire || rejected.request != request_ || request_ == kMax)
        return {};
    ++request_;
    return Message(Intent::Acquire);
}

bool ControlClient::Grant(const ControlMessage& m, uint64_t session) {
    if (state_ != State::Pending || !Matches(m) || m.kind != Intent::Acquire ||
        m.request != request_ || !session)
        return false;
    session_ = session;
    state_ = State::Granted;
    return true;
}

bool ControlClient::Convert(Input i, const ControlClock& c, uint64_t now,
                            ControlMessage& out) const {
    if (now >= kTimeLimit || c.sent > c.received || c.received > now || c.device_rx > c.device_tx ||
        c.device_tx >= kTimeLimit || i.sampled > now)
        return false;
    const int64_t lo = int64_t(c.device_tx) - int64_t(c.received);
    const int64_t hi = int64_t(c.device_rx) - int64_t(c.sent);
    if (hi < lo)
        return false;
    const int64_t sample = int64_t(i.sampled) + lo + (hi - lo) / 2;
    const uint64_t error = uint64_t((hi - lo + 1) / 2) + c.drift_ms + i.error;
    if (sample < 0 || now - i.sampled + error >= budget_.max_age)
        return false;
    out.input = i.number;
    out.sampled = sample;
    out.error = error;
    return true;
}

ControlMessage ControlClient::Neutral(Input zero, const ControlClock& clock, uint64_t now) {
    if (state_ != State::Granted || zero.epoch != epoch_ || zero.number <= boundary_ ||
        seq_ >= kMax - 3 || stop_ == kMax)
        return {};
    auto m = Message(Intent::Neutral);
    if (!Convert(zero, clock, now, m))
        return {};
    last_sample_ = m.sampled;
    boundary_ = zero.number;
    state_ = State::Centering;
    return m;
}

bool ControlClient::Queue(Input sample) {
    if ((state_ != State::Ready && state_ != State::Running) || sample.epoch != epoch_ ||
        sample.number <= boundary_ || sample.sampled < queued_.sampled)
        return false;
    boundary_ = sample.number;
    queued_ = sample;
    return true;
}

ControlMessage ControlClient::Poll(uint64_t now, const ControlClock& clock) {
    if (state_ == State::Starting || state_ == State::Checking || state_ == State::Running ||
        state_ == State::Updating) {
        if (now >= deadline_ || deadline_ - now <= budget_.stop_reserve)
            return Stop(epoch_, boundary_);
        if (state_ == State::Starting && now >= query_at_) {
            if (deadline_ - now <= uint64_t{budget_.query_roundtrip} + budget_.stop_reserve)
                return Stop(epoch_, boundary_);
            deadline_ = std::min(deadline_, now + budget_.query_roundtrip + budget_.stop_reserve);
            state_ = State::Checking;
            return Message(Intent::Query);
        }
    }
    if (!queued_.number)
        return {};
    const Input sample = queued_;
    queued_ = {};
    const bool start = state_ == State::Ready;
    if (seq_ >= kMax - 3 || order_ == kMax || (start && id_ == kMax))
        return Stop(epoch_, boundary_);

    ControlMessage converted{};
    if (!Convert(sample, clock, now, converted) || converted.sampled <= last_sample_)
        return Stop(epoch_, boundary_);
    const uint64_t cutoff = std::min(sample.sampled + budget_.max_age - converted.error,
                                     sample.sampled + budget_.interval);
    const uint64_t reserve = uint64_t{budget_.start_roundtrip} + budget_.stop_reserve +
                             (start ? budget_.query_roundtrip : 0);
    if (now + reserve >= cutoff || (!start && now + reserve >= deadline_))
        return Stop(epoch_, boundary_);
    if (start) {
        ++id_;
        query_at_ = now + budget_.start_roundtrip;
        deadline_ = std::min(cutoff, now + budget_.timeout);
        state_ = State::Starting;
    } else {
        deadline_ = std::min(deadline_, cutoff);
        state_ = State::Updating;
    }
    // Never start the loss clock at receipt of the acknowledgement.
    confirmed_until_ = sample.sampled + budget_.timeout - converted.error;
    last_sample_ = converted.sampled;
    auto m = Message(Intent::Sample);
    m.sampled = converted.sampled;
    m.error = converted.error;
    m.input = sample.number;
    return m;
}

bool ControlClient::Confirm(const ControlMessage& m, uint64_t now) {
    if (!Matches(m) || m.session != session_ || m.seq != seq_)
        return false;
    if (m.kind == Intent::Neutral && state_ == State::Centering) {
        state_ = State::Ready;
        return true;
    }
    if (m.kind == Intent::Stop && state_ == State::Blocked && m.request == stop_ &&
        m.held == held_) {
        state_ = State::Stopped;
        return true;
    }
    if (m.id != id_ || now >= deadline_ || deadline_ - now <= budget_.stop_reserve)
        return false;
    if ((m.kind == Intent::Sample && (state_ == State::Starting || state_ == State::Updating)) ||
        (m.kind == Intent::Query && state_ == State::Checking)) {
        deadline_ = confirmed_until_;
        state_ = State::Running;
        return true;
    }
    return false;
}

ControlMessage ControlClient::End(uint64_t epoch, uint64_t boundary) {
    if (epoch != epoch_ || boundary <= boundary_)
        return {};
    queued_ = {};
    boundary_ = boundary;
    if (state_ != State::Starting && state_ != State::Checking && state_ != State::Running &&
        state_ != State::Updating)
        return {};
    if (seq_ >= kMax - 2)
        return Stop(epoch, boundary);
    state_ = State::Ending;
    return Message(Intent::End);
}

ControlMessage ControlClient::ReleaseStop(uint64_t epoch, uint32_t request, uint64_t boundary) {
    if (!held_ || released_ || epoch != epoch_ || request != stop_ || boundary <= boundary_)
        return {};
    boundary_ = boundary;
    released_ = true;
    ControlMessage m{};
    m.kind = Intent::ReleaseStop;
    m.peer = peer_;
    m.epoch = epoch_;
    m.remote = remote_;
    m.request = stop_;
    return m;
}

ControlMessage ControlClient::Stop(uint64_t epoch, uint64_t boundary, bool held) {
    if (!session_ || held_ || epoch != epoch_ || state_ == State::Blocked ||
        state_ == State::Leaving || stop_ == kMax || seq_ >= kMax - 1)
        return {};
    queued_ = {};
    boundary_ = std::max(boundary, boundary_);
    held_ = held;
    state_ = State::Blocked;
    return Message(Intent::Stop);
}

ControlMessage ControlClient::RemoteLost(uint64_t epoch) {
    return remote_ ? Abandon(epoch) : ControlMessage{};
}

ControlMessage ControlClient::Abandon(uint64_t epoch) {
    if (epoch != epoch_ || state_ == State::Off || state_ == State::Idle ||
        state_ == State::Leaving)
        return {};
    auto message = Message(session_ ? Intent::Release : Intent::CancelRequest);
    queued_ = {};
    state_ = State::Leaving;
    return message;
}

bool ControlClient::VerifySafe(const ControlMessage& m, bool safe) {
    if (!safe || !Matches(m) || m.session != session_ || (held_ && !released_))
        return false;
    if (state_ == State::Ending && m.kind == Intent::End && m.id == id_ && m.seq == seq_) {
        state_ = State::Ready;
        return true;
    }
    if (state_ == State::Stopped && m.kind == Intent::Stop && m.request == stop_ && m.seq == seq_ &&
        m.held == held_) {
        held_ = released_ = false;
        state_ = State::Granted;
        return true;
    }
    if (state_ != State::Leaving)
        return false;
    if (session_ ? (m.kind != Intent::Release || m.seq != seq_)
                 : (m.kind != Intent::CancelRequest || m.request != request_))
        return false;
    held_ = released_ = false;
    session_ = boundary_ = last_sample_ = 0;
    seq_ = id_ = 0;
    state_ = State::Idle;
    return true;
}
}  // namespace peripheral
