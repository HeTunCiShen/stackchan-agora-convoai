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
| Servos (X 360° + Y 90°) | Feetech SCS-series, UART half-duplex | Stack-chan base |
| RGB LEDs (12 ×, assumed) | WS2812 (verify before final build) | Stack-chan base |
| Battery + charger | 550 mAh Li-Po | Stack-chan base |

**Critical fact:** Stack-chan's audio path = CoreS3's audio path. The
base contributes **no audio chips**. Therefore the existing
`main/boards/m5stack-core-s3/`'s `CoreS3AudioCodec` (AW88298 + ES7210
with `AUDIO_INPUT_REFERENCE=true` → AEC matrix `hardware_ref`) applies
directly without modification.

### Software layering

```
+-------------------------------------------------------+
|  StackchanBoard (extends WifiBoard)                   |
|  - overrides GetAudioCodec  -> CoreS3AudioCodec       |
|  - overrides GetDisplay     -> EmoteDisplay           |
|  - overrides GetLed         -> StackchanRgbLed   NEW  |
|  - overrides GetBacklight   -> CoreS3 PMIC adapter    |
|  - overrides GetBatteryLevel -> AXP2101               |
|  - owns StackchanMotion (servos)                 NEW  |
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
├── feetech_scs.{h,cc}          # NEW — Feetech SCS protocol over UART
├── stackchan_motion.{h,cc}     # NEW — motion sequences
└── stackchan_rgb_led.{h,cc}    # NEW — WS2812 via led_strip,
                                # state→colour mapping
```

### Feetech SCS UART driver

- Half-duplex UART at 1 Mbps (default for SCS-series)
- Packet format: `0xFF 0xFF <id> <len> <inst> <params...> <checksum>`
- Instructions used: WRITE (set goal position), PING (probe at boot),
  optional READ (position feedback for safety)
- Single UART port shared by both servos (different IDs);
  RX/TX direction may need an external GPIO if no bus tri-state buffer
- Bus parameters (port, baud, direction GPIO) declared in `config.h`,
  initialised in `StackchanBoard` constructor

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

### RGB LED (StackchanRgbLed, 12 × WS2812)

Driven via the `led_strip` managed component (already in
`dependencies.lock`):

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

### Step 2 — Add base peripherals (~3.5 days)

Each substep is verified independently before moving on:

| Substep | Days | Verification |
| --- | --- | --- |
| 2a — Feetech SCS UART driver | 1.0 | Ping both servos at boot; sweep test sequence runs |
| 2b — StackchanMotion + state hookup | 1.0 | Cycle states via touch, observe correct motion |
| 2c — WS2812 LED + state mapping | 0.5 | Each state shows correct colour pattern |
| 2d — Emote display swap + touch wiring | 0.5 | `EmoteDisplay` shows correct emoji per state; touch toggles |
| 2e — End-to-end smoke test | 0.5 | Full state cycle (touch → listen → speak → idle) with all three feedback channels in sync |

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

1. **LED chip is WS2812 — verify before final build.** Default
   assumption. Check by inspecting Stack-chan PCB or the M5Stack
   StackChan factory firmware source. If different (SK6812 / APA102 /
   etc.), swap the `led_strip` config.
2. **Servo UART port assignment.** TBD by tracing the base PCB or
   reading the StackChan factory source. Two candidate UART ports on
   ESP32-S3 (UART1 / UART2 — UART0 is the console).
3. **AXP2101 base rail.** Confirm whether the base's servo 5 V and
   LED power need an additional LDO enable beyond CoreS3's default
   PMIC configuration.
4. **`dependencies.lock` is `.gitignore`d.** Unusual for ESP-IDF
   projects. Discuss with upstream colleague at migration time
   (see `docs/upstream-merge-strategy.md`).
5. **Mic channel mapping.** Verify `MIC1 | MIC2 | MIC3` in
   `cores3_audio_codec.cc:67` is correct for Stack-chan's physical
   mic routing during Step 0 validation. May need to be
   `MIC2 | MIC3 | MIC4`.

## Decision record

| Decision | Choice | Reasoning |
| --- | --- | --- |
| Reuse strategy | α — board-level inside framework | Maximises framework reuse (AEC, Sentino, Application, Emote already done) |
| Agora link | Agora IoT SDK + Sentino | Framework default; user has no preference vs RTSA-Lite |
| Scope | B — event-demo grade | Shows servos + LED + voice; does not aim to fully replace factory firmware |
| Step 0 first | Yes — borrowed-shell validation | Lowest-cost hardware-compatibility check before forking |
| Wi-Fi provisioning | Hotspot SoftAP captive portal | Better UX than BluFi; zero new code; matches user intuition |
| Mouth-sync | State-machine animation only | Audience cannot distinguish from real sync; saves ~1 day |
| Servo driver location | Private to `m5stack-stackchan` initially | Promote to `components/` only if a second board adopts SCS |
| LED assumption | WS2812 (verify) | Most common in M5Stack ecosystem |

## Effort estimate

| Stage | Days |
| --- | --- |
| Step 0 borrowed-shell validation | 0.5 |
| Step 1 fork to `m5stack-stackchan` | 0.5 |
| Step 2a SCS UART driver | 1.0 |
| Step 2b StackchanMotion | 1.0 |
| Step 2c WS2812 LED | 0.5 |
| Step 2d Emote display + touch | 0.5 |
| Step 2e Integration smoke test | 0.5 |
| Step 3 Polish + rehearsal | 1.0 |
| **Subtotal** | **5.5** |
| 30% risk buffer | 1.5 |
| **Total** | **~7 days** |

## References

- [docs/aec-board-matrix.md](../../aec-board-matrix.md) — AEC mode definitions
- [docs/custom-board.md](../../custom-board.md) — board adaptation guide
- [docs/sentino-conversation.md](../../sentino-conversation.md) — Sentino link
- [docs/blufi.md](../../blufi.md) — BluFi (not used in this demo)
- [docs/upstream-merge-strategy.md](../../upstream-merge-strategy.md) — migration when upstream becomes available
- `main/boards/m5stack-core-s3/` — borrowed-shell reference and fork source
- `main/boards/sensecap-watcher/` — second `hardware_ref` AEC reference
