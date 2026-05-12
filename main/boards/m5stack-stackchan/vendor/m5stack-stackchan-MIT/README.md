# Vendored MIT sources from m5stack/StackChan

This directory contains driver source files copied verbatim from
the M5Stack StackChan factory firmware repo
(https://github.com/m5stack/StackChan), under the MIT license.

**Upstream commit at vendoring time:** `ea96a40bdcfb69dfabb1bb3cd1dfc373e814a24f`
(2026-05-12)

The SPDX copyright headers
(`SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD` /
`SPDX-License-Identifier: MIT`) are preserved verbatim in every source
file. `LICENSE` in this directory is the M5Stack `firmware/LICENSE`
unchanged. See
[../../../docs/superpowers/specs/2026-05-12-path-selection-rationale.md](../../../../docs/superpowers/specs/2026-05-12-path-selection-rationale.md)
for the broader why-we-vendor decision.

## Directory contents (when populated by Task 4 and Task 5)

```
vendor/m5stack-stackchan-MIT/
├── LICENSE                       # M5Stack's MIT, verbatim
├── README.md                     # this file
├── m5log_shim.h                  # mclog::tagInfo() → ESP_LOG shim
├── PY32IOExpander_Class/
│   ├── PY32IOExpander_Class.hpp  # from firmware/main/hal/drivers/...
│   └── PY32IOExpander_Class.cpp
└── SCServo_lib/
    └── src/                      # from firmware/main/hal/drivers/...
        ├── INST.h
        ├── SCS.h / SCS.cpp
        ├── SCSCL.h / SCSCL.cpp
        ├── SCSerial.h / SCSerial.cpp
        └── SCServo.h
```

## What we DO NOT need

- **No SCServo UART adapter.** `SCSerial::begin(uart_port_t, int baud,
  int tx_pin, int rx_pin, int buf_size=1024)` already does
  `uart_driver_install` + `uart_param_config` + `uart_set_pin`
  internally. Pass the pins/baud directly.
- **No PY32 protocol wrapper class.** `PY32IOExpander_Class` is itself
  the API surface; instantiate directly and call its methods.

## PY32IOExpander_Class — API summary

I2C peripheral; default address `0x6F`, alternate `0x71`.

```cpp
m5::PY32IOExpander_Class py32(i2c_bus_handle);   // ctor
py32.begin();                                    // may need retry; see below
```

### Init handshake (matters)

`begin()` can return `false` for up to ~1.2 seconds after power-on
while the PY32 boots. M5Stack's factory `hal_io_expander.cpp` retries
in a `vTaskDelay(200 ms)` loop with a 1200 ms total cap. Our
`StackchanBoard::InitializePy32()` MUST follow the same pattern:

```cpp
uint32_t start = esp_timer_get_time() / 1000;
while ((esp_timer_get_time() / 1000) - start < 1200) {
    vTaskDelay(pdMS_TO_TICKS(200));
    if (py32_->begin()) break;
}
```

### GPIO API (used for VM_EN and RGB)

```cpp
py32.setDirection(uint8_t pin, bool output);    // true = output
py32.setPullMode(uint8_t pin, bool up);         // true = pull-up
py32.setDriveMode(uint8_t pin, bool openDrain); // false = push-pull
py32.digitalWrite(uint8_t pin, bool level);
bool py32.digitalRead(uint8_t pin);
```

### LED API (used for the 12 WS2812C strip)

```cpp
py32.setLedCount(uint8_t count);                       // 12 for Stack-chan
py32.setLedColor(uint8_t idx, uint8_t r, uint8_t g, uint8_t b);
py32.refreshLeds();                                    // pushes buffer → strip
```

The PY32 firmware bit-bangs the WS2812 timing internally; the
ESP32-S3 only sends I2C commands. The data line out of the PY32 is
**PY32 pin 13** — you must configure it as output / pull-up /
push-pull during init (see "RGB init sequence" below).

### Other (unused in Range B)

- `analogRead(channel)` — ADC channels 1..4
- `setPwmDuty / setPwmFrequency` — channels 0..3
- `readDeviceUID / readVersion`

## SCServo_lib — API summary

Class hierarchy: `SCS` → `SCSerial` → `SCSCL` (SCS-class commands).
Use `SCSCL`.

```cpp
SCSCL bus;
bus.begin(UART_NUM_1, 1000000, /*tx*/6, /*rx*/7);  // self-contained; no adapter
```

### Position / motion control

```cpp
// Set goal position; raw 0..1023, time in ms, speed (use 0 for instant)
bus.WritePos(uint8_t id, uint16_t pos, uint16_t time, uint16_t speed);

// Switch between position and PWM modes
bus.SwitchMode(int id, uint8_t mode);  // 0=Position, 1=PWM

// PWM (continuous-rotation) — values 0..1023
bus.WritePWM(uint8_t id, int16_t pwm);

// Read back
int bus.ReadPos(int id);            // current raw position
int bus.ReadMove(int id);           // moving status (non-zero = moving)
int bus.ReadLoad(int id);           // output % (0..1000)
int bus.ReadVoltage(int id);
int bus.ReadTemper(int id);

// Torque
bus.EnableTorque(uint8_t id, uint8_t enable);    // 0=off, 1=on
int bus.ReadToqueEnable(int id);
```

### Stack-chan servo IDs and ranges (from factory firmware)

| Axis | ID | Default zero pos | Raw range | Notes |
| --- | --- | --- | --- | --- |
| Yaw (X, horizontal) | 1 | 460 | 0..1000 | Supports PWM mode (continuous) |
| Pitch (Y, vertical) | 2 | 620 | 0..1000 | Position mode only |

Conversion (from `hal_servo.cpp`):
- `raw_pos = zero_pos + degrees * 16 / 50` (i.e., 1 raw step = 0.3125°)
- M5Stack stores per-servo zero positions in NVS under namespace
  `"servo"`, keys `"zero_pos_1"` / `"zero_pos_2"` — we can either
  reuse this convention or hard-code defaults

## RGB init sequence (factory firmware reference)

From `hal_io_expander.cpp` — order matters, do this once during
`StackchanBoard` construction after `PY32IOExpander_Class::begin()`
succeeds:

```cpp
// 1. VM rail control pin (PY32 pin 0)
py32.setDirection(0, true);       // output
py32.setPullMode(0, true);        // pull-up
py32.digitalWrite(0, true);       // VM ON (or false to keep off until needed)
vTaskDelay(pdMS_TO_TICKS(200));

// 2. WS2812 data line (PY32 pin 13)
py32.setDirection(13, true);      // output
py32.setPullMode(13, true);       // pull-up
py32.setDriveMode(13, false);     // push-pull
py32.setLedCount(12);
vTaskDelay(pdMS_TO_TICKS(200));

// 3. Initial clear (write twice; first write sometimes drops on cold boot)
for (int i = 0; i < 12; ++i) py32.setLedColor(i, 0, 0, 0);
py32.refreshLeds();
vTaskDelay(pdMS_TO_TICKS(50));
for (int i = 0; i < 12; ++i) py32.setLedColor(i, 0, 0, 0);
py32.refreshLeds();
```

## Servo init sequence (factory firmware reference)

From `hal_servo.cpp`:

```cpp
// VM rail must already be ON via py32.digitalWrite(0, true)
SCSCL bus;
bus.begin(UART_NUM_1, /*baud*/1000000, /*tx*/6, /*rx*/7);

// PING both servos as a liveness check; abort/retry on failure
// (PING is a built-in instruction in the protocol — exposed by SCS base class)
```

## `mclog` shim plan

The vendored sources (especially `hal_*.cpp`, but **not** the driver
headers/impls themselves) include `<mooncake_log.h>` and call
`mclog::tagInfo(tag, fmt, ...)`. We are NOT vendoring the M5Stack
factory `hal_*.cpp` files — we re-implement that wiring in
`stackchan_motion.cc` / `stackchan_rgb_led.cc` using `ESP_LOG`
directly. So for the **headers** and **driver impls** we vendor, no
shim is needed (they don't call mclog directly — only the factory
wrapper files do).

The `m5log_shim.h` file in this directory is therefore **optional**
and can be omitted unless we hit an mclog reference during the
build.

## Bottom line for implementation

When Tasks 4 / 5 / 6 / 7 land, the actual call pattern in our
`StackchanBoard` will be:

```cpp
// In StackchanBoard::InitializePy32(), with retry loop above
py32_ = new m5::PY32IOExpander_Class(i2c_bus_);
/* retry begin() up to 1200 ms */

// In StackchanBoard::InitializeRgbAndPower()
py32_->setDirection(0, true);  py32_->setPullMode(0, true);
py32_->digitalWrite(0, true);   // VM ON
py32_->setDirection(13, true); py32_->setPullMode(13, true);
py32_->setDriveMode(13, false);
py32_->setLedCount(12);

// In StackchanBoard::InitializeServos()
scs_ = new SCSCL();
scs_->begin(UART_NUM_1, 1000000, 6, 7);
// PING optional but recommended

// Per-frame LED render (in StackchanRgbLed task)
for (int i = 0; i < 12; ++i) py32_->setLedColor(i, r[i], g[i], b[i]);
py32_->refreshLeds();

// Per-state servo write (in StackchanMotion task)
scs_->WritePos(/*id*/1, /*pos*/460 + delta, /*time*/200, /*speed*/0);
```

## Upstream provenance

- Repo: https://github.com/m5stack/StackChan
- Commit: ea96a40bdcfb69dfabb1bb3cd1dfc373e814a24f
- Source paths within upstream:
  - `firmware/main/hal/drivers/PY32IOExpander_Class/PY32IOExpander_Class.{hpp,cpp}`
  - `firmware/main/hal/drivers/SCServo_lib/src/*`
  - `firmware/LICENSE` (copied to this directory as `LICENSE`)
- Reference wiring (NOT vendored, used as a model):
  - `firmware/main/hal/hal_io_expander.cpp`
  - `firmware/main/hal/hal_servo.cpp`
