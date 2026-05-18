#include "wifi_board.h"
#include "cores3_audio_codec.h"
#include "display/lcd_display.h"
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
#include "display/emote_display.h"
#endif
#include "application.h"
#include "config.h"
#include "power_save_timer.h"
#include "i2c_device.h"

#include <esp_log.h>
#include <driver/i2c_master.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_ili9341.h>
#include <esp_timer.h>
#include "esp_video.h"

#include "PY32IOExpander_Class.hpp"
#include "stackchan_motion.h"
#include "stackchan_rgb_led.h"

#define TAG "StackchanBoard"

// Stack-chan local AXP2101 driver. Same rationale as Ft6336 below --
// the framework's I2cDevice::ReadReg wraps the txn in ESP_ERROR_CHECK
// and aborts the firmware on a single ESP_ERR_TIMEOUT. Under the
// AgoraESP32S3 datastream agent (commit 3ca911c) the LVGL status-bar
// battery poll hits Axp2101::GetBatteryLevel while the bus is mid-burst
// from codec / emote / LED traffic, and after ~30 s of conversation
// the framework aborts with the trace
//   I2cDevice::ReadReg -> Axp2101::GetBatteryLevel ->
//   StackchanBoard::GetBatteryLevel -> LvglDisplay::UpdateStatusBar.
// The previous "No datastream" agent (0054d95) masked this because
// there was no datastream-driven render load.
//
// We own the I2C device handle directly and treat ESP_ERR_TIMEOUT as
// "skip this txn, use the last good value". For the read methods we
// cache last_charge_dir_ and last_battery_level_ so the status bar
// renders the previous value through a contention window instead of
// crashing. SetBrightness / PowerOff are write-mostly; on timeout we
// log and return rather than abort.
class Pmic {
public:
    Pmic(i2c_master_bus_handle_t i2c_bus, uint8_t addr) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addr,
            .scl_speed_hz = 400000,
        };
        ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c_bus, &dev_cfg, &i2c_dev_));

        // Power init -- same ladder as the previous I2cDevice-based ctor.
        // Boot-time only; if the bus is contended this early we surface
        // it via the log but keep going.
        uint8_t data = 0;
        if (ReadRegGraceful(0x90, data) == ESP_OK) {
            data |= 0b10110100;
            WriteRegGraceful(0x90, data);
        }
        WriteRegGraceful(0x99, (0b11110 - 5));
        WriteRegGraceful(0x97, (0b11110 - 2));
        WriteRegGraceful(0x69, 0b00110101);
        WriteRegGraceful(0x30, 0b111111);
        WriteRegGraceful(0x90, 0xBF);
        WriteRegGraceful(0x94, 33 - 5);
        WriteRegGraceful(0x95, 33 - 5);
    }

    bool IsCharging() {
        UpdateChargeDirection();
        return last_charge_dir_ == 1;
    }

    bool IsDischarging() {
        UpdateChargeDirection();
        return last_charge_dir_ == 2;
    }

    int GetBatteryLevel() {
        uint8_t value = 0;
        if (ReadRegGraceful(0xA4, value) == ESP_OK) {
            last_battery_level_ = value;
        }
        return last_battery_level_;
    }

    void PowerOff() {
        uint8_t value = 0;
        if (ReadRegGraceful(0x10, value) != ESP_OK) {
            ESP_LOGW(TAG, "PowerOff: read 0x10 skipped, abort shutdown");
            return;
        }
        WriteRegGraceful(0x10, value | 0x01);
    }

    void SetBrightness(uint8_t brightness) {
        brightness = ((brightness + 641) >> 5);
        WriteRegGraceful(0x99, brightness);
    }

private:
    void UpdateChargeDirection() {
        uint8_t value = 0;
        if (ReadRegGraceful(0x01, value) == ESP_OK) {
            last_charge_dir_ = (value & 0b01100000) >> 5;
        }
    }

    esp_err_t ReadRegGraceful(uint8_t reg, uint8_t& out_value) {
        uint8_t buf = 0;
        esp_err_t ret = i2c_master_transmit_receive(i2c_dev_, &reg, 1,
                                                     &buf, 1, 100);
        if (ret == ESP_OK) {
            out_value = buf;
        } else {
            ESP_LOGW(TAG, "AXP2101 ReadReg(0x%02X) skipped (%s)",
                     reg, esp_err_to_name(ret));
        }
        return ret;
    }

    esp_err_t WriteRegGraceful(uint8_t reg, uint8_t value) {
        uint8_t buf[2] = {reg, value};
        esp_err_t ret = i2c_master_transmit(i2c_dev_, buf, sizeof(buf), 100);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "AXP2101 WriteReg(0x%02X, 0x%02X) skipped (%s)",
                     reg, value, esp_err_to_name(ret));
        }
        return ret;
    }

    i2c_master_dev_handle_t i2c_dev_{};
    int last_charge_dir_ = 0;     // 0=neither, 1=charging, 2=discharging
    int last_battery_level_ = 0;
};

class CustomBacklight : public Backlight {
public:
    CustomBacklight(Pmic *pmic) : pmic_(pmic) {}

    void SetBrightnessImpl(uint8_t brightness) override {
        pmic_->SetBrightness(target_brightness_);
        brightness_ = target_brightness_;
    }

private:
    Pmic *pmic_;
};

class Aw9523 : public I2cDevice {
public:
    // Exanpd IO Init
    Aw9523(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        WriteReg(0x02, 0b00000111);  // P0
        WriteReg(0x03, 0b10001111);  // P1
        WriteReg(0x04, 0b00011000);  // CONFIG_P0
        WriteReg(0x05, 0b00001100);  // CONFIG_P1
        WriteReg(0x11, 0b00010000);  // GCR P0 port is Push-Pull mode.
        WriteReg(0x12, 0b11111111);  // LEDMODE_P0
        WriteReg(0x13, 0b11111111);  // LEDMODE_P1
    }

    void ResetAw88298() {
        ESP_LOGI(TAG, "Reset AW88298");
        WriteReg(0x02, 0b00000011);
        vTaskDelay(pdMS_TO_TICKS(10));
        WriteReg(0x02, 0b00000111);
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    void ResetIli9342() {
        ESP_LOGI(TAG, "Reset IlI9342");
        WriteReg(0x03, 0b10000001);
        vTaskDelay(pdMS_TO_TICKS(20));
        WriteReg(0x03, 0b10000011);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
};

// Stack-chan local FT6336 driver. Deliberately does NOT inherit from
// I2cDevice (main/boards/common/i2c_device.cc), because that class wraps
// every read in ESP_ERROR_CHECK and aborts the firmware on a single
// I2C timeout. On Stack-chan's heavily-loaded I2C bus (PY32 LED writes,
// audio codec init at state changes, AXP2101 battery polling, AW9523,
// AW88298, ES7210, ES8311 all on the same bus) a 100 ms read timeout
// from a 20 ms touch poll is the most common contention casualty, and
// aborting on it is too brittle for a real product. Same family as
// Spec Q#11 (display_weather framework I2C panic).
//
// Here we own the I2C device handle directly and treat ESP_ERR_TIMEOUT
// as "skip this poll, the next one in 20 ms will likely succeed". One
// or two missed polls per contention burst (30-60 ms of blindness) is
// imperceptible: a human tap lasts 50-200 ms and gets sampled multiple
// times before release.
class Ft6336 {
public:
    struct TouchPoint_t {
        int num = 0;
        int x = -1;
        int y = -1;
    };

    Ft6336(i2c_master_bus_handle_t i2c_bus, uint8_t addr) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addr,
            .scl_speed_hz = 400000,
        };
        ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c_bus, &dev_cfg, &i2c_dev_));

        // Best-effort chip-ID read. If the bus is already contended at
        // boot, skip the log line and carry on -- the device is still
        // operational, we just don't print its ID.
        uint8_t reg = 0xA3;
        uint8_t chip_id = 0;
        esp_err_t ret = i2c_master_transmit_receive(i2c_dev_, &reg, 1,
                                                    &chip_id, 1, 100);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "Get chip ID: 0x%02X", chip_id);
        } else {
            ESP_LOGW(TAG, "FT6336 chip-id read skipped (%s)",
                     esp_err_to_name(ret));
        }
    }

    void UpdateTouchPoint() {
        uint8_t reg = 0x02;
        uint8_t buf[6];
        esp_err_t ret = i2c_master_transmit_receive(i2c_dev_, &reg, 1,
                                                    buf, sizeof(buf), 100);
        if (ret != ESP_OK) {
            return;  // bus contended; skip this poll
        }
        tp_.num = buf[0] & 0x0F;
        tp_.x = ((buf[1] & 0x0F) << 8) | buf[2];
        tp_.y = ((buf[3] & 0x0F) << 8) | buf[4];
    }

    inline const TouchPoint_t& GetTouchPoint() const { return tp_; }

private:
    i2c_master_dev_handle_t i2c_dev_{};
    TouchPoint_t tp_;
};

class StackchanBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Pmic* pmic_;
    Aw9523* aw9523_;
    Ft6336* ft6336_;
    Display* display_;
    EspVideo* camera_;
    esp_timer_handle_t touchpad_timer_;
    PowerSaveTimer* power_save_timer_;
    m5::PY32IOExpander_Class* py32_ = nullptr;
    stackchan::StackchanMotion* motion_ = nullptr;
    stackchan::StackchanRgbLed* rgb_led_ = nullptr;

    void InitializePowerSaveTimer() {
        power_save_timer_ = new PowerSaveTimer(-1, 60, 300);
        power_save_timer_->OnEnterSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(true);
            GetBacklight()->SetBrightness(10);
        });
        power_save_timer_->OnExitSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(false);
            GetBacklight()->RestoreBrightness();
        });
        power_save_timer_->OnShutdownRequest([this]() {
            pmic_->PowerOff();
        });
        power_save_timer_->SetEnabled(true);
    }

    void InitializeI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = (i2c_port_t)1,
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

    void I2cDetect() {
        uint8_t address;
        printf("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f\r\n");
        for (int i = 0; i < 128; i += 16) {
            printf("%02x: ", i);
            for (int j = 0; j < 16; j++) {
                fflush(stdout);
                address = i + j;
                esp_err_t ret = i2c_master_probe(i2c_bus_, address, pdMS_TO_TICKS(200));
                if (ret == ESP_OK) {
                    printf("%02x ", address);
                } else if (ret == ESP_ERR_TIMEOUT) {
                    printf("UU ");
                } else {
                    printf("-- ");
                }
            }
            printf("\r\n");
        }
    }

    void InitializeAxp2101() {
        ESP_LOGI(TAG, "Init AXP2101");
        pmic_ = new Pmic(i2c_bus_, 0x34);
    }

    void InitializeAw9523() {
        ESP_LOGI(TAG, "Init AW9523");
        aw9523_ = new Aw9523(i2c_bus_, 0x58);
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    void InitializePy32() {
        // PY32L020 can take up to ~1.2 s after VBUS to respond on I2C;
        // matches the retry pattern in m5stack/StackChan hal_io_expander.cpp.
        py32_ = new m5::PY32IOExpander_Class(i2c_bus_);
        const uint32_t deadline = (esp_timer_get_time() / 1000) + 1200;
        while ((esp_timer_get_time() / 1000) < deadline) {
            if (py32_->begin()) {
                ESP_LOGI(TAG, "PY32 ready");
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        ESP_LOGE(TAG, "PY32 begin timeout — motion + RGB will be disabled");
        delete py32_;
        py32_ = nullptr;
    }

    void InitializeMotion() {
        if (!py32_) {
            ESP_LOGW(TAG, "skipping motion init — no PY32");
            return;
        }
        motion_ = new stackchan::StackchanMotion(*py32_);
        if (!motion_->Start()) {
            ESP_LOGW(TAG, "motion Start() failed; servos disabled");
            delete motion_;
            motion_ = nullptr;
        }
    }

    void InitializeRgbLed() {
        if (!py32_) {
            ESP_LOGW(TAG, "skipping RGB LED init — no PY32");
            return;
        }
        rgb_led_ = new stackchan::StackchanRgbLed(*py32_);
        if (!rgb_led_->Start()) {
            ESP_LOGW(TAG, "RGB LED Start() failed; strip disabled");
            delete rgb_led_;
            rgb_led_ = nullptr;
        }
    }

    void PollTouchpad() {
        static bool was_touched = false;
        static int64_t touch_start_time = 0;
        const int64_t TOUCH_THRESHOLD_MS = 500;  // 触摸时长阈值，超过500ms视为长按

        ft6336_->UpdateTouchPoint();
        auto& touch_point = ft6336_->GetTouchPoint();

        // 检测触摸开始
        if (touch_point.num > 0 && !was_touched) {
            was_touched = true;
            touch_start_time = esp_timer_get_time() / 1000; // 转换为毫秒
            // Wake the screen on any touch, whether it ends up as a short
            // or long press. PowerSaveTimer dims the LCD via SetBrightness(10)
            // 60 s into idle; without this WakeUp(), OnExitSleepMode never
            // fires for a touch and the screen stays dim even after
            // ToggleChatState runs.
            if (power_save_timer_) {
                power_save_timer_->WakeUp();
            }
        } 
        // 检测触摸释放
        else if (touch_point.num == 0 && was_touched) {
            was_touched = false;
            int64_t touch_duration = (esp_timer_get_time() / 1000) - touch_start_time;
            
            // 只有短触才触发
            if (touch_duration < TOUCH_THRESHOLD_MS) {
                auto& app = Application::GetInstance();
                if (app.GetDeviceState() == kDeviceStateStarting) {
                    EnterWifiConfigMode();
                    return;
                }
                app.ToggleChatState();
            }
        }
    }

    void InitializeFt6336TouchPad() {
        ESP_LOGI(TAG, "Init FT6336");
        ft6336_ = new Ft6336(i2c_bus_, 0x38);
        
        // 创建定时器，20ms 间隔
        esp_timer_create_args_t timer_args = {
            .callback = [](void* arg) {
                StackchanBoard* board = (StackchanBoard*)arg;
                board->PollTouchpad();
            },
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "touchpad_timer",
            .skip_unhandled_events = true,
        };
        
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &touchpad_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(touchpad_timer_, 20 * 1000));
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = GPIO_NUM_37;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = GPIO_NUM_36;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeIli9342Display() {
        ESP_LOGI(TAG, "Init IlI9342");

        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = GPIO_NUM_3;
        io_config.dc_gpio_num = GPIO_NUM_35;
        io_config.spi_mode = 2;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        ESP_LOGD(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io, &panel_config, &panel));
        
        esp_lcd_panel_reset(panel);
        aw9523_->ResetIli9342();

        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, true);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        // Stack-chan was forked from m5stack-core-s3 which lets SpiLcdDisplay
        // do the panel power-on inside its own init. EmoteDisplay does not
        // touch the panel at all — it assumes the caller already turned the
        // display output on. Without this call the ILI9342 stays in
        // post-init "display off" mode and the screen is black, even though
        // the rendering pipeline runs correctly. esp-vocat carries the same
        // call (esp_vocat.cc:554); this is parity.
        esp_lcd_panel_disp_on_off(panel, true);

#if CONFIG_USE_EMOTE_MESSAGE_STYLE
        // EmoteDisplay renders the LCD as a state-driven emoji face
        // (idle / listening / speaking / error). Same panel + panel_io
        // we already set up above; EmoteDisplay manages its own LVGL
        // surface on top.
        display_ = new emote::EmoteDisplay(panel, panel_io, DISPLAY_WIDTH, DISPLAY_HEIGHT);
#else
        display_ = new SpiLcdDisplay(panel_io, panel,
                                    DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
#endif
    }

     void InitializeCamera() {
        static esp_cam_ctlr_dvp_pin_config_t dvp_pin_config = {
            .data_width = CAM_CTLR_DATA_WIDTH_8,
            .data_io = {
                [0] = CAMERA_PIN_D0,
                [1] = CAMERA_PIN_D1,
                [2] = CAMERA_PIN_D2,
                [3] = CAMERA_PIN_D3,
                [4] = CAMERA_PIN_D4,
                [5] = CAMERA_PIN_D5,
                [6] = CAMERA_PIN_D6,
                [7] = CAMERA_PIN_D7,
            },
            .vsync_io = CAMERA_PIN_VSYNC,
            .de_io = CAMERA_PIN_HREF,
            .pclk_io = CAMERA_PIN_PCLK,
            .xclk_io = CAMERA_PIN_XCLK,
        };

        esp_video_init_sccb_config_t sccb_config = {
            .init_sccb = false,
            .i2c_handle = i2c_bus_,
            .freq = 100000,
        };

        esp_video_init_dvp_config_t dvp_config = {
            .sccb_config = sccb_config,
            .reset_pin = CAMERA_PIN_RESET,
            .pwdn_pin = CAMERA_PIN_PWDN,
            .dvp_pin = dvp_pin_config,
            .xclk_freq = XCLK_FREQ_HZ,
        };

        esp_video_init_config_t video_config = {
            .dvp = &dvp_config,
        };

        camera_ = new EspVideo(video_config);
        camera_->SetHMirror(false);
    }

public:
    StackchanBoard() {
        InitializePowerSaveTimer();
        InitializeI2c();
        InitializeAxp2101();
        InitializeAw9523();
        InitializePy32();
        I2cDetect();
        InitializeSpi();
        InitializeIli9342Display();
        InitializeCamera();
        InitializeFt6336TouchPad();
        InitializeMotion();
        InitializeRgbLed();
        GetBacklight()->RestoreBrightness();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static CoreS3AudioCodec audio_codec(i2c_bus_,
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_AW88298_ADDR,
            AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Camera* GetCamera() override {
        return camera_;
    }

    virtual bool GetBatteryLevel(int &level, bool& charging, bool& discharging) override {
        static bool last_discharging = false;
        charging = pmic_->IsCharging();
        discharging = pmic_->IsDischarging();
        if (discharging != last_discharging) {
            power_save_timer_->SetEnabled(discharging);
            last_discharging = discharging;
        }

        level = pmic_->GetBatteryLevel();
        return true;
    }

    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (level != PowerSaveLevel::LOW_POWER) {
            power_save_timer_->WakeUp();
        }
        WifiBoard::SetPowerSaveLevel(level);
    }

    virtual Backlight *GetBacklight() override {
        static CustomBacklight backlight(pmic_);
        return &backlight;
    }
};

DECLARE_BOARD(StackchanBoard);
