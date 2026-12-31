// Drive the board's real callbacks with host doubles. The host USB installer
// must never run when the PC boot check succeeds.
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <vector>

using esp_err_t = int;
using cdc_acm_dev_hdl_t = void*;
using usb_device_handle_t = void*;
using QueueHandle_t = int;
constexpr int CDC_ACM_HOST_DEVICE_DISCONNECTED = 1, CDC_ACM_HOST_ERROR = 2, ESP_OK = 0,
              ESP_ERR_NO_MEM = 1, ESP_INTR_FLAG_LEVEL1 = 1, USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS = 1,
              USB_CLASS_COMM = 2, pdPASS = 1, pdTRUE = 1, portMAX_DELAY = 99999,
              MALLOC_CAP_8BIT = 1;
void ESP_LOGE(...) { abort(); }
const char* esp_err_to_name(int) { return "test"; }
struct cdc_acm_host_dev_event_data_t {
    int type;
};
struct cdc_acm_line_coding_t {
    int dwDTERate, bDataBits;
};
struct usb_host_config_t {
    bool skip_phy_setup;
    int intr_flags;
};
struct cdc_acm_host_driver_config_t {
    int driver_task_stack_size, driver_task_priority, xCoreID;
    void (*new_dev_cb)(void*);
};
struct cdc_acm_host_open_config_t {
    int vid, pid, interface_idx, dev_addr, connection_timeout_ms, out_buffer_size, in_buffer_size;
    void (*event_cb)(const cdc_acm_host_dev_event_data_t*, void*);
    bool (*data_cb)(const uint8_t*, size_t, void*);
};
struct usb_device_desc_t {
    uint16_t idVendor, idProduct;
} descriptor;
struct usb_config_desc_t {
    unsigned bNumInterfaces;
} configuration;
struct usb_device_info_t {
    uint8_t dev_addr;
};
struct usb_intf_desc_t {
    unsigned bInterfaceClass, bInterfaceSubClass;
} interfaces[2];
int usb_host_get_device_descriptor(void*, const usb_device_desc_t** d) {
    *d = &descriptor;
    return 0;
}
int usb_host_get_active_config_descriptor(void*, const usb_config_desc_t** c) {
    *c = &configuration;
    return 0;
}
int usb_host_device_info(void*, usb_device_info_t* info) {
    info->dev_addr = 7;
    return 0;
}
auto usb_parse_interface_descriptor(const usb_config_desc_t*, unsigned i, int, int*) {
    return &interfaces[i];
}
static int selected = -1;
template <typename T>
void xQueueOverwrite(int, const T* port) {
    assert(port->address == 7);
    selected = port->interface;
}
static int64_t now_us = 0;
static int frames = 0, deletes = 0, resets = 0;
static std::vector<uint64_t> negotiations;
static bool full = false;
int64_t esp_timer_get_time() { return now_us; }
uint32_t esp_random() { return 11; }
bool usb_serial_jtag_is_connected() { return true; }
int pdMS_TO_TICKS(int n) { return n / 10; }
int xQueueSend(...) { return !full; }
void xQueueReset(...) { ++resets; }
int xQueueReceive(int, void*, int ticks) {
    now_us += ticks * 10000;
    return 0;
}
int uxQueueMessagesWaiting(...) { return 0; }
int uxTaskGetStackHighWaterMark(...) { return 1000; }
int heap_caps_get_minimum_free_size(...) { return 1; }
int heap_caps_get_largest_free_block(...) { return 1; }
int cdc_acm_host_line_coding_set(void*, const cdc_acm_line_coding_t* coding) {
    assert(coding->dwDTERate == 115200 && coding->bDataBits == 8);
    return 0;
}
int cdc_acm_host_set_control_line_state(void*, bool dtr, bool rts) {
    assert(!dtr && !rts);
    return 0;
}
static void CheckViewDuringWrite(const uint8_t*, size_t);
static void CheckRetry();
int cdc_acm_host_data_tx_blocking(void*, const uint8_t* data, size_t n, int) {
    assert(n && data[0] == 0x7e && data[n - 1] == 0x7e);
    assert(std::string(reinterpret_cast<const char*>(data), n).find("device.negotiate") !=
           std::string::npos);
    CheckViewDuringWrite(data, n);
    // First negotiation times out. A physical write failure must end the retry.
    return ++frames == 1 ? 0 : -1;
}
static void (*on_tick)() = nullptr;
void vTaskDelay(int ticks) {
    if (ticks == pdMS_TO_TICKS(500)) {
        CheckRetry();
        now_us += 500000;
    } else if (on_tick) {
        assert(ticks == 1);
        now_us += 10000;
        on_tick();
    }
}
int usb_host_lib_handle_events(...) { abort(); }
int usb_host_install(...) { abort(); }
int cdc_acm_host_install(...) { abort(); }
void usb_host_uninstall() {}
void cdc_acm_host_uninstall() {}
void usb_host_device_free_all() {}
int cdc_acm_host_open(...) { abort(); }
void cdc_acm_host_close(...) {}
int xTaskCreate(...) { abort(); }
void vTaskDelete(...) { ++deletes; }
int xQueueCreate(...) { abort(); }
void vQueueDelete(...) {}
using ReturnValue = std::string;
constexpr int kPropertyTypeString = 1;
struct Property {
    std::string key, data;
    Property(const char* name, int, std::string v = {}) : key(name), data(v) {}
    Property& SetMaxLength(unsigned) { return *this; }
    template <class T>
    T value() const {
        return data;
    }
};
struct PropertyList {
    std::vector<Property> args;
    static PropertyList Strict(std::vector<Property> values = {}) { return {values}; }
    Property operator[](const char* name) const {
        for (const auto& arg : args)
            if (arg.key == name)
                return arg;
        return {name, 1};
    }
};
struct McpServer {
    using Fn = ReturnValue (*)(const PropertyList&);
    std::map<std::string, Fn> tools;
    static McpServer& GetInstance() {
        static McpServer s;
        return s;
    }
    void AddTool(std::string name, const char*, PropertyList, Fn fn) { tools.emplace(name, fn); }
};

#include "peripheral_acceptance.h"
#define XATOM_BENCH_ACCEPTANCE 1
#include "peripheral_usb.cc"

static void CheckRetry() {
    std::unique_lock lock(view, std::try_to_lock);
    assert(lock.owns_lock() && !client && live && frames == 1 && Now() == 1010);
}

static void CheckViewDuringWrite(const uint8_t* data, size_t n) {
    xp_decoder decoder{};
    xp_feed(
        &decoder, data, n, Now(),
        [](void*, xp_key key, const uint8_t*, size_t) {
            assert(key.type == XP_REQUEST && key.id == 1);
            negotiations.push_back(key.connection);
        },
        nullptr);
    std::thread reader([] {
        std::unique_lock lock(view, std::try_to_lock);
        assert(lock.owns_lock());
    });
    reader.join();
}

// Prime the real discovery client, then race the first registered status
// callback with publication. No USB request may be sent by a reader.
static void CheckFirstStatus(McpServer::Fn status) {
    peripheral::Discovery core(0);
    now_us = 0;
    assert(core.Start(12, 0));
    uint32_t id = 0;
    uint64_t clock_ms = 0;
    auto reply = [&](std::string data) {
        core.Poll(clock_ms, [](void*, const uint8_t*, size_t) { return true; }, nullptr);
        const auto timing = core.RequestTiming();
        auto json = R"({"state":"completed","result":)" + data + "}";
        assert(xp_send(
            {12, ++id, XP_REPLY}, json.data(), json.size(),
            [](void* ctx, const uint8_t* bytes, size_t size) {
                static_cast<peripheral::Discovery*>(ctx)->Feed(bytes, size, now_us / 1000);
                return true;
            },
            &core));
        acceptance::Received(timing, core, now_us / 1000);
    };
    reply(R"({"protocolVersion":1,"pingIntervalMs":300,"linkTimeoutMs":1500})");
    reply(
        R"({"protocolVersion":1,"bootId":1,"capRevision":1,"name":"test","deviceId":"1","model":"m","firmwareVersion":"v"})");
    reply(
        R"({"bootId":1,"capRevision":1,"data":{"methods":{},"statusFields":{"stopped":{"type":"boolean","maxAgeMs":150}}},"nextCursor":null})");
    reply(R"({"receivedAtMs":1000,"sentAtMs":1000})");
    reply(R"({"faults":[],"lastCode":null,"lastAtMs":null})");
    reply(
        R"({"bootId":1,"capRevision":1,"snapshotAtMs":1000,"validForMs":150,"conditions":{},"faults":[],"values":{"stopped":{"valid":true,"value":true,"sampledAtMs":1000}}})");
    assert(core.Ready());
    client = &core;
    live = true;
    static std::atomic<bool> release, held;
    auto contend = [&](void (*tick)()) {
        release = held = false;
        on_tick = tick;
        std::thread publisher([] {
            std::unique_lock guard(view);
            held = true;
            while (!release)
                std::this_thread::yield();
            guard.unlock();
            held = false;
        });
        while (!held)
            std::this_thread::yield();
        auto result = status({});
        release = true;
        publisher.join();
        on_tick = nullptr;
        return result;
    };
    auto publish = [] {
        release = true;
        while (held)
            std::this_thread::yield();
    };
    assert(contend(publish).find("\"valid\":true") != std::string::npos);
    assert(now_us == 10000);
    assert(contend([] {}).find("UNAVAILABLE") != std::string::npos);
    assert(now_us == 30000);
    assert(contend([] { live = false; }).find("UNAVAILABLE") != std::string::npos);
    assert(now_us == 40000);
    live = true;
    assert(contend([] {
               ++generation;
               release = true;
               while (held)
                   std::this_thread::yield();
           }).find("UNAVAILABLE") != std::string::npos);
    assert(now_us == 50000);
    now_us = 140000;
    assert(contend(publish).find("STALE_STATUS") != std::string::npos);
    assert(now_us == 150000);
    client = nullptr;
    live = false;
    CheckRejections();
    assert(acceptance::checks == 7 && acceptance::check_frames == 0);
    assert(acceptance::full.count == 1 && acceptance::all.count == 6);
    acceptance::SessionProbe first{0}, second{1};
    assert(!first.Hold(core, 1) && !second.Hold(core, 2));
    for (clock_ms = 300; clock_ms <= 3600; clock_ms += 300) {
        now_us = (clock_ms + 12) * 1000;
        reply(R"({"bootId":1,"capRevision":1})");
    }
    assert(acceptance::ping.count == 12 && acceptance::ping.maximum == 12);
    clock_ms = 3613;
    now_us = 3638000;
    assert(core.RefreshStatus());
    reply(
        R"({"bootId":1,"capRevision":1,"snapshotAtMs":4613,"validForMs":150,"conditions":{},"faults":[],"values":{"stopped":{"valid":true,"value":true,"sampledAtMs":4613}}})");
    assert(acceptance::full.maximum == 25);
    assert(second.Hold(core, 3638) && !acceptance::stale);
    assert(second.Hold(core, 3800) && acceptance::stale == 3800);
    assert(second.Hold(core, 5111) && !second.Hold(core, 5112));
    core.Poll(5112, [](void*, const uint8_t*, size_t) -> bool { abort(); }, nullptr);
    assert(!core.Connected() && !core.Readings(5112));
    second.End(false, 5112);
    assert(acceptance::ack == 3612 && acceptance::expired == 5112);
    char details[512];
    acceptance::Details(details, sizeof(details));
    assert(std::string(details).find(R"("checks":7)") != std::string::npos);
}

int main() {
    Worker(nullptr);
    assert(deletes == 1 && frames == 0);
    configuration.bNumInterfaces = 2;
    NewDevice(nullptr);
    assert(selected == -1);
    interfaces[1] = {2, 2};
    NewDevice(nullptr);
    assert(selected == 1);
    interfaces[0] = {2, 2};
    selected = -1;
    NewDevice(nullptr);
    assert(selected == -1);
    descriptor = {0x1a86, 0x55d3};
    interfaces[0] = {255, 0};
    configuration.bNumInterfaces = 1;
    NewDevice(nullptr);
    assert(selected == 0);
    live = true;
    uint8_t sample = 0;
    Receive(&sample, 1, nullptr);
    assert(live);
    full = true;
    Receive(&sample, 1, nullptr);
    assert(!live);
    live = true;
    cdc_acm_host_dev_event_data_t event{CDC_ACM_HOST_DEVICE_DISCONNECTED};
    OnEvent(&event, nullptr);
    assert(!live);
    peripheral::Discovery core(500);
    live = true;
    uint64_t connection = 10;
    Session(nullptr, core, connection);
    assert((negotiations == std::vector<uint64_t>{11, 12}));
    assert(connection == 12 && acceptance::lines == 1 && resets == 1 && Now() == 1520);
    assert(!live && !core.Connected() && !client);
    RegisterPeripheralTools();
    auto& tools = McpServer::GetInstance().tools;
    assert(tools.size() == 6);
    for (auto key :
         {"get_info", "get_capabilities", "get_status", "invoke", "execute_sequence", "stop"}) {
        auto result = tools.at(std::string("self.peripheral.") + key)({});
        assert(result.find("rejected") != std::string::npos);
        if (std::string(key) == "stop") {
            assert(result.find("\"stopSent\":false") != std::string::npos);
            assert(result.find("\"stopped\":null") != std::string::npos);
        }
    }
    CheckFirstStatus(tools.at("self.peripheral.get_status"));
    assert(frames == 2);
}
