// SPDX-License-Identifier: MIT
// Implementation from public Feetech SCS protocol spec; not derived from
// any GPL source.

#include "feetech_scs.h"

#include <driver/uart.h>
#include <esp_err.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>

namespace stackchan {

namespace {

constexpr const char* kTag = "feetech-scs";

constexpr uint8_t kHeader     = 0xFF;
constexpr uint8_t kBroadcastId = 0xFE;

constexpr uint8_t kInstPing   = 0x01;
constexpr uint8_t kInstRead   = 0x02;
constexpr uint8_t kInstWrite  = 0x03;

constexpr uint8_t kRegGoalPositionL    = 42;  // 2 bytes LE; followed by goal-time + goal-speed (6 bytes total)
constexpr uint8_t kRegPresentPositionL = 56;  // 2 bytes LE, read-only

constexpr TickType_t kReadTimeout = pdMS_TO_TICKS(20);
constexpr size_t kRxBufBytes = 256;

}  // namespace

FeetechScsBus::~FeetechScsBus() {
    End();
}

bool FeetechScsBus::Begin(uart_port_t port, int baud,
                          int tx_gpio, int rx_gpio) {
    if (initialized_ && port_ == port) {
        return true;
    }
    if (initialized_) {
        End();
    }

    uart_config_t cfg = {};
    cfg.baud_rate = baud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    esp_err_t err = uart_driver_install(port, kRxBufBytes, /*tx_buf*/0,
                                        /*queue*/0, nullptr, 0);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "uart_driver_install(%d) failed: %s",
                 static_cast<int>(port), esp_err_to_name(err));
        return false;
    }
    err = uart_param_config(port, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "uart_param_config(%d) failed: %s",
                 static_cast<int>(port), esp_err_to_name(err));
        uart_driver_delete(port);
        return false;
    }
    err = uart_set_pin(port, tx_gpio, rx_gpio,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "uart_set_pin(%d) failed: %s",
                 static_cast<int>(port), esp_err_to_name(err));
        uart_driver_delete(port);
        return false;
    }

    port_ = port;
    initialized_ = true;
    return true;
}

void FeetechScsBus::End() {
    if (!initialized_) return;
    uart_driver_delete(port_);
    initialized_ = false;
    port_ = UART_NUM_MAX;
}

bool FeetechScsBus::Ping(uint8_t id) {
    if (!initialized_) return false;
    if (!SendPacket(id, kInstPing, nullptr, 0)) return false;
    uint8_t buf[2];
    return RecvStatus(id, buf, sizeof(buf)) >= 0;
}

bool FeetechScsBus::WritePos(uint8_t id, uint16_t pos,
                             uint16_t time_ms, uint16_t speed) {
    if (!initialized_) return false;
    uint8_t params[7];
    params[0] = kRegGoalPositionL;
    params[1] = static_cast<uint8_t>(pos & 0xFF);
    params[2] = static_cast<uint8_t>((pos >> 8) & 0xFF);
    params[3] = static_cast<uint8_t>(time_ms & 0xFF);
    params[4] = static_cast<uint8_t>((time_ms >> 8) & 0xFF);
    params[5] = static_cast<uint8_t>(speed & 0xFF);
    params[6] = static_cast<uint8_t>((speed >> 8) & 0xFF);
    if (!SendPacket(id, kInstWrite, params, sizeof(params))) return false;
    if (id == kBroadcastId) return true;  // Broadcast gets no reply.
    uint8_t buf[2];
    return RecvStatus(id, buf, sizeof(buf)) >= 0;
}

int FeetechScsBus::ReadPos(uint8_t id) {
    if (!initialized_) return -1;
    uint8_t params[2] = { kRegPresentPositionL, 2 };
    if (!SendPacket(id, kInstRead, params, sizeof(params))) return -1;
    uint8_t buf[2];
    int n = RecvStatus(id, buf, sizeof(buf));
    if (n != 2) return -1;
    return static_cast<int>(buf[0]) | (static_cast<int>(buf[1]) << 8);
}

uint8_t FeetechScsBus::Checksum(uint8_t id, uint8_t len, uint8_t inst_or_err,
                                const uint8_t* params, size_t plen) const {
    uint32_t sum = id + len + inst_or_err;
    for (size_t i = 0; i < plen; ++i) sum += params[i];
    return static_cast<uint8_t>(~static_cast<uint8_t>(sum & 0xFF));
}

bool FeetechScsBus::SendPacket(uint8_t id, uint8_t inst,
                               const uint8_t* params, size_t plen) {
    if (plen > 250) return false;  // LEN field is uint8_t and counts plen+2.

    uint8_t pkt[256];
    size_t i = 0;
    pkt[i++] = kHeader;
    pkt[i++] = kHeader;
    pkt[i++] = id;
    pkt[i++] = static_cast<uint8_t>(plen + 2);
    pkt[i++] = inst;
    for (size_t k = 0; k < plen; ++k) pkt[i++] = params[k];
    pkt[i++] = Checksum(id, static_cast<uint8_t>(plen + 2), inst, params, plen);

    // Drop any stale RX bytes (e.g., a previous transaction's late status
    // or bus chatter) before we send, so RecvStatus does not misalign.
    uart_flush_input(port_);

    int written = uart_write_bytes(port_, reinterpret_cast<const char*>(pkt), i);
    if (written != static_cast<int>(i)) {
        ESP_LOGW(kTag, "uart_write_bytes wrote %d/%zu", written, i);
        return false;
    }
    // Block until the bytes have left the FIFO. Without this, RecvStatus
    // can start reading before the servo has seen our request.
    uart_wait_tx_done(port_, pdMS_TO_TICKS(20));
    return true;
}

int FeetechScsBus::RecvStatus(uint8_t expected_id,
                              uint8_t* buf, size_t buf_size) {
    uint8_t hdr[5];  // FF FF ID LEN ERR
    int n = uart_read_bytes(port_, hdr, sizeof(hdr), kReadTimeout);
    if (n != static_cast<int>(sizeof(hdr))) {
        ESP_LOGD(kTag, "status header timeout (got %d)", n);
        return -1;
    }
    if (hdr[0] != kHeader || hdr[1] != kHeader) {
        ESP_LOGW(kTag, "bad status header %02x %02x", hdr[0], hdr[1]);
        return -1;
    }
    if (hdr[2] != expected_id) {
        ESP_LOGW(kTag, "status id mismatch: got %u want %u",
                 hdr[2], expected_id);
        return -1;
    }
    uint8_t len = hdr[3];
    if (len < 2) {
        ESP_LOGW(kTag, "status len too small: %u", len);
        return -1;
    }
    const size_t param_count = static_cast<size_t>(len) - 2;
    if (param_count > buf_size) {
        ESP_LOGW(kTag, "status payload (%zu) > buf (%zu)",
                 param_count, buf_size);
        return -1;
    }
    const uint8_t err = hdr[4];
    if (err != 0) {
        ESP_LOGD(kTag, "servo %u err byte = 0x%02x", expected_id, err);
    }
    if (param_count > 0) {
        n = uart_read_bytes(port_, buf, param_count, kReadTimeout);
        if (n != static_cast<int>(param_count)) {
            ESP_LOGD(kTag, "status params timeout (got %d/%zu)",
                     n, param_count);
            return -1;
        }
    }
    uint8_t chk = 0;
    n = uart_read_bytes(port_, &chk, 1, kReadTimeout);
    if (n != 1) {
        ESP_LOGD(kTag, "status chk timeout");
        return -1;
    }
    const uint8_t expected_chk = Checksum(expected_id, len, err,
                                          buf, param_count);
    if (chk != expected_chk) {
        ESP_LOGW(kTag, "status chk mismatch: got %02x want %02x",
                 chk, expected_chk);
        return -1;
    }
    return static_cast<int>(param_count);
}

}  // namespace stackchan
