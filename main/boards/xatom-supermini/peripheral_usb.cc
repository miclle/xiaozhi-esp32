#include "peripheral_usb.h"

#include <atomic>
#include <cstring>
#include <mutex>

#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mcp_server.h"
#include "peripheral/readonly_tools.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_helpers.h"
#ifdef XATOM_BENCH_IPV4
#include "peripheral_bench.h"
#endif

namespace {
using peripheral::Query;
constexpr char kTag[] = "Peripheral";
struct Chunk {
    size_t used;
    uint8_t bytes[256];
};
struct Port {
    uint16_t vendor, product;
    uint8_t address, interface;
};
QueueHandle_t ports, incoming;
std::atomic<bool> live{false};
std::mutex view;
std::atomic<unsigned> generation{0};
peripheral::LinkStats stats{};            // Sampled on the worker, copied under view.
peripheral::Discovery* client = nullptr;  // Owned by the worker, protected by view.
uint64_t Now() { return esp_timer_get_time() / 1000; }

std::string Read(Query query, const std::string& cursor = {}) {
    // Wait only for a local publication, never for USB, discovery or a new
    // sample. A delayed call must not follow a replacement peripheral.
    const unsigned expected = generation.load();
    std::unique_lock guard(view, std::try_to_lock);
    if (!guard && live) {
#ifdef XATOM_BENCH_IPV4
        ++peripheral_bench::contended;
#endif
        for (int attempt = 0; attempt < 2 && live && generation == expected; ++attempt) {
            vTaskDelay(1);
            if (guard.try_lock())
                break;
        }
    }
    if (guard && client && live && generation == expected) {
        // Include time spent acquiring the lock in all freshness checks.
        auto result = peripheral::Describe(*client, query, Now(), cursor, &stats);
        if (live)
            return result;
    }
#ifdef XATOM_BENCH_IPV4
    if (!guard && live && generation == expected)
        ++peripheral_bench::busy;
    else
        ++peripheral_bench::inactive;
#endif
    return R"({"state":"rejected","error":{"code":"UNAVAILABLE"}})";
}

std::string ToolRead(Query query, const std::string& cursor = {}) {
    auto result = Read(query, cursor);
#ifdef XATOM_BENCH_IPV4
    peripheral_bench::Tool(query, result);
#endif
    return result;
}

std::string RejectInvoke(const PropertyList& args) {
    return peripheral::RejectCall(args["method"].value<std::string>(),
                                  args["params_json"].value<std::string>(), false);
}
std::string RejectSequence(const PropertyList& args) {
    return peripheral::RejectCall("", args["steps_json"].value<std::string>(), true);
}
std::string RejectStop() {
    return R"({"state":"rejected","error":{"code":"READ_ONLY"},"localTask":null,"stopSent":false,"stopped":null})";
}

#ifdef XATOM_BENCH_ACCEPTANCE
void CheckRejections() {
    // Run only the local read-only handlers, never dispatch a method to a device.
    const auto before = acceptance::sent.load();
    const char* denied = R"({"state":"rejected","error":{"code":"READ_ONLY"}})";
    unsigned mask = 0;
    if (RejectInvoke(PropertyList::Strict(
            {Property("method", kPropertyTypeString, std::string("bench.probe")),
             Property("params_json", kPropertyTypeString, std::string("{}"))})) == denied)
        mask |= 1;
    if (RejectSequence(PropertyList::Strict(
            {Property("steps_json", kPropertyTypeString,
                      std::string(R"([{"method":"bench.probe","params":{}}])"))})) == denied)
        mask |= 2;
    if (RejectStop() ==
        R"({"state":"rejected","error":{"code":"READ_ONLY"},"localTask":null,"stopSent":false,"stopped":null})")
        mask |= 4;
    acceptance::check_frames += acceptance::sent.load() - before;
    acceptance::checks = mask;
}
#endif

void NewDevice(usb_device_handle_t handle) {
    const usb_device_desc_t* desc = nullptr;
    const usb_config_desc_t* config = nullptr;
    usb_device_info_t info{};
    if (usb_host_get_device_descriptor(handle, &desc) != ESP_OK ||
        usb_host_get_active_config_descriptor(handle, &config) != ESP_OK ||
        usb_host_device_info(handle, &info) != ESP_OK)
        return;
    Port candidate{desc->idVendor, desc->idProduct, info.dev_addr, 0};
    bool found = false;
    for (unsigned i = 0; i < config->bNumInterfaces; ++i) {
        auto intf = usb_parse_interface_descriptor(config, i, 0, nullptr);
        if (!intf)
            continue;
        // CDC ACM control interface, or the known WCH bridge's vendor port.
        bool acm = intf->bInterfaceClass == USB_CLASS_COMM && intf->bInterfaceSubClass == 2;
        bool bridge = desc->idVendor == 0x1a86 && desc->idProduct == 0x55d3 && i == 0;
        if (!acm && !bridge)
            continue;
        if (found)
            return;  // Do not guess which of several serial ports to use.
        candidate.interface = i;
        found = true;
    }
    if (found)
        xQueueOverwrite(ports, &candidate);
}

bool Receive(const uint8_t* data, size_t size, void*) {
    if (!live || !size)
        return true;
    Chunk chunk{};
    if (size > sizeof(chunk.bytes)) {
        live = false;
        return true;
    }
    chunk.used = size;
    memcpy(chunk.bytes, data, size);
    if (xQueueSend(incoming, &chunk, 0) != pdTRUE)
        live = false;  // Fail the entire connection, never splice a partial answer.
    return true;
}

void OnEvent(const cdc_acm_host_dev_event_data_t* event, void*) {
    if (event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED || event->type == CDC_ACM_HOST_ERROR)
        live = false;
}

struct Transfer {
    cdc_acm_dev_hdl_t device;
    std::unique_lock<std::mutex>& guard;
};

bool Transmit(void* context, const uint8_t* bytes, size_t size) {
    // Only this worker mutates the client. Readers can inspect the last snapshot
    // during USB I/O, subject to the same original timestamps and live flag.
    auto& transfer = *static_cast<Transfer*>(context);
    transfer.guard.unlock();
    uint64_t start = Now();
#ifdef XATOM_BENCH_ACCEPTANCE
    ++acceptance::sent;
#endif
    bool sent = live && cdc_acm_host_data_tx_blocking(transfer.device, bytes, size, 100) == ESP_OK;
    auto elapsed = Now() - start;
    if (!sent)
        live = false;
    transfer.guard.lock();
    if (elapsed > stats.max_tx_ms)
        stats.max_tx_ms = elapsed;
    return sent;
}

void RunDiscovery(cdc_acm_dev_hdl_t device, peripheral::Discovery& core) {
    {
        std::lock_guard guard(view);
        stats = {};
        ++generation;
        client = &core;
    }
    uint64_t sync = Now(), next_stats = 0;
#ifdef XATOM_BENCH_ACCEPTANCE
    acceptance::SessionProbe probe{sync};
#endif
#ifdef XATOM_BENCH_IPV4
    ++peripheral_bench::sessions;
    uint64_t refresh_start = 0;
#endif
    while (live) {
        Chunk chunk;
        bool got = xQueueReceive(incoming, &chunk, 1) == pdTRUE;
        std::unique_lock guard(view);
        if (!live)
            break;
        if (got) {
            unsigned peak = uxQueueMessagesWaiting(incoming) + 1;
            if (peak > stats.rx_peak)
                stats.rx_peak = peak;
            auto received = Now();
#ifdef XATOM_BENCH_ACCEPTANCE
            const auto before = core.RequestTiming();
#endif
            core.Feed(chunk.bytes, chunk.used, received);
#ifdef XATOM_BENCH_ACCEPTANCE
            acceptance::Received(before, core, received);
#endif
        }
        auto now = Now();
        if (now >= next_stats) {
            next_stats = now + 1000;
            stats.stack_free = uxTaskGetStackHighWaterMark(nullptr);
            stats.min_heap = heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT);
            stats.largest_block = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        }
#ifdef XATOM_BENCH_ACCEPTANCE
        if (core.Ready() && !probe.ready)
            CheckRejections();
        if (probe.Hold(core, now))
            continue;
#endif
        if (core.Ready()) {
#ifdef XATOM_BENCH_IPV4
            // Include periodic time sync and fault reads in the refresh interval.
            if (refresh_start) {
                ++peripheral_bench::refreshes;
                if (now - refresh_start > peripheral_bench::longest_ms)
                    peripheral_bench::longest_ms = now - refresh_start;
            }
            refresh_start = now;
#endif
            bool resync = now - sync >= 1500;
            core.RefreshReadings(resync);
            if (resync)
                sync = now;
        }
        Transfer transfer{device, guard};
        core.Poll(now, Transmit, &transfer);
        if (!core.Connected())
            break;
    }
    std::lock_guard guard(view);
#ifdef XATOM_BENCH_ACCEPTANCE
    probe.End(!live || core.Connected(), Now());
#endif
    client = nullptr;
    core.Disconnect();
}

void Session(cdc_acm_dev_hdl_t device, peripheral::Discovery& core, uint64_t& connection) {
    // DTR and RTS can drive reset/download on a serial bridge. Never assert either.
    const cdc_acm_line_coding_t coding = {.dwDTERate = 115200, .bDataBits = 8};
    if (cdc_acm_host_line_coding_set(device, &coding) != ESP_OK ||
        cdc_acm_host_set_control_line_state(device, false, false) != ESP_OK)
        return;
#ifdef XATOM_BENCH_ACCEPTANCE
    ++acceptance::lines;
#endif
    // A protocol timeout invalidates the snapshot, not the USB port. Only
    // transport faults or detach require releasing and opening the bridge.
    while (live && connection != UINT64_MAX && core.Start(++connection, Now())) {
        RunDiscovery(device, core);
        if (!live)
            break;
        vTaskDelay(pdMS_TO_TICKS(500));
        // Discard queued bytes from the old session. The new connection ID
        // also filters late replies arriving after this reset.
        xQueueReset(incoming);
    }
}

void HostEvents(void*) {
    for (;;) {
        uint32_t flags;
        if (usb_host_lib_handle_events(portMAX_DELAY, &flags) == ESP_OK &&
            (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS))
            usb_host_device_free_all();
    }
}

esp_err_t RunHost(peripheral::Discovery& core) {
    const usb_host_config_t host = {.skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL1};
    esp_err_t err = usb_host_install(&host);
    if (err != ESP_OK)
        return err;
    const cdc_acm_host_driver_config_t driver = {.driver_task_stack_size = 4096,
                                                 .driver_task_priority = 10,
                                                 .xCoreID = 0,
                                                 .new_dev_cb = NewDevice};
    err = cdc_acm_host_install(&driver);
    if (err != ESP_OK) {
        usb_host_uninstall();
        return err;
    }
    if (xTaskCreate(HostEvents, "usb_events", 4096, nullptr, 9, nullptr) != pdPASS) {
        cdc_acm_host_uninstall();
        usb_host_uninstall();
        return ESP_ERR_NO_MEM;
    }
    uint64_t connection = uint64_t(esp_random()) << 32;
    Port port{};
    for (;;) {
        if (xQueueReceive(ports, &port, port.address ? pdMS_TO_TICKS(500) : portMAX_DELAY) !=
                pdTRUE &&
            !port.address)
            continue;
        const cdc_acm_host_open_config_t config = {
            .vid = port.vendor,
            .pid = port.product,
            .interface_idx = port.interface,
            .dev_addr = port.address,
            .connection_timeout_ms = 500,
            .out_buffer_size = XP_FRAME,
            .in_buffer_size = sizeof(Chunk::bytes),
            .event_cb = OnEvent,
            .data_cb = Receive,
        };
        cdc_acm_dev_hdl_t device = nullptr;
        xQueueReset(incoming);
        live = true;
        if (cdc_acm_host_open(&config, &device) != ESP_OK) {
            live = false;
            continue;
        }
        Session(device, core, connection);
        live = false;
        cdc_acm_host_close(device);
    }
}

void Worker(void*) {
    for (int i = 0; i < 60; ++i) {
        vTaskDelay(pdMS_TO_TICKS(20));
        if (usb_serial_jtag_is_connected()) {
            vTaskDelete(nullptr);
            return;
        }
    }
    incoming = xQueueCreate(16, sizeof(Chunk));
    ports = xQueueCreate(1, sizeof(Port));
    auto core = new (std::nothrow) peripheral::Discovery(500);
    esp_err_t err = incoming && ports && core ? RunHost(*core) : ESP_ERR_NO_MEM;
    delete core;
    if (incoming)
        vQueueDelete(incoming);
    if (ports)
        vQueueDelete(ports);
    ESP_LOGE(kTag, "USB unavailable: %s", esp_err_to_name(err));
    vTaskDelete(nullptr);
}
}  // namespace

void StartPeripheralUsb() {
#ifdef XATOM_BENCH_IPV4
    peripheral_bench::Start(Read);
#endif
    if (xTaskCreate(Worker, "peripheral", 10240, nullptr, 5, nullptr) != pdPASS)
        ESP_LOGE(kTag, "Cannot start peripheral worker");
}

void RegisterPeripheralTools() {
    auto& server = McpServer::GetInstance();
    server.AddTool("self.peripheral.get_info",
                   "只读查询当前外设名称、型号、连接和版本。不可用时不要沿用旧答案。",
                   PropertyList::Strict(),
                   [](const PropertyList&) -> ReturnValue { return ToolRead(Query::Info); });
    server.AddTool("self.peripheral.get_capabilities",
                   "查询外设支持的读数、单位和本阶段允许的方法。按 nextCursor 翻页。",
                   PropertyList::Strict(
                       {Property("cursor", kPropertyTypeString, std::string()).SetMaxLength(64)}),
                   [](const PropertyList& args) -> ReturnValue {
                       return ToolRead(Query::Capabilities, args["cursor"].value<std::string>());
                   });
    server.AddTool("self.peripheral.get_status",
                   "查询当前外设读数、故障和任务。valid 为假、过期或不可用表示未知，不推测。",
                   PropertyList::Strict(),
                   [](const PropertyList&) -> ReturnValue { return ToolRead(Query::Status); });
    server.AddTool(
        "self.peripheral.invoke", "单项外设调用。只读阶段禁用，不能执行动作或写入。",
        PropertyList::Strict({Property("method", kPropertyTypeString).SetMaxLength(64),
                              Property("params_json", kPropertyTypeString).SetMaxLength(2048)}),
        [](const PropertyList& args) -> ReturnValue { return RejectInvoke(args); });
    server.AddTool(
        "self.peripheral.execute_sequence", "多步外设任务。只读阶段禁用，不排队或重试。",
        PropertyList::Strict({Property("steps_json", kPropertyTypeString).SetMaxLength(2048)}),
        [](const PropertyList& args) -> ReturnValue { return RejectSequence(args); });
    server.AddTool(
        "self.peripheral.stop", "停止本机任务。只读阶段没有外设控制权，无法向外设停车或确认停稳。",
        PropertyList::Strict(), [](const PropertyList&) -> ReturnValue { return RejectStop(); });
}
