// SPDX-License-Identifier: MIT
//
// Stack-chan RGB LED state machine. Maps Application device states to
// 12-LED colour patterns on the WS2812C strip driven by the PY32
// IO expander (data line is PY32 pin 13, bit-banged inside the PY32
// firmware; ESP32-S3 only issues I2C frames).

#pragma once

#include <atomic>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "PY32IOExpander_Class.hpp"
#include "device_state.h"

namespace stackchan {

class StackchanRgbLed {
public:
    explicit StackchanRgbLed(m5::PY32IOExpander_Class& expander);
    ~StackchanRgbLed();

    StackchanRgbLed(const StackchanRgbLed&) = delete;
    StackchanRgbLed& operator=(const StackchanRgbLed&) = delete;

    // Configures PY32 pin 13 for WS2812 output, clears the strip
    // (double-write to dodge the cold-boot drop), and spawns the
    // animation task. Assumes the PY32 has already been begun() by
    // the board.
    bool Start();
    void Stop();

private:
    static void TaskTrampoline(void* arg);
    void Loop();

    void RenderBoot(uint32_t t_ms);
    void RenderIdle(uint32_t t_ms);
    void RenderListening(uint32_t t_ms);
    void RenderSpeaking(uint32_t t_ms);
    void RenderError(uint32_t t_ms);

    void SetAll(uint8_t r, uint8_t g, uint8_t b);
    void SetAllScaled(uint8_t r, uint8_t g, uint8_t b, float scale);

    m5::PY32IOExpander_Class& expander_;
    std::atomic<bool> running_{false};
    TaskHandle_t task_ = nullptr;

    static constexpr int kLedCount = 12;
};

}  // namespace stackchan
