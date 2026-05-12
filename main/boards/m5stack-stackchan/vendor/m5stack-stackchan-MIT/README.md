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

## Directory contents (when populated by Task 5)

```
vendor/m5stack-stackchan-MIT/
├── LICENSE                       # M5Stack's MIT, verbatim
├── README.md                     # this file
└── PY32IOExpander_Class/
    ├── PY32IOExpander_Class.hpp  # from firmware/main/hal/drivers/...
    └── PY32IOExpander_Class.cpp
```

> **`SCServo_lib/` is intentionally absent.** M5Stack's upstream copy
> ships a `LICENSE.txt` that declares **GPL v3** (Copyright FEETECH RC
> Model Co., Ltd), even though M5Stack's top-level `firmware/LICENSE`
> advertises MIT. Linking GPL v3 code into our firmware would force
> the entire combined work — including the proprietary Agora IoT SDK
> static libs — to be distributed under GPL v3, which we cannot
> comply with. The project therefore **re-implements the Feetech SCS
> protocol from the public spec under MIT** at
> `../../feetech_scs.{h,cc}` (note: at the board top level, **not**
> under this `vendor/` tree, because it is original work). See
> `docs/superpowers/specs/2026-05-12-path-selection-rationale.md`
> §"Late finding: SCServo_lib rejected (GPL v3 contamination)" for
> the full rationale.

## What we DO NOT need

- **No SCServo UART adapter.** Our `feetech_scs.cc` calls
  `uart_driver_install` + `uart_param_config` + `uart_set_pin`
  directly in `FeetechScsBus::Begin()`.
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

## Feetech SCS — handled by our own MIT driver

The SCS protocol layer lives at the **board top level** (not under
`vendor/`) as `main/boards/m5stack-stackchan/feetech_scs.{h,cc}`. It is
original work, clean-room re-implemented from the public Feetech /
Dynamixel-style protocol spec, MIT-licensed. The API exposed is
deliberately minimal — only what Stack-chan motion needs:

```cpp
stackchan::FeetechScsBus bus;
bus.Begin(UART_NUM_1, 1000000, /*tx*/GPIO_NUM_6, /*rx*/GPIO_NUM_7);

bool ok = bus.Ping(/*id*/1);
bus.WritePos(/*id*/1, /*pos*/460, /*time_ms*/200, /*speed*/0);
int present = bus.ReadPos(/*id*/2);
```

Notably **absent** compared to M5Stack's vendored `SCSCL` API:
`SwitchMode` (PWM/continuous mode), `WritePWM`, `ReadMove`, `ReadLoad`,
`ReadVoltage`, `ReadTemper`, `EnableTorque`. None are needed for
Range B head motion; they can be added later if Range C requires them.

### Stack-chan servo IDs and ranges (from factory firmware reference)

| Axis | ID | Default zero pos | Raw range | Notes |
| --- | --- | --- | --- | --- |
| Yaw (X, horizontal) | 1 | 460 | 0..1000 | (Continuous mode not exposed by our driver) |
| Pitch (Y, vertical) | 2 | 620 | 0..1000 | Position mode only |

Conversion (from `hal_servo.cpp`, used only as a numerical reference):
- `raw_pos = zero_pos + degrees * 16 / 50` (i.e., 1 raw step = 0.3125°)
- M5Stack stores per-servo zero positions in NVS under namespace
  `"servo"`, keys `"zero_pos_1"` / `"zero_pos_2"`. Whether to reuse this
  convention or hard-code defaults is decided by `StackchanMotion`, not
  by the SCS driver.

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

## Servo init sequence (our own driver)

```cpp
// VM rail must already be ON via py32.digitalWrite(0, true)
stackchan::FeetechScsBus bus;
bus.Begin(UART_NUM_1, /*baud*/1000000, /*tx*/GPIO_NUM_6, /*rx*/GPIO_NUM_7);

// PING both servos as a liveness check before issuing motion commands.
if (!bus.Ping(1) || !bus.Ping(2)) {
    ESP_LOGW(TAG, "servo ping failed; check VM rail and wiring");
}
```

## `mclog` shim plan

The PY32 driver impl/headers we vendor do **not** call `mclog`
directly — only M5Stack's factory wrapper files (`hal_*.cpp`) do, and
we are not vendoring those. We re-implement the wiring in
`stackchan_motion.cc` / `stackchan_rgb_led.cc` using `ESP_LOG`. No
shim file is required at this time.

## Bottom line for implementation

When Tasks 5 / 6 / 7 land, the actual call pattern in our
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
scs_bus_.Begin(UART_NUM_1, 1000000, GPIO_NUM_6, GPIO_NUM_7);
// PING optional but recommended

// Per-frame LED render (in StackchanRgbLed task)
for (int i = 0; i < 12; ++i) py32_->setLedColor(i, r[i], g[i], b[i]);
py32_->refreshLeds();

// Per-state servo write (in StackchanMotion task)
scs_bus_.WritePos(/*id*/1, /*pos*/460 + delta, /*time_ms*/200, /*speed*/0);
```

## Upstream provenance

- Repo: https://github.com/m5stack/StackChan
- Commit: ea96a40bdcfb69dfabb1bb3cd1dfc373e814a24f
- Source paths within upstream:
  - `firmware/main/hal/drivers/PY32IOExpander_Class/PY32IOExpander_Class.{hpp,cpp}` (MIT — vendored)
  - ~~`firmware/main/hal/drivers/SCServo_lib/src/*`~~ — **GPL v3, NOT vendored**;
    Feetech SCS protocol re-implemented from public spec under MIT at
    `main/boards/m5stack-stackchan/feetech_scs.{h,cc}`
  - `firmware/LICENSE` (copied to this directory as `LICENSE`)
- Reference wiring (NOT vendored, used as a model):
  - `firmware/main/hal/hal_io_expander.cpp`
  - `firmware/main/hal/hal_servo.cpp`
