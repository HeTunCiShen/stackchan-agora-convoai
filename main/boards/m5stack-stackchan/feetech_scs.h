// SPDX-License-Identifier: MIT
// Implementation from public Feetech SCS protocol spec; not derived from
// any GPL source. See ../../docs/superpowers/specs/2026-05-12-path-selection-rationale.md
// for the rationale (M5Stack's SCServo_lib is GPL v3).

#pragma once

#include <cstddef>
#include <cstdint>

#include <driver/uart.h>

namespace stackchan {

class FeetechScsBus {
public:
    FeetechScsBus() = default;
    ~FeetechScsBus();

    FeetechScsBus(const FeetechScsBus&) = delete;
    FeetechScsBus& operator=(const FeetechScsBus&) = delete;

    bool Begin(uart_port_t port, int baud, int tx_gpio, int rx_gpio);
    void End();

    bool Ping(uint8_t id);

    // pos is raw 0..1023 (Stack-chan software-limits to 0..1000).
    // time_ms is the movement duration; 0 = default.
    // speed is the velocity register; 0 = time-driven only.
    bool WritePos(uint8_t id, uint16_t pos,
                  uint16_t time_ms = 0, uint16_t speed = 0);

    // Returns raw 0..1023 on success; -1 on timeout / checksum error.
    int ReadPos(uint8_t id);

private:
    bool initialized_ = false;
    uart_port_t port_ = UART_NUM_MAX;

    bool SendPacket(uint8_t id, uint8_t inst,
                    const uint8_t* params, size_t plen);
    int RecvStatus(uint8_t expected_id, uint8_t* buf, size_t buf_size);
    uint8_t Checksum(uint8_t id, uint8_t len, uint8_t inst_or_err,
                     const uint8_t* params, size_t plen) const;
};

}  // namespace stackchan
