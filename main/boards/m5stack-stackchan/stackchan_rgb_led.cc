// SPDX-License-Identifier: MIT

#include "stackchan_rgb_led.h"

#include <cmath>
#include <cstring>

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

// 10 fps. With batch-write + dirty-check this is already a very low
// I2C load -- ~3 transactions per dirty frame, 0 per static frame.
// 30 fps is feasible (~90 tx/sec worst case, vs the old non-batched
// 14-tx/frame * 30 fps = 420 tx/sec that panicked FT6336). Kept at
// 10 fps until Task 10 polish characterises the contention margin
// against PMIC battery polling + audio codec init over long sessions.
constexpr TickType_t kTickPeriod = pdMS_TO_TICKS(100);

// After every device-state transition, suppress LED commits for this
// long. Framework's transition path (audio codec init at
// connecting->listening writes ~10 ES7210/ES8311/AW88298 registers
// in a ~150 ms burst; TLS handshake disables cache for crypto) holds
// the I2C mutex unpredictably during this window. Even our 3-tx
// commit can starve FT6336's 20 ms / 100-ms-timeout touch poll past
// the panic threshold if it lands here. Suppression lets the burst
// drain before we re-enter the bus.
constexpr uint32_t kStateChangeSettleMs = 800;

uint32_t NowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

uint16_t Pack565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) |
                                 ((g & 0xFC) << 3) |
                                 (b >> 3));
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

    // Cold-boot guard: the first refresh after power-on occasionally
    // drops, so factory firmware writes black twice. Same pattern here
    // but using the batch-write API (one I2C tx per clear instead of
    // 12 separate setLedColor calls).
    std::memset(cur_buf_, 0, sizeof(cur_buf_));
    expander_.setLedData(cur_buf_, sizeof(cur_buf_));
    expander_.refreshLeds();
    vTaskDelay(pdMS_TO_TICKS(50));
    expander_.setLedData(cur_buf_, sizeof(cur_buf_));
    expander_.refreshLeds();
    std::memcpy(last_buf_, cur_buf_, sizeof(last_buf_));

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
    ESP_LOGI(kTag, "RGB strip up: %d LEDs on PY32 pin %d (batch-write + dirty-check)",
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
    std::memset(cur_buf_, 0, sizeof(cur_buf_));
    expander_.setLedData(cur_buf_, sizeof(cur_buf_));
    expander_.refreshLeds();
}

void StackchanRgbLed::SetPixel(int idx, uint8_t r, uint8_t g, uint8_t b) {
    if (idx < 0 || idx >= kLedCount) return;
    const uint16_t c = Pack565(r, g, b);
    cur_buf_[idx * 2]     = static_cast<uint8_t>(c & 0xFF);
    cur_buf_[idx * 2 + 1] = static_cast<uint8_t>((c >> 8) & 0xFF);
}

void StackchanRgbLed::SetAll(uint8_t r, uint8_t g, uint8_t b) {
    const uint16_t c = Pack565(r, g, b);
    const uint8_t lo = static_cast<uint8_t>(c & 0xFF);
    const uint8_t hi = static_cast<uint8_t>((c >> 8) & 0xFF);
    for (int i = 0; i < kLedCount; ++i) {
        cur_buf_[i * 2]     = lo;
        cur_buf_[i * 2 + 1] = hi;
    }
}

void StackchanRgbLed::SetAllScaled(uint8_t r, uint8_t g, uint8_t b, float s) {
    if (s < 0.0f) s = 0.0f;
    if (s > 1.0f) s = 1.0f;
    SetAll(static_cast<uint8_t>(r * s),
           static_cast<uint8_t>(g * s),
           static_cast<uint8_t>(b * s));
}

void StackchanRgbLed::ClearBuf() {
    std::memset(cur_buf_, 0, sizeof(cur_buf_));
}

void StackchanRgbLed::Commit() {
    if (std::memcmp(cur_buf_, last_buf_, sizeof(cur_buf_)) == 0) {
        return;  // nothing changed -- skip I2C entirely
    }
    expander_.setLedData(cur_buf_, sizeof(cur_buf_));
    expander_.refreshLeds();
    std::memcpy(last_buf_, cur_buf_, sizeof(last_buf_));
}

void StackchanRgbLed::TaskTrampoline(void* arg) {
    static_cast<StackchanRgbLed*>(arg)->Loop();
    vTaskDelete(nullptr);
}

void StackchanRgbLed::Loop() {
    TickType_t last_wake = xTaskGetTickCount();
    const uint32_t t0 = NowMs();
    DeviceState prev_state = kDeviceStateUnknown;
    TickType_t commit_suppressed_until = 0;

    while (running_.load()) {
        vTaskDelayUntil(&last_wake, kTickPeriod);
        const uint32_t t = NowMs() - t0;
        const DeviceState state = Application::GetInstance().GetDeviceState();

        // Reset the settle window on every state change. The render
        // step still runs (it just paints into cur_buf_), so when the
        // window expires the next Commit() picks up the most recent
        // frame -- not a stale one.
        if (state != prev_state) {
            commit_suppressed_until = xTaskGetTickCount() +
                                      pdMS_TO_TICKS(kStateChangeSettleMs);
            prev_state = state;
        }

        // Only stable states render. Transitional / unknown states
        // intentionally leave cur_buf_ untouched so Commit()'s
        // dirty-check sees no diff and skips all I2C. This is what
        // replaces the old explicit transitional-state `continue`
        // guard -- generalised, with no special-casing.
        switch (state) {
            case kDeviceStateIdle:       RenderIdle(t); break;
            case kDeviceStateListening:  RenderListening(t); break;
            case kDeviceStateSpeaking:   RenderSpeaking(t); break;
            case kDeviceStateFatalError: RenderError(t); break;
            default: break;
        }

        if (xTaskGetTickCount() < commit_suppressed_until) {
            continue;  // settle window: yield the I2C bus to framework
        }
        Commit();
    }
    task_ = nullptr;
}

void StackchanRgbLed::RenderIdle(uint32_t t_ms) {
    const float phase = (t_ms % 2000) / 2000.0f * 2.0f * static_cast<float>(M_PI);
    const float s = (sinf(phase) + 1.0f) * 0.4f;  // 0..0.8
    SetAllScaled(0, 180, 200, s);
}

void StackchanRgbLed::RenderListening(uint32_t t_ms) {
    const int filled = (t_ms / 80) % (kLedCount * 2);
    const int n = (filled > kLedCount) ? kLedCount : filled;
    ClearBuf();
    for (int i = 0; i < n; ++i) {
        SetPixel(i, 0, 200, 60);
    }
}

void StackchanRgbLed::RenderSpeaking(uint32_t t_ms) {
    const float phase = (t_ms % 800) / 800.0f * 2.0f * static_cast<float>(M_PI);
    const float s = (sinf(phase) + 1.0f) * 0.45f + 0.1f;
    SetAllScaled(255, 140, 30, s);
}

void StackchanRgbLed::RenderError(uint32_t t_ms) {
    const uint32_t cycle = t_ms % 1500;
    const bool on = (cycle < 150) ||
                    (cycle >= 300 && cycle < 450) ||
                    (cycle >= 600 && cycle < 750);
    SetAllScaled(255, 0, 0, on ? 1.0f : 0.0f);
}

}  // namespace stackchan
