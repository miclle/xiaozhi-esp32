// Drive the board's real callbacks with host doubles. The host USB installer
// must never run when the PC boot check succeeds.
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
static int frames = 0, deletes = 0;
static bool full = false;
int64_t esp_timer_get_time() { return now_us; }
uint32_t esp_random() { return 11; }
bool usb_serial_jtag_is_connected() { return true; }
int pdMS_TO_TICKS(int n) { return n / 10; }
int xQueueSend(...) { return !full; }
void xQueueReset(...) {}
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
static void CheckViewDuringWrite();
int cdc_acm_host_data_tx_blocking(void*, const uint8_t* data, size_t n, int) {
    assert(n && data[0] == 0x7e && data[n - 1] == 0x7e);
    assert(std::string(reinterpret_cast<const char*>(data), n).find("device.negotiate") !=
           std::string::npos);
    CheckViewDuringWrite();
    ++frames;
    return 0;
}
void vTaskDelay(int) {}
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
    Property(const char*, int, std::string = {}) {}
    Property& SetMaxLength(unsigned) { return *this; }
    template <class T>
    T value() const {
        return {};
    }
};
struct PropertyList {
    static PropertyList Strict(std::vector<Property> = {}) { return {}; }
    Property operator[](const char* name) const { return {name, 1}; }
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

#include "peripheral_usb.cc"

static void CheckViewDuringWrite() {
    std::thread reader([] {
        std::unique_lock lock(view, std::try_to_lock);
        assert(lock.owns_lock());
    });
    reader.join();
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
    Session(nullptr, core, 10);
    assert(frames == 1 && !core.Connected() && !client);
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
    assert(frames == 1);
}
