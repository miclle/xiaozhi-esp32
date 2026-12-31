#pragma once

// Test image only. No listening socket, speech text, tool arguments or control path.
#include <unistd.h>
#include <atomic>
#include <memory>
#include <string>

#include "application.h"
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
inline uint32_t Millis() { return esp_timer_get_time() / 1000; }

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
        cJSON_DeleteItemFromObjectCaseSensitive(obj.get(), "deviceId");
        cJSON_DeleteItemFromObjectCaseSensitive(obj.get(), "nextCursor");
        std::unique_ptr<char, decltype(&cJSON_free)> json(cJSON_PrintUnformatted(obj.get()),
                                                          cJSON_free);
        if (!json) {
            ++lost;
            continue;
        }
        char line[1400];
        const int n = snprintf(
            line, sizeof(line),
            R"({"bench":1,"boot":%u,"seq":%u,"ms":%u,"source":"%s","query":"%s","state":"%s","sessions":%u,"refreshes":%u,"maxRefreshMs":%u,"lost":%u,"result":%s})",
            boot, ++seq, static_cast<unsigned>(at), tool ? "tool" : "sample",
            q == Query::Info           ? "info"
            : q == Query::Capabilities ? "capabilities"
                                       : "status",
            DeviceStateMachine::GetStateName(state), sessions.load(), refreshes.load(),
            longest_ms.load(), lost.load(), json.get());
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
