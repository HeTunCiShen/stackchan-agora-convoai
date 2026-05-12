// SPDX-License-Identifier: MIT
//
// Stack-chan motion state machine. Drives the X (yaw) and Y (pitch)
// SCS0009 servos in response to Application device-state changes.
// Servo power (VM rail) is gated through the PY32IOExpander pin 0,
// owned by the board and passed in by reference.

#pragma once

#include <atomic>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "PY32IOExpander_Class.hpp"
#include "device_state.h"
#include "feetech_scs.h"

namespace stackchan {

class StackchanMotion {
public:
    explicit StackchanMotion(m5::PY32IOExpander_Class& expander);
    ~StackchanMotion();

    StackchanMotion(const StackchanMotion&) = delete;
    StackchanMotion& operator=(const StackchanMotion&) = delete;

    // Enables VM rail, brings up the SCS bus, PINGs both servos, centres
    // them, and spawns the motion task. Returns true on success; on
    // failure leaves VM rail off and the bus torn down.
    bool Start();

    void Stop();

private:
    static void TaskTrampoline(void* arg);
    void Loop();

    void EnableVm(bool on);

    void TickIdle(uint32_t t_ms, bool entered);
    void TickListening(uint32_t t_ms, bool entered);
    void TickSpeaking(uint32_t t_ms, bool entered);
    void TickError(uint32_t t_ms, bool entered);

    m5::PY32IOExpander_Class& expander_;
    FeetechScsBus bus_;
    std::atomic<bool> running_{false};
    TaskHandle_t task_ = nullptr;
    bool vm_on_ = false;

    // Per-state scratch state. Reset on entering a new state.
    uint32_t state_enter_ms_ = 0;
    uint32_t last_sub_action_ms_ = 0;
};

}  // namespace stackchan
