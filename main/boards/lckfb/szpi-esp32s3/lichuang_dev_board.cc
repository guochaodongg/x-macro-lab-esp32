#include "wifi_board.h"
#include "codecs/dummy_audio_codec.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "press_to_talk_mcp_tool.h"
#include "vl53l0x.h"

#include <esp_log.h>
#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "LichuangDevBoard"

#define TOF_I2C_ADDRESS 0x29

class LichuangDevBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    Vl53l0x* tof_ = nullptr;
    Button boot_button_;
    PressToTalkMcpTool* press_to_talk_tool_ = nullptr;

    static void TofTask(void* arg) {
        auto* tof = static_cast<Vl53l0x*>(arg);
        while (true) {
            bool ok = false;
            uint16_t distance_mm = tof->ReadRangeSingleMillimeters(&ok);
            if (ok) {
                ESP_LOGI(TAG, "TOF distance: %u mm", static_cast<unsigned>(distance_mm));
            } else {
                ESP_LOGW(TAG, "TOF read failed");
            }
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeTof() {
        // J1 connector pinout:
        //   pin1 = IO2_I2C_SCL (GPIO2)
        //   pin2 = IO1_I2C_SDA (GPIO1)
        //   pin3 = GND
        //   pin4 = 3V3
        //   pin5 = VBUS (5V, not used by VL53LDK module)
        ESP_LOGI(TAG, "J1 I2C: SCL=GPIO%d(pin1), SDA=GPIO%d(pin2), GND=pin3, 3V3=pin4",
                 AUDIO_CODEC_I2C_SCL_PIN, AUDIO_CODEC_I2C_SDA_PIN);
        tof_ = new Vl53l0x(i2c_bus_, TOF_I2C_ADDRESS);

        int attempt = 0;
        while (true) {
            attempt++;
            if (tof_->Init()) {
                ESP_LOGI(TAG, "VL53L0X init OK (addr=0x%02X)", TOF_I2C_ADDRESS);
                break;
            }
            if (attempt == 1) {
                ESP_LOGI(TAG, "I2C idle levels: SDA=%d SCL=%d",
                         gpio_get_level(AUDIO_CODEC_I2C_SDA_PIN),
                         gpio_get_level(AUDIO_CODEC_I2C_SCL_PIN));
            }
            ESP_LOGW(TAG, "VL53L0X not ready (attempt %d), retrying in 1000 ms...", attempt);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }

        if (xTaskCreate(TofTask, "tof_task", 4096, tof_, 5, nullptr) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create TOF task");
        }
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            if (!press_to_talk_tool_ || !press_to_talk_tool_->IsPressToTalkEnabled()) {
                app.ToggleChatState();
            }
        });
    }

    void InitializeTools() {
        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.system.reconfigure_wifi",
            "End this conversation and enter WiFi configuration mode.\n"
            "**CAUTION** You must ask the user to confirm this action.",
            PropertyList(), [this](const PropertyList& properties) {
                EnterWifiConfigMode();
                return true;
            });
    }

public:
    LichuangDevBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        ESP_LOGI(TAG, "Peripheral init: VL53L0X TOF via J1 (QMI8658A disabled)");
        InitializeI2c();
        InitializeTof();
        InitializeButtons();
        InitializeTools();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static DummyAudioCodec audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE);
        return &audio_codec;
    }
};

DECLARE_BOARD(LichuangDevBoard);
