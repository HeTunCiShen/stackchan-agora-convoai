// SPDX-License-Identifier: MIT

#include "stackchan_motion.h"

#include <cmath>

#include <esp_log.h>
#include <esp_timer.h>

#include "application.h"
#include "config.h"

namespace stackchan {

namespace {

constexpr const char* kTag = "Motion";

constexpr int kTaskStackBytes = 4096;
constexpr UBaseType_t kTaskPrio = 3;
constexpr BaseType_t kTaskCore = 1;
constexpr TickType_t kTickPeriod = pdMS_TO_TICKS(50);  // 20 Hz

constexpr int kIdleSwayAmplitude = 30;     // raw units (~9.4°)
// Conversation pose: tilt face up so it meets a sitting user's eye line.
// 1 raw ≈ 0.313°. K151 Y axis is mechanically ±45° from center (90° total
// per M5 spec), which equals 144 raw. 140 leaves a small margin against the
// hard stop so the servo doesn't stall on every entry. Applied on entering
// either Listening or Speaking, then held (no nod, no back-drive).
constexpr int kConversationYTiltUp = 140;
constexpr int kErrorShakeAmplitude = 80;

uint32_t NowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

}  // namespace

StackchanMotion::StackchanMotion(m5::PY32IOExpander_Class& expander)
    : expander_(expander) {}

StackchanMotion::~StackchanMotion() {
    Stop();
}

bool StackchanMotion::Start() {
    expander_.setDirection(STACKCHAN_PY32_VM_EN_PIN, true);
    expander_.setPullMode(STACKCHAN_PY32_VM_EN_PIN, true);
    EnableVm(true);
    vTaskDelay(pdMS_TO_TICKS(500));  // Cold-start servos need ~500 ms before they answer PING.

    if (!bus_.Begin(STACKCHAN_SCS_UART_PORT, STACKCHAN_SCS_BAUD,
                    STACKCHAN_SCS_TX_GPIO, STACKCHAN_SCS_RX_GPIO)) {
        ESP_LOGE(kTag, "SCS bus Begin failed");
        EnableVm(false);
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(100));  // Let UART driver settle before any traffic.

    // Servos can need ~1 s after VM rail goes high before they answer PING
    // (observed empirically on Stack-chan K151). Retry for up to ~1 s before
    // declaring the bus dead.
    bool alive = false;
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (bus_.Ping(STACKCHAN_SERVO_ID_X) && bus_.Ping(STACKCHAN_SERVO_ID_Y)) {
            alive = true;
            if (attempt > 0) {
                ESP_LOGI(kTag, "servos answered after %d retry(s)", attempt);
            }
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!alive) {
        ESP_LOGE(kTag, "servo PING failed after retries — check wiring / VM rail / IDs");
        bus_.End();
        EnableVm(false);
        return false;
    }
    ESP_LOGI(kTag, "servos alive: x=%d y=%d", STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_ID_Y);

    bus_.WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER, /*time_ms*/500);
    bus_.WritePos(STACKCHAN_SERVO_ID_Y, STACKCHAN_SERVO_Y_CENTER, /*time_ms*/500);

    running_.store(true);
    BaseType_t ok = xTaskCreatePinnedToCore(&StackchanMotion::TaskTrampoline,
                                            "stackchan_motion",
                                            kTaskStackBytes, this,
                                            kTaskPrio, &task_, kTaskCore);
    if (ok != pdPASS) {
        ESP_LOGE(kTag, "xTaskCreatePinnedToCore failed");
        running_.store(false);
        bus_.End();
        EnableVm(false);
        return false;
    }
    return true;
}

void StackchanMotion::Stop() {
    running_.store(false);
    if (task_) {
        // Loop() will observe running_ == false and exit; give it a tick
        // window to do so before forcing.
        vTaskDelay(pdMS_TO_TICKS(80));
        if (task_) {
            vTaskDelete(task_);
            task_ = nullptr;
        }
    }
    bus_.End();
    EnableVm(false);
}

void StackchanMotion::EnableVm(bool on) {
    if (on == vm_on_) return;
    expander_.digitalWrite(STACKCHAN_PY32_VM_EN_PIN, on);
    vm_on_ = on;
    ESP_LOGI(kTag, "VM rail %s", on ? "ON" : "OFF");
}

void StackchanMotion::TaskTrampoline(void* arg) {
    static_cast<StackchanMotion*>(arg)->Loop();
    vTaskDelete(nullptr);
}

void StackchanMotion::Loop() {
    TickType_t last_wake = xTaskGetTickCount();
    DeviceState prev_state = kDeviceStateUnknown;

    while (running_.load()) {
        vTaskDelayUntil(&last_wake, kTickPeriod);

        const DeviceState state = Application::GetInstance().GetDeviceState();
        const bool entered = (state != prev_state);
        if (entered) {
            ESP_LOGI(kTag, "state change: %d -> %d (will run Tick%s)",
                static_cast<int>(prev_state), static_cast<int>(state),
                state == kDeviceStateIdle ? "Idle" :
                state == kDeviceStateConnecting ? "Listening (via connecting)" :
                state == kDeviceStateListening ? "Listening" :
                state == kDeviceStateSpeaking ? "Speaking" :
                state == kDeviceStateFatalError ? "Error" : "Nothing");
            state_enter_ms_ = NowMs();
            last_sub_action_ms_ = 0;
            prev_state = state;
        }
        const uint32_t t = NowMs() - state_enter_ms_;

        switch (state) {
            case kDeviceStateIdle:        TickIdle(t, entered); break;
            // Connecting fires when the user just kicked off a conversation
            // (idle -> connecting). Treat it like Listening so the head tilts
            // up immediately as conversational feedback, rather than waiting
            // for the RTC channel to come up and the state to advance to
            // Listening / Speaking.
            case kDeviceStateConnecting:
            case kDeviceStateListening:   TickListening(t, entered); break;
            case kDeviceStateSpeaking:    TickSpeaking(t, entered); break;
            case kDeviceStateFatalError:  TickError(t, entered); break;
            default: break;
        }
    }
    task_ = nullptr;
}

void StackchanMotion::TickIdle(uint32_t t_ms, bool /*entered*/) {
    // Gentle sinusoidal yaw sway, refreshed every 200 ms.
    if (t_ms - last_sub_action_ms_ < 200) return;
    last_sub_action_ms_ = t_ms;
    const double phase = (static_cast<double>(t_ms % 4000) / 4000.0) * 2.0 * M_PI;
    const int16_t off = static_cast<int16_t>(std::sin(phase) * kIdleSwayAmplitude);
    bus_.WritePos(STACKCHAN_SERVO_ID_X,
                  static_cast<uint16_t>(STACKCHAN_SERVO_X_CENTER + off),
                  /*time_ms*/220);
}

void StackchanMotion::TickListening(uint32_t /*t_ms*/, bool entered) {
    if (!entered) return;  // Hold pose; no per-tick work.
    const uint16_t y_target = static_cast<uint16_t>(STACKCHAN_SERVO_Y_CENTER - kConversationYTiltUp);
    const bool x_ok = bus_.WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER, /*time_ms*/300);
    const bool y_ok = bus_.WritePos(STACKCHAN_SERVO_ID_Y, y_target, /*time_ms*/300);
    ESP_LOGI(kTag, "TickListening: WritePos x=%d ok=%d y=%d ok=%d",
        STACKCHAN_SERVO_X_CENTER, x_ok, y_target, y_ok);
}

void StackchanMotion::TickSpeaking(uint32_t /*t_ms*/, bool entered) {
    // Conversation pose held silently — face stays tilted up at ~45° while AI
    // speaks. The previous design did a periodic nod every 1500 ms; the user
    // prefers a still pose during conversation. Re-issue the pose on entry in
    // case we transitioned Idle -> Speaking without going through Listening.
    if (!entered) return;
    bus_.WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER, /*time_ms*/300);
    bus_.WritePos(STACKCHAN_SERVO_ID_Y,
                  static_cast<uint16_t>(STACKCHAN_SERVO_Y_CENTER - kConversationYTiltUp),
                  /*time_ms*/300);
}

void StackchanMotion::TickError(uint32_t /*t_ms*/, bool entered) {
    if (!entered) return;
    for (int i = 0; i < 2; ++i) {
        bus_.WritePos(STACKCHAN_SERVO_ID_X,
                      static_cast<uint16_t>(STACKCHAN_SERVO_X_CENTER - kErrorShakeAmplitude),
                      /*time_ms*/150);
        vTaskDelay(pdMS_TO_TICKS(180));
        bus_.WritePos(STACKCHAN_SERVO_ID_X,
                      static_cast<uint16_t>(STACKCHAN_SERVO_X_CENTER + kErrorShakeAmplitude),
                      /*time_ms*/150);
        vTaskDelay(pdMS_TO_TICKS(180));
    }
    bus_.WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER, /*time_ms*/200);
}

}  // namespace stackchan
