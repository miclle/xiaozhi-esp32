#include "readonly_tools.h"

#include <cstring>

namespace peripheral {
namespace {
struct Delete {
    void operator()(cJSON* value) const { cJSON_Delete(value); }
};
using Object = std::unique_ptr<cJSON, Delete>;
const cJSON* Get(const cJSON* node, const char* key) {
    return cJSON_GetObjectItemCaseSensitive(node, key);
}
const char kInvalid[] = R"({"state":"rejected","error":{"code":"INVALID_ARGUMENT"}})";
const char kUnavailable[] = R"({"state":"rejected","error":{"code":"UNAVAILABLE"}})";

bool Copy(cJSON* out, const char* key, const cJSON* value) {
    Object item(cJSON_Duplicate(value, true));
    if (!item || !cJSON_AddItemToObject(out, key, item.get()))
        return false;
    item.release();
    return true;
}

std::string Print(const cJSON* root) {
    char* text = cJSON_PrintUnformatted(root);
    if (!text)
        return kUnavailable;
    std::string result = strlen(text) <= XP_MAX ? text : kUnavailable;
    cJSON_free(text);
    return result;
}

bool Public(const char* name, const cJSON* params) {
    if (!name || !*name || strlen(name) > 64 || !cJSON_IsObject(params))
        return false;
    for (auto prefix : {"device.", "events.", "action.", "control."})
        if (!strncmp(name, prefix, strlen(prefix)))
            return false;
    for (auto v = params->child; v; v = v->next)
        for (auto key : {"session", "seq", "id", "order", "source", "requestId", "stopRequestId",
                         "controlRevision", "capRevision", "sampledAtMs", "uncertaintyMs"})
            if (!strcmp(key, v->string))
                return false;
    return true;
}
}  // namespace

std::string RejectCall(const std::string& method, const std::string& json, bool sequence) {
    // Parse exactly one structured value. Nothing here has a transport or a task queue.
    if (json.empty() || json.size() > 2048)
        return kInvalid;
    std::string wrapped = sequence ? "{\"steps\":" + json + "}" : json;
    Object object(xp_object(reinterpret_cast<const uint8_t*>(wrapped.c_str()), wrapped.size()));
    if (!object)
        return kInvalid;
    if (sequence) {
        auto steps = Get(object.get(), "steps");
        if (object->child != steps || !cJSON_IsArray(steps) || steps->next || !steps->child ||
            cJSON_GetArraySize(steps) > 8)
            return kInvalid;
        for (auto step = steps->child; step; step = step->next) {
            auto name = Get(step, "method");
            if (!cJSON_IsObject(step) || cJSON_GetArraySize(step) != 2 || !xp_string(name) ||
                !Public(name->valuestring, Get(step, "params")))
                return kInvalid;
        }
    } else if (!Public(method.c_str(), object.get())) {
        return kInvalid;
    }
    return R"({"state":"rejected","error":{"code":"READ_ONLY"}})";
}

std::string Describe(const Discovery& client, Query query, uint64_t now, const std::string& cursor,
                     const LinkStats* stats) {
    auto info = client.Info();
    if (!info || !client.Alive(now))
        return kUnavailable;
    Object out(cJSON_CreateObject());
    if (!out || !cJSON_AddBoolToObject(out.get(), "readOnly", true))
        return kUnavailable;
    for (auto key : {"name", "deviceId", "bootId", "capRevision"})
        if (!Copy(out.get(), key, Get(info, key)))
            return kUnavailable;
    if (query == Query::Info) {
        if (stats) {
            auto link = cJSON_AddObjectToObject(out.get(), "host");
            if (!link || !cJSON_AddNumberToObject(link, "minHeap", stats->min_heap) ||
                !cJSON_AddNumberToObject(link, "largestBlock", stats->largest_block) ||
                !cJSON_AddNumberToObject(link, "stackFree", stats->stack_free) ||
                !cJSON_AddNumberToObject(link, "rxPeakChunks", stats->rx_peak) ||
                !cJSON_AddNumberToObject(link, "maxTxMs", stats->max_tx_ms))
                return kUnavailable;
        }
        for (auto key : {"model", "firmwareVersion", "protocolVersion"})
            if (!Copy(out.get(), key, Get(info, key)))
                return kUnavailable;
        return Print(out.get());
    }
    auto fields = Get(client.Capabilities(), "statusFields");
    if (!fields)
        return kUnavailable;
    if (query == Query::Capabilities) {
        // This profile exposes only observations. Never advertise a callable action.
        if (!cJSON_AddObjectToObject(out.get(), "methods"))
            return kUnavailable;
        auto defs = cJSON_AddObjectToObject(out.get(), "statusFields");
        if (!defs)
            return kUnavailable;
        unsigned index = 0;
        auto token = [&](unsigned i) {
            return std::to_string(client.Connection()) + "-" + std::to_string(i);
        };
        auto field = fields->child;
        if (!cursor.empty()) {
            while (field && token(index) != cursor) {
                field = field->next;
                ++index;
            }
            if (!field || !index)
                return kInvalid;
        }
        // Keep pages small even when the peripheral has many fields.
        for (unsigned i = 0; field && i < 3; ++i, ++index, field = field->next) {
            auto def = cJSON_AddObjectToObject(defs, field->string);
            if (!def)
                return kUnavailable;
            for (auto k : {"type", "description", "unit", "maxAgeMs"})
                if (Get(field, k) && !Copy(def, k, Get(field, k)))
                    return kUnavailable;
        }
        if (field) {
            if (!cJSON_AddStringToObject(out.get(), "nextCursor", token(index).c_str()))
                return kUnavailable;
        } else if (!cJSON_AddNullToObject(out.get(), "nextCursor"))
            return kUnavailable;
        return Print(out.get());
    }
    auto status = client.Readings(now);
    if (!status)
        return R"({"state":"rejected","error":{"code":"STALE_STATUS"}})";
    auto values = cJSON_AddObjectToObject(out.get(), "values");
    if (!values || !Copy(out.get(), "faults", Get(status, "faults")) ||
        !cJSON_AddNullToObject(out.get(), "task"))
        return kUnavailable;
    for (auto field = fields->child; field; field = field->next) {
        if (!strcmp(field->string, "session") || !strcmp(field->string, "token"))
            continue;
        auto value = client.Reading(field->string, now);
        auto item = cJSON_AddObjectToObject(values, field->string);
        if (!item || !cJSON_AddBoolToObject(item, "valid", value != nullptr))
            return kUnavailable;
        if (value && !Copy(item, "value", value))
            return kUnavailable;
        for (auto k : {"description", "unit"})
            if (Get(field, k) && !Copy(item, k, Get(field, k)))
                return kUnavailable;
    }
    return Print(out.get());
}
}  // namespace peripheral
