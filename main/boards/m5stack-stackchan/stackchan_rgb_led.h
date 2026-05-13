// SPDX-License-Identifier: MIT
//
// Stack-chan RGB LED state machine. Maps Application device states to
// 12-LED colour patterns on the WS2812C strip driven by the PY32 IO
// expander (data line is PY32 pin 13, bit-banged inside the PY32
// firmware; ESP32-S3 only issues I2C frames).
//
// Per-frame work:
//   1. The active render function paints into a local 24-byte RGB565
//      buffer (`cur_buf_`).
//   2. `Commit()` memcmps it against the last-sent buffer (`last_buf_`)
//      and bails out if unchanged.
//   3. On change: one `setLedData(buf, 24)` plus `refreshLeds`'s
//      internal read+write -- three I2C transactions per dirty frame,
//      zero per static frame.
//
// Transitional / unknown device states intentionally skip the render
// step; the previous frame is held and dirty-check guarantees no I2C
// is issued. This replaces the earlier explicit transitional-state
// `continue` guard.

#pragma once

#include <atomic>
#include <cstdint>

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

    bool Start();
    void Stop();

private:
    static void TaskTrampoline(void* arg);
    void Loop();

    void RenderIdle(uint32_t t_ms);
    void RenderListening(uint32_t t_ms);
    void RenderSpeaking(uint32_t t_ms);
    void RenderError(uint32_t t_ms);

    void SetPixel(int idx, uint8_t r, uint8_t g, uint8_t b);
    void SetAll(uint8_t r, uint8_t g, uint8_t b);
    void SetAllScaled(uint8_t r, uint8_t g, uint8_t b, float scale);
    void ClearBuf();
    void Commit();

    m5::PY32IOExpander_Class& expander_;
    std::atomic<bool> running_{false};
    TaskHandle_t task_ = nullptr;

    static constexpr int kLedCount = 12;
    uint8_t cur_buf_[kLedCount * 2]{};
    uint8_t last_buf_[kLedCount * 2]{};
};

}  // namespace stackchan
