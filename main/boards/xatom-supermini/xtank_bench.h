#pragma once

// Explicit bench builds only. No route accepts actions or alters the trace.
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>
#include <wifi_manager.h>

#include <cstring>

#include "application.h"
#include "xtank_usb.h"

namespace xtank {
namespace bench {

constexpr int64_t kUntilUs = 20LL * 60 * 1000000;
constexpr char kPath[] = "/xtank/diagnostics";

inline bool AllowedPeer(int fd) {
    sockaddr_storage addr{};
    socklen_t n = sizeof(addr);
    auto ip = inet_addr(XATOM_DIAG_PEER);
    if (ip == INADDR_NONE || ip == INADDR_ANY ||
        getpeername(fd, reinterpret_cast<sockaddr*>(&addr), &n))
        return false;
    if (addr.ss_family == AF_INET)
        return reinterpret_cast<const sockaddr_in*>(&addr)->sin_addr.s_addr == ip;
#if CONFIG_LWIP_IPV6
    if (addr.ss_family == AF_INET6) {
        const auto& v6 = reinterpret_cast<const sockaddr_in6*>(&addr)->sin6_addr;
        return IN6_IS_ADDR_V4MAPPED(&v6) && !memcmp(v6.s6_addr + 12, &ip, sizeof(ip));
    }
#endif
    return false;
}

inline esp_err_t Read(httpd_req_t* req) {
    char marker[3]{};
    auto& wifi = WifiManager::GetInstance();
    if (esp_timer_get_time() >= kUntilUs || !wifi.IsConnected() || wifi.IsConfigMode() ||
        req->content_len || strcmp(req->uri, kPath) || !AllowedPeer(httpd_req_to_sockfd(req)) ||
        httpd_req_get_hdr_value_str(req, "X-XTank", marker, sizeof(marker)) != ESP_OK ||
        strcmp(marker, "1"))
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Unavailable");
    std::string message = "XTANK/1 ";
    switch (Application::GetInstance().GetDeviceState()) {
        case kDeviceStateIdle:
            message += "idle";
            break;
        case kDeviceStateListening:
            message += "listening";
            break;
        case kDeviceStateSpeaking:
            message += "speaking";
            break;
        default:
            message += "busy";
            break;
    }
    message += "\n";
    message += GetDiagnostics();
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, message.c_str(), message.size());
}

inline void Serve(void*) {
    auto& wifi = WifiManager::GetInstance();
    httpd_handle_t server = nullptr;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 8089;
    config.ctrl_port = 32889;
    config.stack_size = 6144;
    config.task_priority = 3;
    config.max_open_sockets = 2;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 2;
    config.send_wait_timeout = 2;
    httpd_uri_t route{};
    route.uri = kPath;
    route.method = HTTP_GET;
    route.handler = Read;
    while (esp_timer_get_time() < kUntilUs) {
        const bool online = wifi.IsConnected() && !wifi.IsConfigMode();
        if (online && !server) {
            if (httpd_start(&server, &config) != ESP_OK) {
                ESP_LOGE("XTankBench", "server start failed");
                server = nullptr;
                break;
            }
            if (httpd_register_uri_handler(server, &route) != ESP_OK)
                break;
            ESP_LOGI("XTankBench", "ready %s", wifi.GetIpAddress().c_str());
        } else if (!online && server) {
            httpd_stop(server);
            server = nullptr;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (server)
        httpd_stop(server);
    vTaskDelete(nullptr);
}
}  // namespace bench

inline void StartBench() {
    if (xTaskCreate(bench::Serve, "xtank_bench", 4096, nullptr, 2, nullptr) != pdPASS)
        ESP_LOGE("XTankBench", "service unavailable");
}
}  // namespace xtank
