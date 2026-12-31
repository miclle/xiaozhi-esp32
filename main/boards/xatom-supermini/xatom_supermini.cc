#include "wifi_board.h"

#include <esp_wifi.h>

#include <cstring>

#include "application.h"
#include "button.h"
#include "codecs/no_audio_codec.h"
#include "config.h"
#include "mcp_server.h"
#include "peripheral_usb.h"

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
        RegisterPeripheralTools();
        StartPeripheralUsb();

        auto toggle = []() { Application::GetInstance().ToggleChatState(); };
        lid_.OnClick(toggle);
        boot_.OnClick(toggle);
        lid_.OnLongPress(
            [this]() { Application::GetInstance().Schedule([this]() { EnterWifiConfigMode(); }); });
    }

    AudioCodec* GetAudioCodec() override {
        static NoAudioCodecDuplex codec(AUDIO_SAMPLE_RATE, AUDIO_SAMPLE_RATE, AUDIO_I2S_GPIO_BCLK,
                                        AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
        return &codec;
    }
};

DECLARE_BOARD(XAtomSuperMini);
