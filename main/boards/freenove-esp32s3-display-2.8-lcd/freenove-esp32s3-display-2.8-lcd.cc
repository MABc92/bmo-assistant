#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>

#include <wifi_station.h>
#include "wifi_board.h"
#include "codecs/es8311_audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "adc_battery_monitor.h"
#include "bmo_assistant.h"
#include "bmo_boot.h"
#include "bmo_games.h"
#include "bmo_menu.h"
#include "bmo_clock.h"
#include "bmo_subtitle.h"

#include <esp_log.h>
#include <cstring>
#include <cstdlib>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <driver/sdmmc_host.h>
#include <driver/sdmmc_types.h>

#include "led/single_led.h"
#include "system_reset.h"
#include "esp_lcd_ili9341.h"

#define TAG "BmoBoard"

// Noto Sans 20 px with full Russian letters (the built-in font lacks e.g. Э and Ё).
// Generated into bmo_font_20.c (see CMakeLists.txt: it must be listed in SOURCES).
extern "C" const lv_font_t font_bmo_20;

// BMO screen: the face fills the whole screen, the status bar at the top is hidden.
// The bottom line stays (it shows the hotspot name during Wi-Fi setup).
class BmoDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    void SetupUI() override {
        SpiLcdDisplay::SetupUI();
        {
            DisplayLockGuard lock(this);
            lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(0x6BD4B5), 0);
            if (container_ != nullptr) {
                lv_obj_set_style_bg_color(container_, lv_color_hex(0x6BD4B5), 0);
            }
            if (top_bar_ != nullptr) {
                lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
            }
            if (status_bar_ != nullptr) {
                lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
            }
            // Subtitles: wrap long text onto several lines instead of scrolling one line
            if (bottom_bar_ != nullptr) {
                lv_obj_set_height(bottom_bar_, LV_SIZE_CONTENT);
                lv_obj_set_style_pad_all(bottom_bar_, 4, 0);
            }
            if (chat_message_label_ != nullptr) {
                lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_WRAP);
                lv_obj_set_style_text_font(chat_message_label_, &font_bmo_20, 0);
            }
            // No Xiaozhi robot logo on the BMO face
            if (emoji_label_ != nullptr) {
                lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
            }
        }
        // Загрузочный экран BIOS: чёрный фон, зелёные строки самопроверки; висит до приветствия
        BmoBoot::Start();
        // Игры рисуют напрямую в контроллер дисплея (без LVGL) — даём им выход на панель
        BmoGames::SetRawFlusher([this](const uint16_t* b, int x0, int y0, int x1, int y1) {
            this->GameFlush(b, x0, y0, x1, y1);
        });
        // The backlight was off so the user would not see the white boot screen: light it up
        // only now, when the BIOS screen is already on the panel.
        Board::GetInstance().GetBacklight()->SetBrightness(100);
    }

    // Прямая выгрузка кадра в контроллер дисплея (игры). Блокировка дисплея
    // уже удерживается вызывающим — LVGL в это время спит.
    void GameFlush(const uint16_t* buf, int x0, int y0, int x1, int y1) {
        esp_lcd_panel_draw_bitmap(panel_, x0, y0, x1, y1, buf);
    }

    // The face and the subtitle are replaced by big digits while BMO says the time or shows the volume:
    // SetEmotion("clock:2222") and SetEmotion("num:7") show them, any other emotion takes them away
    bool SetEmotion(const char* emotion) override {
        BmoBoot::Hide();  // первая настоящая эмоция снимает экран загрузки
        if (strncmp(emotion, "clock:", 6) == 0 && strlen(emotion) >= 10) {
            DisplayLockGuard lock(this);
            clock_.ShowTime(emotion + 6, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            return true;
        }
        // Ночные часы: белые цифры на чёрном (показывает цепочка засыпания)
        if (strncmp(emotion, "nightclock:", 11) == 0 && strlen(emotion) >= 15) {
            DisplayLockGuard lock(this);
            clock_.ShowTimeNight(emotion + 11, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            return true;
        }
        if (strncmp(emotion, "num:", 4) == 0) {
            DisplayLockGuard lock(this);
            clock_.ShowNumber(atoi(emotion + 4), DISPLAY_WIDTH, DISPLAY_HEIGHT);
            return true;
        }
        {
            DisplayLockGuard lock(this);
            clock_.Hide();
            if (strcmp(emotion, "talking") == 0) {
                subtitle_.Start();  // a text taller than the screen moves along with the voice
            }
            // The base class may show the boot logo when the chat is cleared - keep it off the face
            if (emoji_label_ != nullptr) {
                lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
            }
        }
        return SpiLcdDisplay::SetEmotion(emotion);
    }

    // The bar grows with the text: keep it glued to the bottom edge
    void SetChatMessage(const char* role, const char* content) override {
        BmoBoot::Hide();  // первое сообщение (в т.ч. экран настройки Wi-Fi) снимает загрузку
        SpiLcdDisplay::SetChatMessage(role, content);
        DisplayLockGuard lock(this);
        if (bottom_bar_ != nullptr && chat_message_label_ != nullptr) {
            subtitle_.Layout(bottom_bar_, chat_message_label_, DISPLAY_HEIGHT);
        }
    }

    void ClearChatMessages() override {
        {
            DisplayLockGuard lock(this);
            subtitle_.Stop();
        }
        SpiLcdDisplay::ClearChatMessages();
    }

private:
    BmoSubtitle subtitle_;
    BmoClock clock_;
};

class FreenoveESP32S3Display : public WifiBoard {
private:
    Button boot_button_;
    LcdDisplay *display_;
    i2c_master_bus_handle_t codec_i2c_bus_;
    AdcBatteryMonitor* adc_battery_monitor_;

    void InitializeBatteryMonitor() {
        adc_battery_monitor_ = new AdcBatteryMonitor(ADC_UNIT_1, ADC_CHANNEL_8, 200000, 200000, GPIO_NUM_NC);
    }

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = AUDIO_CODEC_I2C_NUM,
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
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &codec_i2c_bus_));
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_PIN;
        buscfg.miso_io_num = DISPLAY_MIS0_PIN;
        buscfg.sclk_io_num = DISPLAY_SCK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto &bmo = BmoAssistant::Instance();
            if (bmo.IsStarted()) {
                bmo.OnButton();
                return;
            }
            auto &app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
            }
            app.ToggleChatState();
        });

        // Demo: a long press cycles the faces (only before the assistant starts)
        boot_button_.OnLongPress([this]() {
            if (BmoAssistant::Instance().IsStarted()) {
                return;
            }
            static const char* faces[] = {"neutral", "thinking", "talking", "happy"};
            static int idx = 0;
            idx = (idx + 1) % 4;
            ESP_LOGI(TAG, "Demo face: %s", faces[idx]);
            display_->SetEmotion(faces[idx]);
        });
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = DISPLAY_SPI_SCLK_HZ;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_SPI_HOST, &io_config, &panel_io));

        ESP_LOGD(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io, &panel_config, &panel));
        ESP_LOGI(TAG, "Install LCD driver ILI9341");
        esp_lcd_panel_reset(panel);

        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        display_ = new BmoDisplay(panel_io, panel,
            DISPLAY_WIDTH, DISPLAY_HEIGHT,
            DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
            DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeTools() {
    }

    // MicroSD (музыка будильника /sdcard/alarm.mp3). Без карты — просто предупреждение в лог.
    void InitializeSdCard() {
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.clk = GPIO_NUM_38;
        slot.cmd = GPIO_NUM_40;
        slot.d0 = GPIO_NUM_39;
        slot.d1 = GPIO_NUM_41;
        slot.d2 = GPIO_NUM_48;
        slot.d3 = GPIO_NUM_47;
        slot.width = 4;
        slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
        esp_vfs_fat_sdmmc_mount_config_t mount_config = {
            .format_if_mount_failed = false,
            .max_files = 5,
            .allocation_unit_size = 16 * 1024,
        };
        sdmmc_card_t* card = nullptr;
        esp_err_t err = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mount_config, &card);
        BmoBoot::SetSdMounted(err == ESP_OK);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "SD card mounted: %llu MB",
                     ((uint64_t)card->csd.capacity * card->csd.sector_size) / (1024 * 1024));
        } else {
            ESP_LOGW(TAG, "SD card not mounted (%s) — музыка будильника недоступна", esp_err_to_name(err));
        }
    }

public:
    FreenoveESP32S3Display(): boot_button_(BOOT_BUTTON_GPIO)
    {
        InitializeI2c();
        InitializeBatteryMonitor();
        InitializeSpi();
        InitializeLcdDisplay();
        InitializeButtons();
        InitializeTools();
        InitializeSdCard();
        // Кнопки корпуса: драйвер PCF8574 и задача меню (зелёная = меню, долго = mute микрофона)
        BmoMenu::Start(codec_i2c_bus_);
        // «Пик» самотеста, как у старого ПК: звуковой кодек оживает примерно через 0,7 с
        xTaskCreate([](void*) {
            vTaskDelay(pdMS_TO_TICKS(900));
            BmoTts::Beep(1, 1000, 60, 0);
            vTaskDelete(nullptr);
        }, "bmo_post", 3072, nullptr, 2, nullptr);
        // Keep the backlight off until SetupUI has painted the green face (no white Xiaozhi splash)
        GetBacklight()->SetBrightness(0);
    }

    virtual Led *GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    virtual AudioCodec* GetAudioCodec() override {
        static Es8311AudioCodec audio_codec(codec_i2c_bus_, AUDIO_CODEC_I2C_NUM,
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN, AUDIO_CODEC_PA_PIN,
            AUDIO_CODEC_ES8311_ADDR, true, true);
        return &audio_codec;
    }

    virtual Display *GetDisplay() override { return display_; }

    virtual Backlight *GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual bool GetBatteryLevel(int &level, bool& charging, bool& discharging) override {
        charging = adc_battery_monitor_->IsCharging();
        discharging = adc_battery_monitor_->IsDischarging();
        level = adc_battery_monitor_->GetBatteryLevel();
        return true;
    }
};

DECLARE_BOARD(FreenoveESP32S3Display);
