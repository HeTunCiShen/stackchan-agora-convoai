# Stack-chan Agora Demo — Design

- **Date:** 2026-05-12
- **Author:** Liang Zheng (with Claude)
- **Status:** Draft — pending user approval
- **Worktree / branch:** `feature/m5stack-stackchan`

## Goal

Port the Agora Conversational AI experience onto **M5Stack Stack-chan**
(CoreS3 variant, K151), replacing its factory xiaozhi-esp32 firmware so
the robot can hold real-time spoken conversations driven by an Agora
ConvoAI Agent (cloud ASR / LLM / TTS), with visual + motor feedback
(screen emote, servo motion, RGB LED state).

**Scope = Range B** (event-demo grade):

- Real-time bidirectional audio with the Agora Agent
- 2" LCD shows emote (idle / listening / speaking / error) via the
  framework's existing `EmoteDisplay`
- Two SCS servos perform attention motions tied to device state
- 12 × WS2812 RGB LEDs reflect state with colour patterns
- Hotspot SoftAP captive-portal Wi-Fi provisioning (no app needed)
- Touch toggle (FT6336U short-press) to start/stop a conversation
- AEC validated by ear in a half-duplex speaker-out + close-mic scenario

## Non-goals

Explicitly **not** in this scope:

- Audio-driven mouth-sync (state-machine animation is sufficient)
- BluFi BLE provisioning (Hotspot covers demo UX with zero new code)
- OTA, multi-language, factory reset UX
- Camera / video upstream (Stack-chan has 0.3MP camera but irrelevant for
  voice-first demo)
- IMU, NFC, IR, microSD usage
- Persisted user settings beyond what `esp-wifi-connect` already does

## Reuse strategy (decided)

**α — board-level reuse-in-place.** Stack-chan is added as a new
`main/boards/m5stack-stackchan/` board within the existing multi-board
ESP-IDF framework. It rides on the framework's `WifiBoard`,
`AudioCodec`, `EmoteDisplay`, `Application` state machine, Agora IoT SDK
+ Sentino link, AEC infrastructure, and existing managed components.

Per [docs/upstream-merge-strategy.md](../../upstream-merge-strategy.md),
discipline is to **add inside `main/boards/m5stack-stackchan/`** and to
avoid touching shared / common-layer files except for
`main/Kconfig.projbuild` and `main/CMakeLists.txt` (single-line additions
in isolated commits).

## Architecture

### Hardware mapping

| Component | Part | Location |
| --- | --- | --- |
| Main controller | ESP32-S3, 16 MB Flash, 8 MB PSRAM | CoreS3 main board |
| Audio ADC + reference channel | ES7210 | CoreS3 |
| Audio PA / DAC | AW88298 | CoreS3 |
| 2" LCD + touch | ILI9342 + FT6336U | CoreS3 |
| PMIC | AXP2101 | CoreS3 |
| IO Expander | AW9523 | CoreS3 |
| Camera (unused) | GC0308 | CoreS3 |
| Servos (X 360° + Y 90°) | 2 × Feetech **SCS0009**, UART half-duplex; **TX=GPIO6, RX=GPIO7** | Stack-chan base |
| RGB LEDs | 12 × **WS2812C** (two rows of 6) | Stack-chan base |
| **Base IO expander + LED controller + VM gate** | **PY32L020 (small ARM MCU with M5Stack firmware) @ I2C 0x6F (alt 0x71)** | Stack-chan base |
| Battery + charger | 550 mAh Li-Po, gauge via **INA226 @ I2C 0x41** | Stack-chan base |
| 3-zone capacitive touch (head pat) | Si12T @ I2C 0x68 | Stack-chan base (unused for Range B initial trigger; see Decision Record) |
| NFC reader (unused) | ST25R3916 @ I2C 0x50 | Stack-chan base |
| IR (unused) | IRM56384 RX on GPIO5, TX on GPIO10 | Stack-chan base |
| **Base I2C bus** | **G11 (SCL) / G12 (SDA), shared with CoreS3** | Same physical bus on I2C port 1 |

**Critical fact 1:** Stack-chan's audio path = CoreS3's audio path. The
base contributes **no audio chips**. Therefore the existing
`main/boards/m5stack-core-s3/`'s `CoreS3AudioCodec` (AW88298 + ES7210
with `AUDIO_INPUT_REFERENCE=true` → AEC matrix `hardware_ref`) applies
directly without modification.

**Critical fact 2:** The Stack-chan base does **not** expose direct
ESP32-S3 GPIO control over RGB LEDs or servo power. Both are gated
through the **PY32L020** — a small ARM MCU running M5Stack-supplied
firmware that accepts high-level commands over I2C (e.g., "set LED N
to colour RGB" / "enable VM rail"). This rules out the standard
`led_strip` managed component, which expects direct RMT/SPI peripheral
access for WS2812 bit-banging. The PY32L020 I2C protocol is fully
implemented in M5Stack's factory firmware at
https://github.com/m5stack/StackChan as a clean ESP-IDF C++ driver
(`firmware/main/hal/drivers/PY32IOExpander_Class/`) released under MIT
license. We **vendor** that source under
`main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/` and use
it directly (see "Pre-Step-0 driver review" below and
[path-selection rationale](2026-05-12-path-selection-rationale.md)).

### Software layering

```
+-------------------------------------------------------+
|  StackchanBoard (extends WifiBoard)                   |
|  - overrides GetAudioCodec  -> CoreS3AudioCodec       |
|  - overrides GetDisplay     -> EmoteDisplay           |
|  - overrides GetLed         -> StackchanRgbLed   NEW  |
|  - overrides GetBacklight   -> CoreS3 PMIC adapter    |
|  - overrides GetBatteryLevel -> AXP2101 (+INA226 TBD) |
|  - owns PY32IOExpander_Class (MIT, vendored)     NEW  |
|  - owns StackchanMotion (uses vendored SCServo)  NEW  |
+-------------------------------------------------------+
|  Application (existing, untouched)                    |
|  - device state machine: idle / listening /           |
|    speaking / error                                   |
|  - Sentino session create                             |
|  - Agora RTC join + audio up/down                     |
|  - datastream dispatch                                |
+-------------------------------------------------------+
|  Sentino API -> Agora ConvoAI Agent (cloud)           |
|  Agora RTC bidirectional audio + datastream           |
+-------------------------------------------------------+
```

### Data flow

1. Touch short-press (FT6336U) → `Application::ToggleChatState()`
2. App calls Sentino → receives channel + token → joins Agora RTC
3. Mic PCM (ES7210 at 24 kHz, 3 channels: mic1 + mic2 + ref) →
   `CoreS3AudioCodec::Read` → common AFE with `hardware_ref` →
   upstream encode → Agora RTC publish
4. Subscribed remote audio → decode → `CoreS3AudioCodec::Write` →
   AW88298 → speaker
5. Each device state transition fires:
   - `EmoteDisplay::SetEmotion()` (existing framework)
   - `StackchanRgbLed::SetState()` (new)
   - `StackchanMotion::OnStateChange()` (new — small motion script)

## Components

### Directory layout

```
main/boards/m5stack-stackchan/
├── README.md
├── config.h                    # GPIO + I2S/I2C pins (clone of core-s3)
├── config.json                 # build target = esp32s3
├── sdkconfig.defaults          # flash 16M, partition, USE_DEVICE_AEC=y,
│                               # Hotspot provisioning, Emote display flags
├── m5stack_stackchan.cc        # StackchanBoard class (clone of core-s3
│                               # + servo/LED/motion additions)
├── cores3_audio_codec.{h,cc}   # copy of m5stack-core-s3 version
├── stackchan_motion.{h,cc}     # NEW — motion sequences (X/Y nods,
│                               # gaze sway); calls SCServo + PY32 VM_EN
├── stackchan_rgb_led.{h,cc}    # NEW — state→colour patterns;
│                               # calls PY32IOExpander_Class.setLedColor
└── vendor/m5stack-stackchan-MIT/  # MIT-licensed source from
    ├── LICENSE                    # https://github.com/m5stack/StackChan
    ├── README.md                  # attribution + upstream URLs
    ├── PY32IOExpander_Class/      # PY32L020 driver
    │   ├── PY32IOExpander_Class.hpp
    │   └── PY32IOExpander_Class.cpp
    └── SCServo_lib/               # Feetech SCS0009 driver
        └── src/...
```

### Feetech SCS UART driver (vendored)

- Servo model: **SCS0009** (per M5Stack docs)
- UART pins: **TX=GPIO6, RX=GPIO7** (confirmed by M5Stack docs); UART
  port to be chosen at implementation time (UART1 or UART2 — UART0 is
  the console)
- Driver source is **vendored from M5Stack/StackChan** under
  `vendor/m5stack-stackchan-MIT/SCServo_lib/` (MIT-licensed).
  The vendored library covers SCS0009 packet construction,
  `WritePos` / `Ping` / `ReadPos` instructions, and baud-rate /
  ID configuration. We do **not** rewrite this from scratch.
- Local adaptation: wire the library's serial-IO callbacks to ESP-IDF
  `uart_driver_install` + `uart_write/read_bytes`, replace any
  M5Stack-specific logger with `ESP_LOG`
- Baud rate: per the vendored source — verify the constant during
  Pre-Step-0 driver review
- Two servos with different IDs share the same UART bus (full-duplex
  TX/RX exposed on the base — no direction-GPIO needed)
- **Power gating:** before any servo command, the **VM rail** must be
  enabled via the PY32L020 I2C expander (Critical fact 2). Without this
  the servos are unpowered and PING will time out

### Motion sequences (StackchanMotion)

Non-blocking, driven by a low-priority FreeRTOS task observing
device state changes:

| Device state | Motion |
| --- | --- |
| `idle` | gentle gaze sway: ±5° X every ~4 s, Y level |
| `listening` | head tilts slightly forward (Y +10°), still |
| `speaking` | small Y nods every ~1.5 s ("head bob while talking") |
| `error` | sharp head shake: X swing ±20° twice |

The voice path **must not** be affected by servo timing. Servo writes
happen on their own task; if a write fails the state machine logs and
moves on.

### RGB LED (StackchanRgbLed, 12 × WS2812C via vendored PY32L020 driver)

The base's 12 WS2812C LEDs are **not** driven by direct ESP32-S3 GPIO.
They are driven by the **PY32L020 I2C expander** running M5Stack
firmware (Critical fact 2 above).

Implementation:

- The PY32L020 driver is **vendored** from M5Stack/StackChan as
  `vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/`. Its public
  API includes `setLedCount(n)`, `setLedColor(idx, r, g, b)`,
  `setLedData(buf, len)`, `refreshLeds()`, plus general
  `digitalWrite` / `analogRead` / `setPwmDuty` for the expander pins
- `StackchanRgbLed` is a thin C++ wrapper that owns one
  `PY32IOExpander_Class` instance and exposes
  `SetState(DeviceState)` → pattern frames composed in a
  low-priority FreeRTOS task
- The same `PY32IOExpander_Class` instance is shared with
  `StackchanMotion` to flip the VM rail via `digitalWrite` (or a
  dedicated `enableVm()` method, depending on the vendored API). I2C
  bus access is mutex-guarded
- Local adaptation: M5Stack's logger calls inside the vendored file
  are remapped to `ESP_LOG` via a thin shim header so the vendored
  source itself stays untouched

State → pattern mapping:

| Device state | Pattern | Colour |
| --- | --- | --- |
| boot | sweep | white |
| idle | slow breathe | cyan |
| listening | gradient fill | green |
| speaking | warm pulse | amber |
| error | rapid blink ×3 | red |

### Common-layer touch points (must remain minimal)

`main/Kconfig.projbuild` — append at end of `choice BOARD_TYPE`:

```kconfig
config BOARD_TYPE_M5STACK_STACKCHAN
    bool "M5Stack Stack-chan (K151 / CoreS3)"
    depends on IDF_TARGET_ESP32S3
```

`main/CMakeLists.txt` — append at end of the elseif chain:

```cmake
elseif(CONFIG_BOARD_TYPE_M5STACK_STACKCHAN)
    set(BOARD_TYPE "m5stack-stackchan")
    set(BUILTIN_TEXT_FONT font_puhui_basic_20_4)
    set(BUILTIN_ICON_FONT font_awesome_20_4)
    set(DEFAULT_EMOJI_COLLECTION twemoji_64)
```

Each of these is a single-line / single-block addition, committed
separately so it can be migrated to upstream as a tiny PR per
`docs/upstream-merge-strategy.md`.

## Execution path

### Pre-Step-0 — Vendored-driver review + adapter design (~0.5 day)

The PY32L020 and SCS0009 drivers are already implemented (MIT) in the
M5Stack/StackChan factory firmware. Before any hardware-on work, clone
https://github.com/m5stack/StackChan and:

1. Read `firmware/main/hal/drivers/PY32IOExpander_Class/*` and document
   in `vendor/m5stack-stackchan-MIT/README.md`:
    - The exact API used by Stack-chan's LED control
    - Whether VM_EN is via a `digitalWrite` on a named expander pin or
      a dedicated method
    - I2C bus / address requirements + any boot-time `begin()` handshake
2. Read `firmware/main/hal/drivers/SCServo_lib/*` and document:
    - SCS0009 default baud rate constant
    - Serial-IO callback structure (this is what we adapt to ESP-IDF
      `uart_*` API)
3. Read `firmware/main/hal/hal_io_expander.cpp` and `hal_servo.cpp` to
   confirm how M5Stack wires the drivers in their factory firmware —
   this is the reference behaviour we match
4. Plan the **logger shim** so the vendored sources compile inside our
   project without modification (M5Stack's logger → `ESP_LOG`)
5. **Si12T 3-zone touch protocol** — register map, not used in Range
   B but worth a quick read for future polish

**Outputs:**

- `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/README.md`
  with API summary, attribution, upstream URL
- Mental model for which thin wrappers we need (`stackchan_rgb_led`,
  `stackchan_motion`)

Once this is done, Step 1 / Step 2a / Step 2c become small mechanical
work.

### Step 0 — Borrowed-shell validation (~0.5 day)

Build the existing `m5stack-core-s3` board as-is, flash it to
Stack-chan hardware. Goal: confirm that audio path, AEC, touch,
display, and Wi-Fi all work on Stack-chan with **zero modifications**.
This is the fastest, lowest-cost way to validate the
hardware-compatibility hypothesis before investing in a new board
directory.

```bash
get_idf
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
python scripts/select_board.py m5stack-core-s3

# Edit main/agora_project_config.h with Sentino credentials (see README_zh.md)
idf.py build
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

**Pass criteria:**

- Stack-chan boots cleanly (no panics in monitor)
- Hotspot SSID appears, captive portal accepts Wi-Fi credentials
- 30-second voice conversation with the Agent completes successfully
- AEC is sufficient: speaker output at typical demo volume does not
  cause the Agent to mistakenly act on its own playback

**Fail-mode triage:**

| Symptom | Most likely cause | Where to look |
| --- | --- | --- |
| I2C devices missing in `I2cDetect` log | AW9523 init order or PMIC rail issue | `m5stack_core_s3.cc:184-193` (AXP2101/AW9523 init) |
| Audio output silent | AW88298 reset via AW9523 P0 not firing | `m5stack_core_s3.cc:67-74` (`ResetAw88298`) |
| AEC poor (audible echo into ASR) | ES7210 channel mask wrong for Stack-chan routing | `cores3_audio_codec.cc:67` — try `MIC2|MIC3|MIC4` |
| Hotspot doesn't appear | Hotspot menuconfig disabled or stale Wi-Fi creds | `menuconfig WiFi Configuration Method`; clear NVS `wifi` namespace |
| Servos/LEDs unpowered | AXP2101 base rail (LDO) not enabled | Compare with M5Stack StackChan factory firmware source |

### Step 1 — Fork to `m5stack-stackchan` (~0.5 day)

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
cp -R main/boards/m5stack-core-s3 main/boards/m5stack-stackchan
# Rename class M5StackCoreS3Board -> StackchanBoard
# Update DECLARE_BOARD, README, config.json:name -> m5stack-stackchan
# Edit main/Kconfig.projbuild + main/CMakeLists.txt as above
#   (in two separate small commits, see upstream-merge-strategy.md)

python scripts/select_board.py m5stack-stackchan
idf.py build
idf.py flash monitor
```

**Pass criteria:** functionally identical to Step 0 (no regressions),
but built from the new board directory. This creates the safe
container for all subsequent base-specific additions and gives
Stack-chan its own OTA channel identity (per
`docs/custom-board.md` warning).

### Step 2 — Add base peripherals (~2.5 days)

Each substep is verified independently before moving on:

| Substep | Days | Verification |
| --- | --- | --- |
| 2a — Vendor SCS0009 lib + UART adapter | 0.3 | `PING` both servos at boot; sweep test runs after VM_EN |
| 2b — StackchanMotion + state hookup | 1.0 | Cycle states via touch, observe correct motion; motion stops cleanly when VM is disabled |
| 2c — Vendor PY32IOExpander_Class + state→colour wrapper | 0.3 | Each state shows correct colour pattern; LED refresh latency under 50 ms |
| 2d — Emote display swap + FT6336U touch | 0.5 | `EmoteDisplay` shows correct emoji per state; LCD short-press toggles chat |
| 2e — End-to-end smoke test | 0.4 | Full state cycle (touch → listen → speak → idle) with all three feedback channels in sync |

For 2d: switch from CoreS3's `SpiLcdDisplay` to `EmoteDisplay` requires
adding to `sdkconfig.defaults`:

```text
CONFIG_USE_EMOTE_MESSAGE_STYLE=y
CONFIG_FLASH_EXPRESSION_ASSETS=y
```

### Step 3 — Polish + demo rehearsal (~1 day)

- AEC tuning if `hardware_ref` alone is insufficient
  (`CONFIG_USE_DEVICE_AEC=y` + software refinement)
- Motion timing/amplitude tuning for visual aesthetic
- LED brightness for ambient demo room
- Conversation persona prompt tuning in Sentino studio
- Recovery testing: Wi-Fi drop, Agent timeout, low battery

## Error handling

| Failure | Detection | Recovery |
| --- | --- | --- |
| Wi-Fi disconnect mid-call | `wifi_event` STA_DISCONNECTED | App enters error state, LED red, automatic reconnect attempts |
| Agora Agent crash / drops | RTC `user-left` for agent UID | App ends call, returns to idle |
| Sentino API failure | HTTP non-2xx | error state, retry once, then surface via LED + emote |
| AEC misbehaving (audible echo loop into ASR) | Manual ear check during validation | Iterate ES7210 channel mask; verify `AUDIO_INPUT_REFERENCE` semantics |
| Servo timeout / unresponsive | SCS READ returns no response | Log, skip motion update, voice path continues uninterrupted |
| Touch IC absent at boot | FT6336 I2C probe fails | Log, continue without touch input (voice-only) |
| Battery low | AXP2101 reports < 15% | LED breathes red between frames; keep operating |

## Testing

**There are no host-side automated tests for this firmware project.**
Verification is manual on-device, structured by the per-step pass
criteria above. Before declaring a step complete, the following
checklist runs end-to-end:

- [ ] Cold boot to idle with no errors in `idf.py monitor`
- [ ] Hotspot captive portal appears and accepts credentials
- [ ] Voice conversation completes (≥ 30 s, at least 3 turns)
- [ ] AEC sufficient: speaker output at demo volume does not falsely
      trigger the Agent on its own playback
- [ ] State transitions are reflected on LCD + LED (+ servos from Step 2b)
- [ ] Recovery from forced Wi-Fi disconnect within ~10 s of reconnect
- [ ] 5 consecutive conversations with no regression

## Open questions / TODO

1. ~~**LED chip / WS2812 verification.**~~ **RESOLVED** —
   12 × WS2812C driven via PY32L020. We vendor M5Stack's MIT driver.
2. ~~**Servo UART port assignment.**~~ **PARTIALLY RESOLVED** —
   pins are TX=GPIO6 / RX=GPIO7. UART instance (UART1 vs UART2)
   chosen at implementation time.
3. ~~**AXP2101 base rail.**~~ **RESOLVED** — VM rail is gated by
   PY32L020, not an AXP2101 LDO. Method (`digitalWrite` vs dedicated
   API) confirmed during Pre-Step-0 driver review.
4. ~~**PY32L020 I2C command set.**~~ **RESOLVED** — provided by
   the vendored MIT driver from M5Stack/StackChan. No reverse
   engineering required.
5. ~~**SCS0009 baud rate.**~~ **RESOLVED** — encoded in the
   vendored SCServo_lib. Read it once during Pre-Step-0.
6. ~~**Mic channel mapping**~~ **RESOLVED (Task 3)** — borrowed-shell
   validation showed the real mic is on TDM slot 0, not slot 1 as
   assumed by `m5stack-core-s3`. Fix: switched the board to
   `software_ref(common)` path via `AUDIO_INPUT_REFERENCE=false` +
   `ES7210_SEL_MIC1` only + `BOARD_TYPE_M5STACK_STACKCHAN` added to
   `USE_DEVICE_AEC` Kconfig whitelist. AEC validated on hardware.
7. **Primary chat trigger** — LCD FT6336U short-press (already in
   m5stack-core-s3) vs Si12T 3-zone touch on the head (more natural
   for a desktop robot but needs a new I2C driver). Default is
   FT6336U for Range B; Si12T deferred to a future polish iteration.
8. **`dependencies.lock` is `.gitignore`d.** Unusual for ESP-IDF
   projects. Discuss with upstream colleague at migration time
   (see [docs/upstream-merge-strategy.md](../../upstream-merge-strategy.md)).
9. **State UI never transitions to "speaking".** Observed during
   Task 3 voice validation and re-investigated during Task 10 (2026-05-14):
   conversation works (Agent replies audibly, AEC works), but
   `Application` state stays on `listening` throughout.

   **Original hypothesis (now superseded)**: `agent_uid_hint=0` from
   Sentino prevents binding remote audio to the Speaking state.

   **Actual root cause**: `kDeviceStateSpeaking` is **dead code in
   the framework's Agora ConvoAI path**. `grep -r "SetDeviceState.*Speaking" main/`
   returns zero matches — no path anywhere in `main/` ever triggers
   the Speaking state. Only `OnDeviceStateChanged`'s switch case at
   `application.cc:908` handles it. The Speaking state was inherited
   from the older half-duplex xiaozhi WebSocket protocol where the
   server sent an explicit "I'm speaking now" message; the new
   full-duplex Agora audio bridge has no equivalent signal at the
   `Application` layer. No board-level workaround is possible
   without:
     - a hook in `main/audio/` or `main/agora/` that fires
       `SetDeviceState(kDeviceStateSpeaking)` when remote audio
       frames arrive (and back to Listening when silent — implies a
       simple VAD), or
     - Sentino-side `display_emotion`/datastream signaling (currently
       intentionally disabled per Q#11 mitigation).

   **Status**: defer to a dedicated framework PR / upstream
   coordination. Not in this branch's scope per
   `docs/upstream-merge-strategy.md`. Cosmetic for Range B (audio
   loop is functional; LED + servo state animations both still work
   for Listening; Speaking-specific animations are written but never
   execute).
11. **Framework crash on `display_weather` datastream action.**
    Reproducible by asking the Agent about the weather. Stack trace
    ends in `I2cDevice::ReadRegs` (Ft6336 touch poll), root cause is
    I2C bus contention between the touchpad's 20 ms poll timer and
    whatever the weather-card renderer is poking on the same I2C
    bus (likely AXP2101 backlight or AW9523 LCD reset). The framework
    file `main/boards/common/i2c_device.cc:34` uses `ESP_ERROR_CHECK`
    (hard panic) instead of `ESP_ERROR_CHECK_WITHOUT_ABORT`, so a
    transient I2C timeout crashes the device.

    - This is a **pre-existing framework bug**, not introduced by the
      Stack-chan board. Reproducible on m5stack-core-s3 too.
    - Proper fix: add a mutex to `I2cDevice` covering the shared
      I2C bus (framework-level work; belongs upstream).
    - Quick patch (if needed for demo safety): one-line change to
      `i2c_device.cc:34` swapping `ESP_ERROR_CHECK` →
      `ESP_ERROR_CHECK_WITHOUT_ABORT`. Carries a `[needed-for-stackchan]`
      tag for migration, but is otherwise tiny.
    - **Range B mitigation**: Sentino agent persona prompt should
      discourage proactive weather-card emission. Demo script avoids
      "what's the weather?".

10. **Audio quality tuning.** Mic sensitivity feels low and speaker
    output feels quiet. Several knobs:
    - `CoreS3AudioCodec` constructor sets `input_gain_ = 30` (ES7210
      register; range is per-driver, often 0..30)
    - Framework `output_volume_` defaults to 10 and persists in NVS
      (`audio` namespace, key `output_volume`); raise default or
      call `SetOutputVolume()` from board ctor
    - `AW88298` codec config in `CoreS3AudioCodec::CoreS3AudioCodec`
      has `pa_voltage`, `codec_dac_voltage`, `pa_gain` — adjustable
    Address all three together during Task 10 polish.

## Decision record

| Decision | Choice | Reasoning |
| --- | --- | --- |
| Path | **α' — board-level in framework + MIT-vendored drivers** from m5stack/StackChan | See [path-selection rationale](2026-05-12-path-selection-rationale.md). Dominates α (saves ~3 days, eliminates PY32L020 risk) and γ (cleaner module boundary). |
| Agora link | Agora IoT SDK + Sentino | Framework default; user has no preference vs RTSA-Lite |
| Scope | B — event-demo grade | Shows servos + LED + voice; does not aim to fully replace factory firmware |
| Step 0 first | Yes — borrowed-shell validation | Lowest-cost hardware-compatibility check before forking |
| Wi-Fi provisioning | Hotspot SoftAP captive portal | Better UX than BluFi; zero new code; matches user intuition |
| Mouth-sync | State-machine animation only | Audience cannot distinguish from real sync; saves ~1 day |
| PY32L020 driver | Vendor M5Stack's MIT source under `vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/` | Their driver is clean ESP-IDF C++ with the API we need; MIT permits redistribution with copyright preserved |
| SCS0009 driver | Vendor M5Stack's MIT source under `vendor/m5stack-stackchan-MIT/SCServo_lib/` | Same reasoning; SCS0009 protocol is non-trivial and well-tested in factory firmware |
| LED control path | Via vendored PY32IOExpander_Class, not direct ESP32 GPIO | Forced by M5Stack base design (Critical fact 2) — no `led_strip` |
| Servo power gating | PY32L020 VM enable before any SCS write | M5Stack base wiring — VM rail is gated, not always-on |
| Primary chat trigger | FT6336U LCD short-press (Range B initial) | Reuses m5stack-core-s3's existing `PollTouchpad`; Si12T head-pat deferred |

## Effort estimate

| Stage | Days |
| --- | --- |
| Pre-Step-0 vendored-driver review + adapter design | 0.5 |
| Step 0 borrowed-shell validation | 0.5 |
| Step 1 fork to `m5stack-stackchan` | 0.5 |
| Step 2a Vendor SCS0009 lib + UART adapter | 0.3 |
| Step 2b StackchanMotion (+ VM_EN gating) | 1.0 |
| Step 2c Vendor PY32IOExpander_Class + LED wrapper | 0.3 |
| Step 2d Emote display + FT6336U touch | 0.5 |
| Step 2e Integration smoke test | 0.4 |
| Step 3 Polish + rehearsal | 1.0 |
| **Subtotal** | **5.0** |
| 30% risk buffer | 1.0 |
| **Total** | **~6 days** |

## References

- [docs/aec-board-matrix.md](../../aec-board-matrix.md) — AEC mode definitions
- [docs/custom-board.md](../../custom-board.md) — board adaptation guide
- [docs/sentino-conversation.md](../../sentino-conversation.md) — Sentino link
- [docs/blufi.md](../../blufi.md) — BluFi (not used in this demo)
- [docs/upstream-merge-strategy.md](../../upstream-merge-strategy.md) — migration when upstream becomes available
- `main/boards/m5stack-core-s3/` — borrowed-shell reference and fork source
- `main/boards/sensecap-watcher/` — second `hardware_ref` AEC reference
- https://docs.m5stack.com/zh_CN/StackChan — official M5Stack hardware spec
- https://github.com/m5stack/StackChan — factory firmware source, primary
  reference for Pre-Step-0 recon (PY32L020 protocol, SCS0009 baud)
