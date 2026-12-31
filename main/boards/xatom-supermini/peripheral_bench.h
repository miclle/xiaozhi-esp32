#pragma once

// Test image only. No listening socket, speech text, tool arguments or control path.
#include <unistd.h>
#include <atomic>
#include <memory>
#include <string>

#include "application.h"
#ifdef XATOM_BENCH_ACCEPTANCE
#include "peripheral_acceptance.h"
#endif
#ifdef XATOM_BENCH_RECONNECT
#include "esp_event.h"
#include "esp_wifi.h"
#endif
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "peripheral/readonly_tools.h"

namespace peripheral_bench {
using peripheral::Query;
using Reader = std::string (*)(Query, const std::string&);
struct Event {
    uint32_t ms;
    Query query;
    std::string result;
};
inline QueueHandle_t events = nullptr;
inline Reader read_view = nullptr;
inline std::atomic<unsigned> lost{0}, sessions{0}, refreshes{0}, longest_ms{0};
inline std::atomic<unsigned> contended{0}, busy{0}, inactive{0};
inline uint32_t Millis() { return esp_timer_get_time() / 1000; }

#ifdef XATOM_BENCH_RECONNECT
// Dedicated test image only. Observe the ordinary station reconnect path.
// Never disconnect in PC mode, during a conversation, or without a live snapshot.
inline std::atomic<unsigned> requested{0}, down{0}, up{0}, at_down{0}, at_up{0};
inline void NetworkEvent(void*, esp_event_base_t base, int32_t id, void*) {
    if (!requested.load())
        return;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && !down.load()) {
        at_down = refreshes.load();
        down = Millis();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && down.load() && !up.load()) {
        at_up = refreshes.load();
        up = Millis();
    }
}

inline void Probe(cJSON* result, bool idle_status) {
    static unsigned count = 0, session = 0;
    static int rc = -1;
    if (!requested.load() && idle_status && sessions.load() && refreshes.load() &&
        cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "readOnly")) &&
        cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(result, "values"))) {
        if (session != sessions.load()) {
            session = sessions.load();
            count = 0;
        }
        if (++count == 64) {
            if (esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, NetworkEvent,
                                           nullptr) == ESP_OK &&
                esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, NetworkEvent, nullptr) ==
                    ESP_OK) {
                requested = Millis();
                rc = esp_wifi_disconnect();
            }
        }
    }
    auto* probe = cJSON_AddObjectToObject(result, "networkProbe");
    if (!probe)
        return;
    cJSON_AddNumberToObject(probe, "requested", requested.load());
    cJSON_AddNumberToObject(probe, "rc", rc);
    cJSON_AddNumberToObject(probe, "down", down.load());
    cJSON_AddNumberToObject(probe, "up", up.load());
    cJSON_AddNumberToObject(probe, "atDown", at_down.load());
    cJSON_AddNumberToObject(probe, "atUp", at_up.load());
}
#endif

inline void Tool(Query query, const std::string& result) {
    if (!events || Millis() >= 30 * 60 * 1000)
        return;
    auto event = new (std::nothrow) Event{Millis(), query, result};
    if (!event || xQueueSend(events, &event, 0) != pdTRUE) {
        delete event;
        ++lost;
    }
}

inline void Run(void*) {
    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(38742);
    if (inet_pton(AF_INET, XATOM_BENCH_IPV4, &dest.sin_addr) != 1) {
        vTaskDelete(nullptr);
        return;
    }
    const unsigned boot = esp_random();
    unsigned seq = 0, tick = 0;
    int fd = -1;
    // Bound the lifetime of telemetry even if this test image is left installed.
    while (Millis() < 30 * 60 * 1000) {
        vTaskDelay(pdMS_TO_TICKS(130));
        const auto state = Application::GetInstance().GetDeviceState();
        if (state != kDeviceStateIdle && state != kDeviceStateConnecting &&
            state != kDeviceStateListening && state != kDeviceStateSpeaking)
            continue;
        if (fd < 0)
            fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (fd < 0)
            continue;
        Event* queued = nullptr;
        const bool tool = xQueueReceive(events, &queued, 0) == pdTRUE;
        std::unique_ptr<Event> event(queued);
        Query q = tick % 16 == 0   ? Query::Info
                  : tick % 16 == 8 ? Query::Capabilities
                                   : Query::Status;
        if (tool)
            q = event->query;
        else
            ++tick;
        const auto at = tool ? event->ms : Millis();
        const auto result = tool ? std::move(event->result) : read_view(q, {});
        std::unique_ptr<cJSON, decltype(&cJSON_Delete)> obj(cJSON_Parse(result.c_str()),
                                                            cJSON_Delete);
        if (!obj) {
            ++lost;
            continue;
        }
#ifdef XATOM_BENCH_RECONNECT
        Probe(obj.get(), !tool && q == Query::Status && state == kDeviceStateIdle);
#endif
        cJSON_DeleteItemFromObjectCaseSensitive(obj.get(), "deviceId");
        cJSON_DeleteItemFromObjectCaseSensitive(obj.get(), "nextCursor");
        std::unique_ptr<char, decltype(&cJSON_free)> json(cJSON_PrintUnformatted(obj.get()),
                                                          cJSON_free);
        if (!json) {
            ++lost;
            continue;
        }
        const char* extra = "";
#ifdef XATOM_BENCH_ACCEPTANCE
        static char details[512];  // Only this telemetry task formats reports.
        acceptance::Details(details, sizeof(details));
        extra = details;
#endif
        char line[1400];
        const int n = snprintf(
            line, sizeof(line),
            R"({"bench":1,"boot":%u,"seq":%u,"ms":%u,"source":"%s","query":"%s","state":"%s","sessions":%u,"refreshes":%u,"maxRefreshMs":%u,"lost":%u,"contended":%u,"busy":%u,"inactive":%u,%s"result":%s})",
            boot, ++seq, static_cast<unsigned>(at), tool ? "tool" : "sample",
            q == Query::Info           ? "info"
            : q == Query::Capabilities ? "capabilities"
                                       : "status",
            DeviceStateMachine::GetStateName(state), sessions.load(), refreshes.load(),
            longest_ms.load(), lost.load(), contended.load(), busy.load(), inactive.load(), extra,
            json.get());
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(line) ||
            sendto(fd, line, n, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&dest), sizeof(dest)) !=
                n)
            ++lost;
    }
    if (fd >= 0)
        close(fd);
    vTaskDelete(nullptr);
}

inline void Start(Reader reader) {
    read_view = reader;
    events = xQueueCreate(6, sizeof(Event*));
    if (events && xTaskCreate(Run, "bench", 8192, nullptr, 2, nullptr) != pdPASS) {
        vQueueDelete(events);
        events = nullptr;
    }
}
}  // namespace peripheral_bench
