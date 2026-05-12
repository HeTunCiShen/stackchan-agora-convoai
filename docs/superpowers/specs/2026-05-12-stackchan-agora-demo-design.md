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
access for WS2812 bit-banging. The PY32L020 I2C command set is not
published on the M5Stack docs page and must be reverse-engineered from
the factory firmware at https://github.com/m5stack/StackChan before
Step 2c can begin (see "Pre-Step-0 recon" below).

### Software layering

```
+-------------------------------------------------------+
|  StackchanBoard (extends WifiBoard)                   |
|  - overrides GetAudioCodec  -> CoreS3AudioCodec       |
|  - overrides GetDisplay     -> EmoteDisplay           |
|  - overrides GetLed         -> StackchanRgbLed   NEW  |
|  - overrides GetBacklight   -> CoreS3 PMIC adapter    |
|  - overrides GetBatteryLevel -> AXP2101 (+INA226 TBD) |
|  - owns Py32L020Client (I2C @ 0x6F)              NEW  |
|  - owns StackchanMotion (SCS0009 over UART)      NEW  |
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
├── py32l020_client.{h,cc}      # NEW — I2C client for the base's
│                               # PY32L020 (LED frames + VM_EN gate)
├── feetech_scs.{h,cc}          # NEW — SCS0009 protocol over UART
│                               # (TX=G6 / RX=G7, 1 Mbps)
├── stackchan_motion.{h,cc}     # NEW — motion sequences; uses
│                               # py32l020_client to gate VM rail
└── stackchan_rgb_led.{h,cc}    # NEW — state→colour patterns,
                                # writes frames via py32l020_client
```

### Feetech SCS UART driver

- Servo model: **SCS0009** (per M5Stack docs)
- UART pins: **TX=GPIO6, RX=GPIO7** (confirmed by M5Stack docs); UART
  port to be chosen at implementation time (UART1 or UART2 — UART0 is
  the console)
- Baud rate: SCS0009 default is **1 Mbps**; verify against M5Stack's
  StackChan Arduino library during Pre-Step-0 recon
- Packet format: `0xFF 0xFF <id> <len> <inst> <params...> <checksum>`
- Instructions used: WRITE (set goal position), PING (probe at boot),
  optional READ (position feedback for safety)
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

### RGB LED (StackchanRgbLed, 12 × WS2812C via PY32L020)

The base's 12 WS2812C LEDs are **not** driven by direct ESP32-S3 GPIO.
They are driven by the **PY32L020 I2C expander** running M5Stack
firmware (Critical fact 2 above). `StackchanRgbLed` is an **I2C client
of the PY32L020**, not a consumer of the `led_strip` managed component.

Implementation:

- Open I2C transaction → PY32L020 @ 0x6F (or 0x71) → write a command
  frame encoding `(led_index, R, G, B)` (and likely brightness)
- The exact frame format is **not on the M5Stack docs page** and must
  be reverse-engineered from the StackChan Arduino library — see the
  **Pre-Step-0 recon** subtask in Execution Path
- Patterns (breathe / pulse / sweep) compose sequences of frames on a
  dedicated low-priority FreeRTOS task
- The same PY32L020 is also used by `StackchanMotion` (indirectly) to
  enable the VM rail before issuing servo commands — both clients
  share the I2C bus mutex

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

### Pre-Step-0 — M5Stack StackChan factory firmware recon (~0.5 day)

Before any hardware-on work, clone https://github.com/m5stack/StackChan
and answer:

1. **PY32L020 I2C protocol** — command frame layout for:
    a. setting a single WS2812C LED (index, R, G, B)
    b. setting all 12 LEDs in one transaction (if supported)
    c. enabling/disabling the VM rail (servo power)
2. **SCS0009 baud rate** — confirm whether M5Stack uses 1 Mbps or a
   different default
3. **PY32L020 firmware initialisation** — is there any I2C handshake
   required at boot before commands take effect (reset register, mode
   register, etc.)?
4. **Si12T 3-zone touch protocol** — register map, even if not used
   in Range B (helpful for later)

Output of this subtask: a short markdown note checked in alongside
this spec at `docs/superpowers/specs/2026-05-12-stackchan-py32l020-protocol.md`
summarising findings. This unblocks Step 2c (LED) and Step 2b (motion
power gating).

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

### Step 2 — Add base peripherals (~4.5 days)

Each substep is verified independently before moving on:

| Substep | Days | Verification |
| --- | --- | --- |
| 2a — SCS0009 UART driver | 1.0 | PING both servos at boot; sweep test sequence runs after `Py32L020Client::EnableVm()` |
| 2b — StackchanMotion + state hookup (+VM_EN) | 1.0 | Cycle states via touch, observe correct motion; verify motion stops cleanly when VM is disabled |
| 2c — WS2812C LED via PY32L020 I2C | 1.5 | Each state shows correct colour pattern; LED frame round-trip latency under 50 ms |
| 2d — Emote display swap + FT6336U touch | 0.5 | `EmoteDisplay` shows correct emoji per state; LCD short-press toggles chat |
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

1. ~~**LED chip is WS2812 — verify.**~~ **RESOLVED** by
   https://docs.m5stack.com/zh_CN/StackChan: 12 × WS2812C driven via
   PY32L020 I2C expander. Implementation impact captured in
   Critical fact 2 and the RGB LED component section.
2. ~~**Servo UART port assignment.**~~ **PARTIALLY RESOLVED** —
   pins are TX=GPIO6 / RX=GPIO7 (M5Stack docs). Choice of ESP32-S3
   UART instance (UART1 vs UART2) deferred to implementation.
3. ~~**AXP2101 base rail.**~~ **RESOLVED** — servo power is on the
   "VM" rail gated by **PY32L020 I2C command**, not an AXP2101 LDO.
   Specific command pending Pre-Step-0 recon.
4. **PY32L020 I2C command set** — frame layout for LED writes and
   VM_EN. **Blocks Step 2c**. Pre-Step-0 recon is dedicated to this.
5. **SCS0009 baud rate** — assumed 1 Mbps but verify against the
   M5Stack StackChan Arduino library. Pre-Step-0 recon.
6. **Mic channel mapping** in `cores3_audio_codec.cc:67`. Verify
   `MIC1 | MIC2 | MIC3` is correct for Stack-chan's physical mic
   routing during Step 0 validation. May need to be `MIC2 | MIC3 | MIC4`.
7. **Primary chat trigger** — LCD FT6336U short-press (already in
   m5stack-core-s3) vs Si12T 3-zone touch on the head (more natural
   for a desktop robot but needs a new I2C driver). Default is
   FT6336U for Range B; Si12T deferred to a future polish iteration.
8. **`dependencies.lock` is `.gitignore`d.** Unusual for ESP-IDF
   projects. Discuss with upstream colleague at migration time
   (see `docs/upstream-merge-strategy.md`).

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
| LED control path | Via PY32L020 I2C, not direct ESP32 GPIO | Forced by M5Stack base design (Critical fact 2) — no `led_strip` |
| Servo power gating | PY32L020 VM_EN I2C command before SCS write | M5Stack base wiring — VM rail is gated, not always-on |
| Primary chat trigger | FT6336U LCD short-press (Range B initial) | Reuses m5stack-core-s3's existing `PollTouchpad`; Si12T head-pat deferred |

## Effort estimate

| Stage | Days |
| --- | --- |
| Pre-Step-0 PY32L020 + SCS0009 recon | 0.5 |
| Step 0 borrowed-shell validation | 0.5 |
| Step 1 fork to `m5stack-stackchan` | 0.5 |
| Step 2a SCS0009 UART driver | 1.0 |
| Step 2b StackchanMotion (+ VM_EN gating) | 1.0 |
| Step 2c WS2812C LED via PY32L020 I2C | 1.5 |
| Step 2d Emote display + FT6336U touch | 0.5 |
| Step 2e Integration smoke test | 0.5 |
| Step 3 Polish + rehearsal | 1.0 |
| **Subtotal** | **7.0** |
| 30% risk buffer | 2.0 |
| **Total** | **~9 days** |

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
