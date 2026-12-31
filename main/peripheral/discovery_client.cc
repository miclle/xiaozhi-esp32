#include "discovery_client.h"

#include <cstring>
#include <utility>

namespace peripheral {
namespace {
constexpr uint64_t kTimeMax = 9999999999999ULL;
const cJSON* Get(const cJSON* obj, const char* name) {
    return cJSON_GetObjectItemCaseSensitive(obj, name);
}
bool Is(const cJSON* v, const char* literal) {
    return cJSON_IsString(v) && !strcmp(v->valuestring, literal);
}
bool Positive(const cJSON* v) { return xp_uint(v, UINT32_MAX) && v->valuedouble > 0; }
bool Strings(const cJSON* a) {
    if (!cJSON_IsArray(a))
        return false;
    for (auto p = a->child; p; p = p->next)
        if (!xp_string(p))
            return false;
    return true;
}
bool ReadingMatches(const cJSON* value, const cJSON* def) {
    auto type = Get(def, "type");
    if (Is(type, "boolean"))
        return cJSON_IsBool(value);
    if (Is(type, "integer"))
        return cJSON_IsNumber(value) && value->valuedouble == value->valueint;
    if (Is(type, "uint32"))
        return xp_uint(value, UINT32_MAX);
    if (Is(type, "timestamp"))
        return xp_uint(value, kTimeMax);
    if (Is(type, "number"))
        return cJSON_IsNumber(value);
    if (Is(type, "string")) {
        auto max = Get(def, "maxBytes");
        return cJSON_IsString(value) && xp_uint(max, 1024) &&
               strlen(value->valuestring) <= max->valuedouble;
    }
    if (Is(type, "object")) {
        auto fields = Get(def, "fields");
        if (!cJSON_IsObject(value) || !cJSON_IsObject(fields) || cJSON_GetArraySize(fields) > 32)
            return false;
        for (auto v = value->child; v; v = v->next) {
            auto field = Get(fields, v->string);
            if (!field || (!(cJSON_IsNull(v) && cJSON_IsTrue(Get(field, "nullable"))) &&
                           !ReadingMatches(v, field)))
                return false;
        }
        for (auto f = fields->child; f; f = f->next)
            if (!cJSON_IsFalse(Get(f, "required")) && !Get(value, f->string))
                return false;
        return true;
    }
    if (Is(type, "array")) {
        auto max = Get(def, "maxItems");
        if (!cJSON_IsArray(value) || !xp_uint(max, 32) ||
            cJSON_GetArraySize(value) > max->valuedouble)
            return false;
        for (auto child = value->child; child; child = child->next)
            if (!ReadingMatches(child, Get(def, "items")))
                return false;
        return true;
    }
    return false;
}
}  // namespace

void Discovery::Disconnect() {
    step_ = Step::Off;
    supports_readings_ = request_readings_ = projected_ = false;
    info_.reset();
    caps_.reset();
    status_.reset();
    faults_.reset();
    pages_ = 0;
    cursors_ = {};
    serial_ = pending_ = ping_id_ = 0;
    link_timeout_ = 0;
}

bool Discovery::Start(uint64_t connection, uint64_t now) {
    Disconnect();
    if (connection <= connection_ || now > kTimeMax)
        return false;
    connection_ = connection;
    now_ = now;
    memset(&decoder_, 0, sizeof(decoder_));
    step_ = Step::Negotiate;
    return true;
}

bool Discovery::Refresh() {
    if (!Ready())
        return false;
    request_readings_ = false;
    step_ = Step::Sync;
    return true;
}

bool Discovery::RefreshStatus() {
    if (!Ready())
        return false;
    request_readings_ = false;
    step_ = Step::Status;
    return true;
}

bool Discovery::RefreshReadings(bool sync) {
    if (!Ready())
        return false;
    request_readings_ = supports_readings_;
    step_ = sync ? Step::Sync : Step::Status;
    return true;
}

bool Discovery::CheckTime(uint64_t now) {
    if (now < now_ || now > kTimeMax || (link_timeout_ && now - last_ack_ >= link_timeout_) ||
        (pending_ && now - sent_ >= 1000))
        Disconnect();
    now_ = now;
    return Connected();
}

void Discovery::Poll(uint64_t now, xp_write write, void* ctx) {
    if (!CheckTime(now))
        return;
    bool ping = link_timeout_ && now - last_ping_ >= ping_interval_;
    if (!ping && (pending_ || Ready()))
        return;
    if (serial_ == UINT32_MAX)
        return Disconnect();
    const uint32_t id = ++serial_;
    std::string request;
    if (ping) {
        request = R"({"method":"device.ping"})";
        ping_id_ = id;
        last_ping_ = now;
    } else {
        pending_ = id;
        sent_ = now;
        switch (step_) {
            case Step::Negotiate:
                request = R"({"method":"device.negotiate","params":{"versions":[1]}})";
                break;
            case Step::Info:
                request = R"({"method":"device.getInfo"})";
                break;
            case Step::Page: {
                Object root(cJSON_CreateObject());
                if (!root ||
                    !cJSON_AddStringToObject(root.get(), "method", "device.getCapabilities"))
                    return Disconnect();
                if (pages_) {
                    auto params = cJSON_AddObjectToObject(root.get(), "params");
                    if (!params ||
                        !cJSON_AddStringToObject(params, "cursor", cursors_[pages_ - 1].c_str()))
                        return Disconnect();
                }
                char* text = cJSON_PrintUnformatted(root.get());
                if (!text)
                    return Disconnect();
                request = text;
                cJSON_free(text);
                break;
            }
            case Step::Sync:
                request = R"({"method":"device.syncTime"})";
                break;
            case Step::Faults:
                request = R"({"method":"device.getFaults"})";
                break;
            case Step::Status:
                request = request_readings_ ? R"({"method":"device.getReadings"})"
                                            : R"({"method":"device.getStatus"})";
                break;
            default:
                return;
        }
    }
    if (!xp_send({connection_, id, XP_REQUEST}, request.data(), request.size(), write, ctx))
        Disconnect();
}

void Discovery::Feed(const uint8_t* bytes, size_t length, uint64_t now) {
    if (!CheckTime(now))
        return;
    xp_feed(
        &decoder_, bytes, length, now,
        [](void* self, xp_key key, const uint8_t* data, size_t size) {
            static_cast<Discovery*>(self)->Receive(key, data, size);
        },
        this);
}

bool Discovery::Matches(const cJSON* result) const {
    auto boot = Get(result, "bootId"), rev = Get(result, "capRevision");
    return info_ && Positive(boot) && xp_uint(rev, UINT32_MAX) &&
           boot->valuedouble == Get(info_.get(), "bootId")->valuedouble &&
           rev->valuedouble == Get(info_.get(), "capRevision")->valuedouble;
}

void Discovery::Receive(xp_key key, const uint8_t* data, size_t length) {
    if (!Connected() || key.connection != connection_)
        return;
    if (key.type == XP_EVENT) {
        Object event(xp_object(data, length));
        if (Is(Get(event.get(), "event"), "capabilities.changed"))
            Disconnect();
        return;
    }
    if (key.type != XP_REPLY || (key.id != pending_ && key.id != ping_id_))
        return;
    if (key.id == pending_ && step_ == Step::Status && request_readings_ && length > XP_FRAGMENT)
        return Disconnect();
    Object root(xp_object(data, length));
    if (!Is(Get(root.get(), "state"), "completed"))
        return Disconnect();
    Object result(cJSON_DetachItemFromObjectCaseSensitive(root.get(), "result"));
    if (!cJSON_IsObject(result.get()))
        return Disconnect();
    if (key.id == ping_id_) {
        if (!Positive(Get(result.get(), "bootId")) ||
            !xp_uint(Get(result.get(), "capRevision"), UINT32_MAX) ||
            (info_ && !Matches(result.get())))
            return Disconnect();
        ping_id_ = 0;
        last_ack_ = now_;
        return;
    }
    pending_ = 0;
    if (!Advance(std::move(result)))
        Disconnect();
}

bool Discovery::Merge(cJSON* result) {
    auto data = cJSON_GetObjectItemCaseSensitive(result, "data");
    auto cursor = Get(result, "nextCursor");
    if (!Matches(result) || !cJSON_IsObject(data) || pages_ >= 16)
        return false;
    while (data->child) {
        Object group(cJSON_DetachItemViaPointer(data, data->child));
        const char* key = group->string;
        bool map = !strcmp(key, "methods") || !strcmp(key, "statusFields") ||
                   !strcmp(key, "resources") || !strcmp(key, "eventFields");
        auto dest = cJSON_GetObjectItemCaseSensitive(caps_.get(), key);
        if (map) {
            if (!cJSON_IsObject(group.get()))
                return false;
            for (auto entry = group->child; entry; entry = entry->next) {
                if (!*entry->string || strlen(entry->string) > 64)
                    return false;
                if (!strcmp(key, "resources") ? !Positive(entry) : !cJSON_IsObject(entry))
                    return false;
                if (!strcmp(key, "statusFields") &&
                    (!xp_string(Get(entry, "type")) || !Positive(Get(entry, "maxAgeMs"))))
                    return false;
            }
        }
        if (!dest) {
            if (!cJSON_AddItemToObject(caps_.get(), key, group.get()))
                return false;
            group.release();
        } else {
            if (!map)
                return false;
            while (group->child) {
                Object entry(cJSON_DetachItemViaPointer(group.get(), group->child));
                if (Get(dest, entry->string) ||
                    !cJSON_AddItemToObject(dest, entry->string, entry.get()))
                    return false;
                entry.release();
            }
        }
    }
    auto methods = Get(caps_.get(), "methods");
    if (cJSON_GetArraySize(methods) > 64)
        return false;
    ++pages_;
    if (cJSON_IsNull(cursor)) {
        if (!cJSON_IsObject(methods) || !cJSON_IsObject(Get(caps_.get(), "statusFields")))
            return false;
        for (auto p = methods->child; p; p = p->next) {
            if (!*p->string || strlen(p->string) > 64 || !cJSON_IsObject(p) ||
                !xp_string(Get(p, "mode")) || !xp_string(Get(p, "access")) ||
                !cJSON_IsObject(Get(p, "parameters")) || !cJSON_IsObject(Get(p, "returns")))
                return false;
            for (auto prefix : {"device.", "events.", "action.", "control."})
                if (!strncmp(p->string, prefix, strlen(prefix)))
                    return false;
        }
        step_ = Step::Sync;
    } else {
        if (!xp_string(cursor) || pages_ == 16)
            return false;
        for (unsigned i = 0; i + 1 < pages_; ++i)
            if (cursors_[i] == cursor->valuestring)
                return false;
        cursors_[pages_ - 1] = cursor->valuestring;
    }
    return true;
}

bool Discovery::Advance(Object result) {
    auto r = result.get();
    switch (step_) {
        case Step::Negotiate: {
            auto version = Get(r, "protocolVersion"), ping = Get(r, "pingIntervalMs"),
                 link = Get(r, "linkTimeoutMs");
            if (!Positive(version) || version->valuedouble != 1 || !Positive(ping) ||
                !Positive(link) || ping->valuedouble >= link->valuedouble)
                return false;
            supports_readings_ = cJSON_IsTrue(Get(r, "readingsV1"));
            ping_interval_ = ping->valuedouble;
            link_timeout_ = link->valuedouble;
            last_ack_ = last_ping_ = now_;
            step_ = Step::Info;
            return true;
        }
        case Step::Info: {
            for (auto name : {"name", "deviceId", "model", "firmwareVersion"})
                if (!xp_string(Get(r, name)))
                    return false;
            if (!Positive(Get(r, "bootId")) || !xp_uint(Get(r, "capRevision"), UINT32_MAX) ||
                !Positive(Get(r, "protocolVersion")) || Get(r, "protocolVersion")->valuedouble != 1)
                return false;
            if (Get(r, "aliases") && !Strings(Get(r, "aliases")))
                return false;
            info_ = std::move(result);
            caps_.reset(cJSON_CreateObject());
            step_ = Step::Page;
            return caps_ != nullptr;
        }
        case Step::Page:
            return Merge(r);
        case Step::Sync: {
            auto received = Get(r, "receivedAtMs"), sent = Get(r, "sentAtMs");
            if (!xp_uint(received, kTimeMax) || !xp_uint(sent, kTimeMax) ||
                sent->valuedouble < received->valuedouble ||
                sent->valuedouble - received->valuedouble > now_ - sent_)
                return false;
            // Use the upper bound of device time at receipt for conservative expiry.
            upper_ = received->valuedouble + (now_ - sent_);
            synced_ = now_;
            step_ = Step::Faults;
            return true;
        }
        case Step::Faults:
            if (!Strings(Get(r, "faults")) ||
                !(cJSON_IsNull(Get(r, "lastCode")) || xp_string(Get(r, "lastCode"))) ||
                !(cJSON_IsNull(Get(r, "lastAtMs")) || xp_uint(Get(r, "lastAtMs"), kTimeMax)))
                return false;
            faults_ = std::move(result);
            step_ = Step::Status;
            return true;
        case Step::Status: {
            auto snapshot = Get(r, "snapshotAtMs"), values = Get(r, "values");
            if (!Matches(r) || !xp_uint(snapshot, kTimeMax) || !Positive(Get(r, "validForMs")) ||
                !cJSON_IsObject(values) || !Strings(Get(r, "faults")))
                return false;
            if (request_readings_) {
                auto fields = Get(caps_.get(), "statusFields");
                if (cJSON_GetArraySize(values) != cJSON_GetArraySize(fields))
                    return false;
                for (auto v = values->child; v; v = v->next) {
                    auto def = Get(fields, v->string);
                    if (!def)
                        return false;
                    if (cJSON_IsNull(v))
                        continue;
                    if (!cJSON_IsArray(v) || cJSON_GetArraySize(v) != 2 ||
                        !xp_uint(v->child, static_cast<uint64_t>(snapshot->valuedouble)) ||
                        !ReadingMatches(v->child->next, def))
                        return false;
                    // Restore the original device timestamp, never the host receipt time.
                    cJSON_SetNumberValue(v->child, snapshot->valuedouble - v->child->valuedouble);
                }
                projected_ = true;
                status_ = std::move(result);
                step_ = Step::Ready;
                return true;
            }
            auto conditions = Get(r, "conditions");
            if (!cJSON_IsObject(conditions))
                return false;
            for (auto c = conditions->child; c; c = c->next)
                if (!cJSON_IsBool(c))
                    return false;
            for (auto v = Get(r, "values")->child; v; v = v->next) {
                auto valid = Get(v, "valid"), value = Get(v, "value");
                if (!cJSON_IsBool(valid) || !value ||
                    (cJSON_IsFalse(valid) && !cJSON_IsNull(value)) ||
                    (cJSON_IsTrue(valid) && !xp_uint(Get(v, "sampledAtMs"), kTimeMax)))
                    return false;
            }
            projected_ = false;
            status_ = std::move(result);
            step_ = Step::Ready;
            return true;
        }
        default:
            return false;
    }
}

bool Discovery::Fresh(const cJSON* stamp, const cJSON* limit, uint64_t now) const {
    if (!xp_uint(stamp, kTimeMax) || !Positive(limit) || now < now_ || now > kTimeMax ||
        now - last_ack_ >= link_timeout_)
        return false;
    uint64_t elapsed = now - synced_;
    uint64_t drift =
        (elapsed / 1000000) * drift_ppm_ + ((elapsed % 1000000) * drift_ppm_ + 999999) / 1000000;
    uint64_t sample = stamp->valuedouble;
    return sample <= upper_ + elapsed + drift &&
           upper_ + elapsed + drift - sample < limit->valuedouble;
}

const cJSON* Discovery::Status(uint64_t now) const { return projected_ ? nullptr : Readings(now); }

const cJSON* Discovery::Readings(uint64_t now) const {
    auto s = status_.get();
    return Published() && Fresh(Get(s, "snapshotAtMs"), Get(s, "validForMs"), now) ? s : nullptr;
}

const cJSON* Discovery::Reading(const char* name, uint64_t now) const {
    auto sample = Get(Get(Readings(now), "values"), name);
    auto def = Get(Get(Capabilities(), "statusFields"), name);
    if (projected_) {
        if (!cJSON_IsArray(sample) || !Fresh(sample->child, Get(def, "maxAgeMs"), now))
            return nullptr;
        return sample->child->next;
    }
    auto value = Get(sample, "value");
    if (!cJSON_IsTrue(Get(sample, "valid")) ||
        !Fresh(Get(sample, "sampledAtMs"), Get(def, "maxAgeMs"), now) ||
        !ReadingMatches(value, def))
        return nullptr;
    return value;
}
}  // namespace peripheral
