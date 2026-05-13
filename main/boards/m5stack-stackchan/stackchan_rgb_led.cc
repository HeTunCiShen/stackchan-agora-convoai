// SPDX-License-Identifier: MIT

#include "stackchan_rgb_led.h"

#include <cmath>

#include <esp_log.h>
#include <esp_timer.h>

#include "application.h"
#include "config.h"

namespace stackchan {

namespace {

constexpr const char* kTag = "RgbLed";

constexpr int kTaskStackBytes = 3072;
constexpr UBaseType_t kTaskPrio = 2;
constexpr BaseType_t kTaskCore = 1;
// 10 Hz, not 30 Hz: each frame currently issues 14 I2C transactions
// (12× setLedColor + refreshLeds' read+write) on the same bus that
// FT6336 polls every 20 ms with a 100 ms timeout. At 30 fps the
// touchpad cannot acquire the bus and panics. Task 10 will switch
// to PY32 setLedData() batch-write + dirty-check (3 transactions/frame)
// and can return to 30 fps.
constexpr TickType_t kTickPeriod = pdMS_TO_TICKS(100);

uint32_t NowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

}  // namespace

StackchanRgbLed::StackchanRgbLed(m5::PY32IOExpander_Class& expander)
    : expander_(expander) {}

StackchanRgbLed::~StackchanRgbLed() {
    Stop();
}

bool StackchanRgbLed::Start() {
    // PY32 pin 13 is the WS2812 data line. Configure as push-pull output
    // with pull-up. Order matches m5stack/StackChan hal_io_expander.cpp.
    expander_.setDirection(STACKCHAN_PY32_RGB_PIN, true);
    expander_.setPullMode(STACKCHAN_PY32_RGB_PIN, true);
    expander_.setDriveMode(STACKCHAN_PY32_RGB_PIN, false);  // push-pull
    expander_.setLedCount(STACKCHAN_RGB_LED_COUNT);

    // Cold-boot guard: the first refresh after power-on occasionally drops,
    // so factory firmware writes black twice. Same pattern here.
    SetAll(0, 0, 0);
    expander_.refreshLeds();
    vTaskDelay(pdMS_TO_TICKS(50));
    SetAll(0, 0, 0);
    expander_.refreshLeds();

    running_.store(true);
    BaseType_t ok = xTaskCreatePinnedToCore(&StackchanRgbLed::TaskTrampoline,
                                            "stackchan_rgb",
                                            kTaskStackBytes, this,
                                            kTaskPrio, &task_, kTaskCore);
    if (ok != pdPASS) {
        ESP_LOGE(kTag, "xTaskCreatePinnedToCore failed");
        running_.store(false);
        return false;
    }
    ESP_LOGI(kTag, "RGB strip up: %d LEDs on PY32 pin %d",
             STACKCHAN_RGB_LED_COUNT, STACKCHAN_PY32_RGB_PIN);
    return true;
}

void StackchanRgbLed::Stop() {
    running_.store(false);
    if (task_) {
        vTaskDelay(pdMS_TO_TICKS(80));
        if (task_) {
            vTaskDelete(task_);
            task_ = nullptr;
        }
    }
    SetAll(0, 0, 0);
    expander_.refreshLeds();
}

void StackchanRgbLed::SetAll(uint8_t r, uint8_t g, uint8_t b) {
    for (int i = 0; i < kLedCount; ++i) {
        expander_.setLedColor(static_cast<uint8_t>(i), r, g, b);
    }
}

void StackchanRgbLed::SetAllScaled(uint8_t r, uint8_t g, uint8_t b, float s) {
    if (s < 0.0f) s = 0.0f;
    if (s > 1.0f) s = 1.0f;
    SetAll(static_cast<uint8_t>(r * s),
           static_cast<uint8_t>(g * s),
           static_cast<uint8_t>(b * s));
}

void StackchanRgbLed::TaskTrampoline(void* arg) {
    static_cast<StackchanRgbLed*>(arg)->Loop();
    vTaskDelete(nullptr);
}

void StackchanRgbLed::Loop() {
    TickType_t last_wake = xTaskGetTickCount();
    const uint32_t t0 = NowMs();

    while (running_.load()) {
        vTaskDelayUntil(&last_wake, kTickPeriod);
        const DeviceState state = Application::GetInstance().GetDeviceState();

        // Transitional states overlap with TLS handshake, audio codec init,
        // and WiFi reassociation — all heavy I2C / cache-disable consumers.
        // Adding our 14 I2C tx / 100 ms on top pushes FT6336's 100 ms poll
        // timeout over the edge and panics i2c_device.cc. Pause the strip
        // (it stays frozen on its last frame) until we reach a steady state.
        //
        // Task 10 will replace this guard with a generic dirty-check +
        // setLedData() batch-write that drops per-frame I2C from 14 → 3
        // transactions; at that point this if-block can be removed.
        if (state == kDeviceStateStarting ||
            state == kDeviceStateWifiConfiguring ||
            state == kDeviceStateConnecting ||
            state == kDeviceStateUpgrading ||
            state == kDeviceStateActivating ||
            state == kDeviceStateAudioTesting) {
            continue;
        }

        const uint32_t t = NowMs() - t0;
        switch (state) {
            case kDeviceStateIdle:       RenderIdle(t); break;
            case kDeviceStateListening:  RenderListening(t); break;
            case kDeviceStateSpeaking:   RenderSpeaking(t); break;
            case kDeviceStateFatalError: RenderError(t); break;
            default:                     RenderBoot(t); break;
        }
        expander_.refreshLeds();
    }
    task_ = nullptr;
}

void StackchanRgbLed::RenderBoot(uint32_t t_ms) {
    // Single dim-white pixel sweeps the strip. Covers Unknown / Starting /
    // Connecting / WifiConfiguring / Upgrading / Activating — anything
    // not yet pinned to a specific colour.
    SetAll(0, 0, 0);
    const int idx = (t_ms / 60) % kLedCount;
    expander_.setLedColor(static_cast<uint8_t>(idx), 80, 80, 80);
}

void StackchanRgbLed::RenderIdle(uint32_t t_ms) {
    // Slow cyan breathe — 2 s period.
    const float phase = (t_ms % 2000) / 2000.0f * 2.0f * static_cast<float>(M_PI);
    const float s = (sinf(phase) + 1.0f) * 0.4f;  // 0..0.8
    SetAllScaled(0, 180, 200, s);
}

void StackchanRgbLed::RenderListening(uint32_t t_ms) {
    // Green gradient fills left to right then holds.
    const int filled = (t_ms / 80) % (kLedCount * 2);
    const int n = (filled > kLedCount) ? kLedCount : filled;
    SetAll(0, 0, 0);
    for (int i = 0; i < n; ++i) {
        expander_.setLedColor(static_cast<uint8_t>(i), 0, 200, 60);
    }
}

void StackchanRgbLed::RenderSpeaking(uint32_t t_ms) {
    // Warm amber pulse — 800 ms period, baseline brightness so the strip
    // never goes fully dark mid-utterance.
    const float phase = (t_ms % 800) / 800.0f * 2.0f * static_cast<float>(M_PI);
    const float s = (sinf(phase) + 1.0f) * 0.45f + 0.1f;
    SetAllScaled(255, 140, 30, s);
}

void StackchanRgbLed::RenderError(uint32_t t_ms) {
    // Three rapid red blinks, then off, repeating.
    const uint32_t cycle = t_ms % 1500;
    const bool on = (cycle < 150) ||
                    (cycle >= 300 && cycle < 450) ||
                    (cycle >= 600 && cycle < 750);
    SetAllScaled(255, 0, 0, on ? 1.0f : 0.0f);
}

}  // namespace stackchan
