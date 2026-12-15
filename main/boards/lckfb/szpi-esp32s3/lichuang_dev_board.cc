#include "wifi_board.h"
#include "codecs/dummy_audio_codec.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "press_to_talk_mcp_tool.h"

#include <esp_log.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "LichuangDevBoard"

// PCA9557 (8-bit I/O expander) on I2C0: SDA=GPIO1, SCL=GPIO2, address 0x19
#define PCA9557_I2C_ADDR      0x19
#define PCA9557_REG_INPUT     0x00
#define PCA9557_REG_OUTPUT    0x01
#define PCA9557_REG_POLARITY  0x02
#define PCA9557_REG_CONFIG    0x03

// PCA9557 bit assignments (LCKFB SZPI ESP32-S3):
//   P0 = LCD_CS (active low)
//   P1 = PA_EN (NS4150B amplifier enable)
//   P2 = DVP_PWDN (camera power-down, active high)
#define PCA9557_OUTPUT_LCD_CS_HIGH 0x01
#define PCA9557_OUTPUT_AMP_EN      0x02
#define PCA9557_OUTPUT_DVP_PWDN    0x04

// LCD SPI pins (ST7789): MOSI=GPIO40, SCLK=GPIO41, DC=GPIO39, CS via PCA9557 IO0
#define LCD_SPI_HOST          SPI3_HOST
#define LCD_PIN_MOSI          GPIO_NUM_40
#define LCD_PIN_SCLK          GPIO_NUM_41
#define LCD_PIN_DC            GPIO_NUM_39
#define LCD_SPI_CLOCK_HZ      (80 * 1000 * 1000)
#define LCD_STRIP_LINES       20

class LichuangDevBoard : public WifiBoard {
private:
    struct LcdContext {
        esp_lcd_panel_handle_t panel;
    };

    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2c_master_dev_handle_t pca_dev_ = nullptr;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    LcdContext lcd_ctx_ = {};
    Button boot_button_;
    PressToTalkMcpTool* press_to_talk_tool_ = nullptr;

    static esp_err_t WriteReg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value) {
        uint8_t data[2] = {reg, value};
        return i2c_master_transmit(dev, data, sizeof(data), 100);
    }

    static esp_err_t ReadRegs(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* buf, size_t len) {
        return i2c_master_transmit_receive(dev, &reg, 1, buf, len, 100);
    }

    static void LcdTask(void* arg) {
        auto* ctx = static_cast<LcdContext*>(arg);
        const int strip_pixels = DISPLAY_WIDTH * LCD_STRIP_LINES;
        auto* buf = static_cast<uint16_t*>(heap_caps_malloc(
            strip_pixels * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        if (!buf) {
            ESP_LOGE(TAG, "Failed to allocate LCD strip buffer");
            vTaskDelete(nullptr);
            return;
        }

        const uint16_t colors[] = {0xF800, 0x07E0, 0x001F, 0xFFFF, 0x0000};
        const char* color_names[] = {"red", "green", "blue", "white", "black"};
        size_t color_index = 0;

        while (true) {
            uint16_t color = colors[color_index];
            uint16_t swapped = static_cast<uint16_t>((color >> 8) | (color << 8));
            for (int i = 0; i < strip_pixels; ++i) {
                buf[i] = swapped;
            }

            esp_err_t err = ESP_OK;
            for (int y = 0; y < DISPLAY_HEIGHT && err == ESP_OK; y += LCD_STRIP_LINES) {
                int end = y + LCD_STRIP_LINES;
                if (end > DISPLAY_HEIGHT) {
                    end = DISPLAY_HEIGHT;
                }
                err = esp_lcd_panel_draw_bitmap(ctx->panel, 0, y, DISPLAY_WIDTH, end, buf);
            }
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "LCD fill %s (0x%04X) %dx%d OK",
                         color_names[color_index], color, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            } else {
                ESP_LOGW(TAG, "LCD draw failed: %s", esp_err_to_name(err));
            }

            color_index = (color_index + 1) % (sizeof(colors) / sizeof(colors[0]));
            vTaskDelay(pdMS_TO_TICKS(2000));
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

    bool AddDevice(uint8_t addr, i2c_master_dev_handle_t* out) {
        i2c_device_config_t dev_cfg = {};
        dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        dev_cfg.device_address = addr;
        dev_cfg.scl_speed_hz = 100000;
        return i2c_master_bus_add_device(i2c_bus_, &dev_cfg, out) == ESP_OK;
    }

    void ResetBus() {
        esp_err_t err = i2c_master_bus_reset(i2c_bus_);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "I2C bus reset failed: %s", esp_err_to_name(err));
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    void InitializePca9557() {
        int attempt = 0;
        while (true) {
            attempt++;
            i2c_master_dev_handle_t dev = nullptr;
            if (i2c_master_probe(i2c_bus_, PCA9557_I2C_ADDR, 100) == ESP_OK &&
                AddDevice(PCA9557_I2C_ADDR, &dev)) {
                uint8_t in = 0, out = 0, config = 0;
                esp_err_t err = ReadRegs(dev, PCA9557_REG_INPUT, &in, 1);
                if (err == ESP_OK) err = ReadRegs(dev, PCA9557_REG_OUTPUT, &out, 1);
                if (err == ESP_OK) err = ReadRegs(dev, PCA9557_REG_CONFIG, &config, 1);

                // P0/P1/P2 outputs; LCD_CS high (deselected), PA_EN=0, camera powered down
                uint8_t init_out = PCA9557_OUTPUT_LCD_CS_HIGH | PCA9557_OUTPUT_DVP_PWDN;
                if (err == ESP_OK) err = WriteReg(dev, PCA9557_REG_OUTPUT, init_out);
                if (err == ESP_OK) err = WriteReg(dev, PCA9557_REG_CONFIG, 0xf8);
                if (err == ESP_OK) {
                    uint8_t new_out = 0, new_config = 0;
                    if (ReadRegs(dev, PCA9557_REG_OUTPUT, &new_out, 1) == ESP_OK &&
                        ReadRegs(dev, PCA9557_REG_CONFIG, &new_config, 1) == ESP_OK) {
                        ESP_LOGI(TAG, "PCA9557 @ 0x%02X init OK (before: in=0x%02X out=0x%02X cfg=0x%02X; after: out=0x%02X cfg=0x%02X, LCD_CS=1 PA_EN=0 DVP_PWDN=1)",
                                 PCA9557_I2C_ADDR, in, out, config, new_out, new_config);
                    }
                    pca_dev_ = dev;
                    return;
                }
                ESP_LOGW(TAG, "PCA9557 @ 0x%02X access failed: %s",
                         PCA9557_I2C_ADDR, esp_err_to_name(err));
                i2c_master_bus_rm_device(dev);
            }
            if (attempt == 1) {
                ESP_LOGI(TAG, "I2C idle levels: SDA=%d SCL=%d",
                         gpio_get_level(AUDIO_CODEC_I2C_SDA_PIN),
                         gpio_get_level(AUDIO_CODEC_I2C_SCL_PIN));
            }
            ResetBus();
            ESP_LOGW(TAG, "PCA9557 not detected (attempt %d), retrying in 1000 ms...", attempt);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    void InitializeBacklight() {
        // Backlight on this board is active low (GPIO42 low = on).
        // Drive it as a plain GPIO output first to rule out PWM/polarity issues.
        gpio_config_t io_cfg = {};
        io_cfg.pin_bit_mask = 1ULL << DISPLAY_BACKLIGHT_PIN;
        io_cfg.mode = GPIO_MODE_OUTPUT;
        io_cfg.pull_up_en = GPIO_PULLUP_DISABLE;
        io_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_cfg.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io_cfg));
        ESP_ERROR_CHECK(gpio_set_level(DISPLAY_BACKLIGHT_PIN, 0));
        ESP_LOGI(TAG, "LCD backlight on GPIO%d driven low, level=%d",
                 DISPLAY_BACKLIGHT_PIN, gpio_get_level(DISPLAY_BACKLIGHT_PIN));
    }

    void InitializeSpi() {
        spi_bus_config_t bus_cfg = {};
        bus_cfg.mosi_io_num = LCD_PIN_MOSI;
        bus_cfg.miso_io_num = GPIO_NUM_NC;
        bus_cfg.sclk_io_num = LCD_PIN_SCLK;
        bus_cfg.quadwp_io_num = GPIO_NUM_NC;
        bus_cfg.quadhd_io_num = GPIO_NUM_NC;
        bus_cfg.max_transfer_sz = DISPLAY_WIDTH * LCD_STRIP_LINES * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO));
    }

    void InitializeLcd() {
        esp_lcd_panel_io_spi_config_t io_cfg = {};
        io_cfg.cs_gpio_num = GPIO_NUM_NC;  // LCD_CS is controlled via PCA9557 IO0
        io_cfg.dc_gpio_num = LCD_PIN_DC;
        io_cfg.spi_mode = 2;
        io_cfg.pclk_hz = LCD_SPI_CLOCK_HZ;
        io_cfg.trans_queue_depth = 10;
        io_cfg.lcd_cmd_bits = 8;
        io_cfg.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_SPI_HOST, &io_cfg, &panel_io_));

        esp_lcd_panel_dev_config_t panel_cfg = {};
        panel_cfg.reset_gpio_num = GPIO_NUM_NC;
        panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_cfg.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io_, &panel_cfg, &panel_));

        esp_lcd_panel_reset(panel_);

        // Select LCD by pulling LCD_CS (PCA9557 IO0) low, then run panel init
        esp_err_t pca_err = WriteReg(pca_dev_, PCA9557_REG_OUTPUT,
                                     PCA9557_OUTPUT_DVP_PWDN);
        uint8_t out = 0;
        if (pca_err == ESP_OK) {
            pca_err = ReadRegs(pca_dev_, PCA9557_REG_OUTPUT, &out, 1);
        }
        if (pca_err == ESP_OK) {
            ESP_LOGI(TAG, "PCA9557 LCD_CS (IO0) asserted low OK (output=0x%02X)", out);
        } else {
            ESP_LOGW(TAG, "PCA9557 LCD_CS assert failed: %s", esp_err_to_name(pca_err));
            ResetBus();
        }

        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, true));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_, DISPLAY_SWAP_XY));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        InitializeBacklight();

        lcd_ctx_.panel = panel_;
        if (xTaskCreate(LcdTask, "lcd_task", 5120, &lcd_ctx_, 5, nullptr) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create LCD task");
        }
        ESP_LOGI(TAG, "ST7789 LCD init OK");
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
        ESP_LOGI(TAG, "Peripheral init: PCA9557 (LCD_CS) -> ST7789 LCD on SPI3 (other I2C devices disabled)");
        InitializeI2c();
        InitializePca9557();
        InitializeSpi();
        InitializeLcd();
        InitializeButtons();
        InitializeTools();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static DummyAudioCodec audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE);
        return &audio_codec;
    }
};

DECLARE_BOARD(LichuangDevBoard);
