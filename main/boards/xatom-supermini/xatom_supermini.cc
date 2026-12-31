#include "wifi_board.h"

#include <esp_wifi.h>

#include <cstring>

#include "application.h"
#include "button.h"
#include "codecs/no_audio_codec.h"
#include "config.h"
#include "mcp_server.h"
#include "xtank_usb.h"
#ifdef XATOM_DIAG_PEER
#include "xtank_bench.h"
#endif

// esp-wifi-connect 4.0 creates an open AP with no passphrase option.
// Set WPA2 before the AP starts, leaving the phone's station settings untouched.
extern "C" esp_err_t __real_esp_wifi_set_config(wifi_interface_t interface, wifi_config_t* config);
extern "C" esp_err_t __wrap_esp_wifi_set_config(wifi_interface_t interface, wifi_config_t* config) {
    if (interface == WIFI_IF_AP && config && config->ap.authmode == WIFI_AUTH_OPEN) {
        constexpr char kSetupPassword[] = "88888888";
        std::memcpy(config->ap.password, kSetupPassword, sizeof(kSetupPassword));
        config->ap.authmode = WIFI_AUTH_WPA2_PSK;
        config->ap.max_connection = 1;
    }
    return __real_esp_wifi_set_config(interface, config);
}

class XAtomSuperMini : public WifiBoard {
private:
    Button lid_{LID_BUTTON_GPIO};
    Button boot_{BOOT_BUTTON_GPIO};

public:
    XAtomSuperMini() {
        McpServer::GetInstance().AddTool(
            "self.xtank.get_status",
            "查询 XTank 坦克底盘是否连接、左右履带速度目标、是否停稳、轮速故障和航向就绪状态。"
            "只读，不能控制车辆。状态未知时不要推测。",
            PropertyList(), [](const PropertyList&) -> ReturnValue { return xtank::GetStatus(); });
        McpServer::GetInstance().AddTool(
            "self.xtank.get_diagnostics",
            "只读查询坦克点动记录、动作未执行或提前结束原因、停车回执和 USB 断连统计。"
            "按时间报告最新相关事件，不猜测原因，不得补发动作。",
            PropertyList(),
            [](const PropertyList&) -> ReturnValue { return xtank::GetDiagnostics(); });
        McpServer::GetInstance().AddTool(
            "self.xtank.jog",
            "只在用户本轮明确要求坦克前进、后退、左转或右转时调用一次。direction "
            "仅填前进、后退、左转、右转。"
            "固定低速点动 600 毫秒。受理不代表已移动，失败时只说明一次原因，不要要求用户授权。"
            "禁止重复、连续驾驶、组合动作、提问、否定和转述。不会自动重试。",
            PropertyList({Property("direction", kPropertyTypeString).SetMaxLength(12)}),
            [](const PropertyList& args, const McpRequestContext& context) -> ToolResult {
                const auto state = Application::GetInstance().GetDeviceState();
                return xtank::Jog(args["direction"].value<std::string>(), context.received_us,
                                  state == kDeviceStateListening || state == kDeviceStateSpeaking);
            });
        McpServer::GetInstance().AddTool(
            "self.xtank.stop", "停车、停止、取消动作时立即调用，不要求先查询。", PropertyList(),
            [](const PropertyList&) -> ReturnValue {
                return std::string(xtank::Stop()
                                       ? "已请求停车，尚未确认停稳。"
                                       : "已取消点动，底盘未连接或尚未就绪，无法确认停车。");
            });
        xtank::StartUsb();

        auto toggle = []() { Application::GetInstance().ToggleChatState(); };
        lid_.OnPressDown([]() { xtank::LidPressed(true); });
        lid_.OnPressUp([]() { xtank::LidPressed(false); });
        lid_.OnClick(toggle);
        boot_.OnClick(toggle);
        lid_.OnLongPress(
            [this]() { Application::GetInstance().Schedule([this]() { EnterWifiConfigMode(); }); });
    }

#ifdef XATOM_DIAG_PEER
    void StartNetwork() override {
        WifiBoard::StartNetwork();
        xtank::StartBench();
    }
#endif

    void OnVoiceChannel(bool open) override { xtank::VoiceChannel(open); }
    void OnVoiceActivity(bool speaking) override {
        if (Application::GetInstance().GetDeviceState() == kDeviceStateListening) {
            xtank::VoiceActivity(speaking);
        }
    }
    void OnVoiceTranscript(const char* text) override { xtank::Transcript(text); }

    AudioCodec* GetAudioCodec() override {
        static NoAudioCodecDuplex codec(AUDIO_SAMPLE_RATE, AUDIO_SAMPLE_RATE, AUDIO_I2S_GPIO_BCLK,
                                        AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
        return &codec;
    }
};

DECLARE_BOARD(XAtomSuperMini);
