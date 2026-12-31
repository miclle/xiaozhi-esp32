#pragma once
#include <array>
#include <memory>
#include <string>
#include "xp_json.h"

namespace peripheral {
// Single-owner, non-blocking read-only endpoint. The caller owns the clock,
// supplies unique increasing connection numbers, and drains frames outside Feed.
class Discovery {
public:
    explicit Discovery(uint32_t drift_ppm) : drift_ppm_(drift_ppm) {}
    bool Start(uint64_t connection, uint64_t now);
    void Disconnect();
    void Poll(uint64_t now, xp_write write, void* ctx);
    void Feed(const uint8_t* bytes, size_t length, uint64_t now);
    bool Refresh();
    bool RefreshStatus();
    // Only the read-only tool view may use the negotiated projection.
    bool RefreshReadings(bool sync);
    // Readers may use the previous snapshot during refresh, subject to its original deadlines.
    bool Published() const { return status_ != nullptr; }
    uint64_t Connection() const { return connection_; }
    bool Ready() const { return step_ == Step::Ready; }
    bool Connected() const { return step_ != Step::Off; }
    bool Alive(uint64_t now) const {
        return Connected() && now >= now_ && now - last_ack_ < link_timeout_;
    }
    // Read under the same lock as Feed. No connection identifiers or payloads.
    struct Timing {
        bool pending, ping, status, compact;
        uint64_t sent, ping_sent, last_ack;
    };
    Timing RequestTiming() const {
        return {pending_ != 0, ping_id_ != 0, step_ == Step::Status, request_readings_, sent_,
                last_ping_,    last_ack_};
    }
    const cJSON* Info() const { return Published() ? info_.get() : nullptr; }
    const cJSON* Capabilities() const { return Published() ? caps_.get() : nullptr; }
    const cJSON* Faults() const { return Published() ? faults_.get() : nullptr; }
    // A projection has no ownership, safety or control fields.
    const cJSON* Status(uint64_t now) const;
    const cJSON* Readings(uint64_t now) const;
    const cJSON* Reading(const char* name, uint64_t now) const;

private:
    enum class Step { Off, Negotiate, Info, Page, Sync, Faults, Status, Ready };
    struct Delete {
        void operator()(cJSON* p) const { cJSON_Delete(p); }
    };
    using Object = std::unique_ptr<cJSON, Delete>;
    void Receive(xp_key key, const uint8_t* data, size_t length);
    bool Advance(Object result);
    bool Merge(cJSON* result);
    bool Matches(const cJSON* result) const;
    bool CheckTime(uint64_t now);
    bool Fresh(const cJSON* stamp, const cJSON* limit, uint64_t now) const;

    xp_decoder decoder_{};
    Step step_ = Step::Off;
    bool supports_readings_ = false, request_readings_ = false, projected_ = false;
    Object info_, caps_, status_, faults_;
    std::array<std::string, 16> cursors_{};
    unsigned pages_ = 0;
    uint32_t drift_ppm_, serial_ = 0, pending_ = 0, ping_id_ = 0;
    uint64_t connection_ = 0, now_ = 0, sent_ = 0, ping_interval_ = 0, link_timeout_ = 0;
    uint64_t last_ping_ = 0, last_ack_ = 0, synced_ = 0, upper_ = 0;
};
}  // namespace peripheral
