# Session Handoff Notes — 2026-05-14 (Task 9 ready)

> **Next Claude session: read this file first.**
> Then read `docs/superpowers/specs/2026-05-12-stackchan-agora-demo-design.md`
> (spec), `docs/superpowers/specs/2026-05-12-path-selection-rationale.md`
> (rationale — note the "Late finding: SCServo_lib rejected GPL v3"
> section at the top), `docs/upstream-merge-strategy.md` (discipline),
> and `docs/superpowers/plans/2026-05-12-stackchan-agora-demo.md` (plan).
>
> The previous handoffs (`docs/superpowers/specs/2026-05-12-session-handoff.md`
> and the 2026-05-13 file under earlier git history of this same path) are
> backstory only; this file supersedes them on current state.

## Current state at a glance

- **Branch:** `feature/m5stack-stackchan`
- **Latest commit:** `3ca911c feat(stackchan): switch default Sentino agent to AgoraESP32S3 (datastream)`
- **Working tree:** clean (this file + plan have edits pending — commit after reading)
- **Hardware:** M5Stack Stack-chan plugged in at `/dev/cu.usbmodem1101`
- **Where in plan:** Tasks 4 / 5 / 6 / 7 / 8 + several Task 10 polish items complete.
  **Task 10 next item: fix AXP2101 panic (see "open work" below) — same family as the FT6336 panic we fixed in `b267d1c`.** Task 9 smoke test was effectively skipped (user judged stability + functional validation through Tasks 7/8/10-polish good enough).
- **What works on hardware (validated on real Stack-chan):**
  - WiFi via Hotspot captive portal (user has WiFi set up)
  - Sentino conversation creation + Agora RTC join + bidirectional voice
  - PY32IOExpander I2C init + VM rail control
  - Feetech SCS bus protocol (PING, WritePos, ReadPos) — big-endian!
  - Servo cold-start: typically clears after ~700 ms / 2 retries
  - Head centers cleanly at boot, holds with full torque
  - Idle-state sway visible (slightly jittery — Task 10 polish)
  - RGB LED state→colour: idle cyan breathe, listening green fill,
    speaking amber pulse, error red triple-blink. Renders via PY32
    batch-write + dirty-check + 800 ms transition-settle (see gotcha #6).
  - FT6336 touch poll survives I2C contention without panicking the
    firmware — `ESP_ERR_TIMEOUT` is treated as "skip this poll" rather
    than `abort()` (see gotcha #7).
  - Long-session stability: 3+ minutes idle in listening state and
    several back-and-forth conversation rounds run without rebooting.
    Previous repro path "AudioCodec Set input enable to true →
    FT6336 panic" no longer fires.
  - LCD now renders an emoji face via `emote::EmoteDisplay` instead of
    the framework's message log. Default expression shown at boot;
    state changes propagate but the face stays neutral across idle /
    listening / speaking — see gotcha #8 below.
  - **Audio gain tuned** (commit `00fc720`): mic gain 36 dB (was 30),
    output volume default 90 (was 70). Diagnostic ESP_LOGI lines print
    the actually-applied values on session start. Pickup at desktop
    distance is fine; output is acceptable but on the quiet side. Two
    deferred knobs documented in plan Task 10 Step 1 (volume 90→95/100,
    AW88298 pa_gain calibration).
  - **Touch wakes the LCD from PowerSave dim** (commit `4468a35`):
    `PollTouchpad` calls `WakeUp()` on touch-down before deciding short
    vs long press. The 300 s OnShutdownRequest path is unchanged — once
    PMIC powers off, only the physical side button brings it back.
  - **AgoraESP32S3 datastream emotion drives the LCD face**
    (commit `3ca911c`): default Sentino agent is now AgoraESP32S3
    (`e15116ba-...`). The agent pushes `display_emotion` actions with
    payloads like `{"executor":"display_emotion","parameters":{"emotion_type":"happy"},"priority":7}`.
    Framework already supports `executor` as `action_type` alias and
    reads `emotion_type` for the emotion string. Verified on hardware:
    emotions `happy` and `confused` both reached `SetEmotion` and the
    emote layer. **Weather rendering is ALSO live** -- a follow-up
    investigation (see gotcha #8 update) found that
    `CONFIG_USE_WEATHER_MESSAGE_STYLE` was assumed OFF in earlier notes
    but is actually `=y` in the active sdkconfig (Kconfig default `y`,
    never explicitly disabled in any layer of sdkconfig.defaults). The
    `display_weather` action now reaches `LcdDisplay::ShowWeather` and
    paints a meteocons PNG + notification text. **Q#11 is therefore
    NOT compiled-out**; the absence of a panic so far is most likely
    because the AXP2101 graceful-read fix (commit `8a2f344`) covers the
    common backtrace site. Long-soak validation pending.
- **What does not work yet:**
  - ~~AXP2101 (PMIC) battery-level read panics under datastream load~~
    **Fixed in `8a2f344` (2026-05-14 evening).** Local `Pmic` class
    rewritten to the standalone graceful-read pattern, mirroring the
    `Ft6336` rewrite in `b267d1c`. Short conversation + weather query
    no longer panics; extended hold test (>=60s) pending.
  - Motion polish — Task 10
  - State-machine bug: stuck on `listening` even when agent is speaking
    (Spec Q#9). Investigated 2026-05-14: root cause is **`kDeviceStateSpeaking`
    is dead code in the Agora ConvoAI path** -- no code in `main/` ever
    calls `SetDeviceState(kDeviceStateSpeaking)`. Inherited from the
    older xiaozhi WebSocket protocol. Out of scope for this branch
    (needs a framework PR adding remote-audio-VAD or equivalent
    signal source in `main/audio/` or `main/agora/`). `RenderSpeaking`,
    `TickSpeaking`, and the Speaking branch of `OnDeviceStateChanged`
    are all currently unreachable on this hardware path.
  - Idle vs Listening **emoji face** look identical (framework maps both
    to "neutral"; see gotcha #8). LED + servo still differentiate. User
    accepted as-is; Task 10 Step 3c carries the upgrade path.
  - Single-tap chat-toggle is mis-touch prone (user prefers double-tap;
    queued for Task 10 Step 3b).
  - LED L/R fill is sequential (PY32 index ordering, not left-right
    symmetric) — user accepted this as "ring fill", not a bug. Removed
    from Task 10 deferred list.

## CRITICAL gotchas — read before writing code

These are non-obvious facts that cost real hardware iterations to discover.
Internalise them before you touch any path that talks to PY32, I2C, or
servos.

### 1. SCSCL 16-bit fields are BIG-ENDIAN

The first PING test session sent `WritePos(460, 500, 0)` and watched the
head spin ~360° then slam into the mechanical limit. Reason: SCSCL
defaults `End=1` (factory `SCS::Host2SCS`), so 16-bit register fields
go high-byte-first on the wire. Sending little-endian made the servo
read positions like 0xCC01 = 52225, which got clamped to its mechanical
extreme.

`main/boards/m5stack-stackchan/feetech_scs.cc:WritePos`/`ReadPos` are
now correctly BE. The constant comments in the same file also say BE.
**If you add any new SCSCL register accessors, pack/unpack 16-bit fields
high-byte-first.**

### 2. Servos need ~700 ms cold-start before answering PING

Just enabling the VM rail and waiting 200 ms (factory firmware pattern)
is NOT enough — observed empirically that the first PING after
`bus.Begin()` always times out, but the second one ~250 ms later
succeeds. `StackchanMotion::Start()` now does:

- 500 ms `vTaskDelay` after `EnableVm(true)`
- `bus.Begin(...)` then 100 ms settle
- Up to 10× retry loop on `Ping(X) && Ping(Y)` with 100 ms gaps
  → total budget ~1 s after VM up

Typical real measurement: 2 retries to clear. Do not collapse this
back into a single-shot PING.

### 3. `file(GLOB)` is evaluated at CMake configure-time only

If you add a new `.cc` / `.cpp` file under `main/boards/m5stack-stackchan/`,
ninja will NOT pick it up on the next `idf.py build` unless CMake
re-configures. Run `idf.py reconfigure` first (or touch a `CMakeLists.txt`
to invalidate the cache). Linker errors complaining about missing
`stackchan::*` symbols when the source file clearly exists = forgot to
reconfigure.

### 4. Per-board CMakeLists hook (`b4f8ae4 [needed-for-stackchan]`)

The parent `main/CMakeLists.txt` globs `boards/<board>/*.cc` and
`*.c` only — top-level, not recursive, and no `*.cpp`. To pull in
MIT-vendored `.cpp` from `boards/m5stack-stackchan/vendor/...` we added
an optional `include()` of `boards/<board>/CMakeLists.txt`. The
board-level CMakeLists is at
`main/boards/m5stack-stackchan/CMakeLists.txt` and currently:

- `file(GLOB_RECURSE` collects `.cpp` under `vendor/m5stack-stackchan-MIT/`
- Appends `vendor/m5stack-stackchan-MIT/PY32IOExpander_Class` to
  `INCLUDE_DIRS`

If you need to expose additional vendored headers, the include dir is
already there — just `#include "PY32IOExpander_Class.hpp"`.

### 5. SCServo_lib is GPL v3 — never vendor it

If you find yourself reaching for any servo helper from
`/tmp/stackchan-recon/firmware/main/hal/drivers/SCServo_lib/`, **stop**.
That code is GPL v3 and would contaminate the proprietary Agora IoT SDK
linkage. Use our own MIT `FeetechScsBus` at
`main/boards/m5stack-stackchan/feetech_scs.{h,cc}`. The rationale is
recorded prominently at the top of
`docs/superpowers/specs/2026-05-12-path-selection-rationale.md`
("Late finding: SCServo_lib rejected (GPL v3 contamination)").

### 6. RGB LED contention design — read before touching `stackchan_rgb_led.cc`

The LED driver issues I2C on a shared bus that also carries audio
codec init, AXP2101 polling, AW9523, AW88298, ES7210, ES8311 and
PY32 traffic. Without care, sustained LED activity will eventually
collide with any of these and panic FT6336 (see gotcha #7). The
current design has three layers that together hold the bus quiet
enough:

- **Batch-write** via `PY32IOExpander_Class::setLedData(buf, 24)` —
  one 25-byte I2C tx instead of 12× `setLedColor` calls. Per dirty
  frame = 3 I2C tx (1 setLedData + refreshLeds' read + write).
- **Dirty-check** via cached `last_buf_`. Static frames cost 0 I2C.
  Listening once the green fill is complete: 0 ops/sec. Idle breathe
  changes every frame, so still ~30 ops/sec.
- **800 ms commit-suppression after every state transition**. The
  framework's transition path (codec init at connecting→listening,
  TLS handshake disabling cache for crypto, …) bursts I2C for ~150 ms;
  letting that drain before LED re-enters the bus avoids the most
  common contention window.

`kTickPeriod` is still 100 ms (10 fps) as a margin. With the above
three, 30 fps (33 ms) is feasible — Task 10 polish can flip it.

**Rules of thumb if you change this file:**

- Don't bypass `Commit()` — direct `setLedColor()` / `refreshLeds()`
  calls from a render function will defeat the dirty-check and may
  also collide mid-render (each commit is meant to be atomic).
- Don't shorten the settle window without verifying conversation entry
  on hardware. The 800 ms is empirical — codec init takes ~150 ms
  observed, plus margin for cache-disabled tails.
- New animations are fine, but if they update `cur_buf_` every frame
  (e.g. a sine breathe), keep the rate at 10 fps until profiled.

### 7. Generic shared-I2C contention rule (FT6336 is fixed; others aren't)

`main/boards/common/i2c_device.cc:34` wraps every read in
`ESP_ERROR_CHECK(i2c_master_transmit_receive(..., 100))`. That's a
panic-on-timeout for any I2C read that can't get the bus within
100 ms. Stack-chan inherits this through several `I2cDevice`
subclasses: `Aw9523`, `Axp2101` (via `Pmic`), and (until this branch)
`Ft6336`.

This branch **detaches `Ft6336` from `I2cDevice`** and treats
`ESP_ERR_TIMEOUT` as "skip this poll, retry in 20 ms" instead of
`abort()`. Since FT6336 was the most common contention casualty (high-
rate poll on shared bus), that resolved the user-visible reboots.

**The other I2cDevice subclasses still panic-on-timeout.** They are
write-mostly init-time consumers (not 20 ms-polled), so the panic
risk is lower — but it's not zero. **Spec Q#11**'s `display_weather`
panic is the same family, just on a different subclass somewhere in
the framework's display chain.

When you add new I2C touchpoints, ask: "is this a hot polling path?"
If yes, use the same standalone pattern as `Ft6336` (own handle via
`i2c_master_bus_add_device`, manual `i2c_master_transmit_receive`,
graceful timeout). If it's a one-shot config write, `I2cDevice` is
acceptable but be aware of the brittleness.

The real fix for Q#11 (and remaining `I2cDevice` brittleness) is a
global I2C mutex inside `i2c_device.cc`, which lives upstream — out
of scope for this branch per `docs/upstream-merge-strategy.md`.

### 8. EmoteDisplay emotion is Agent-driven, not state-driven

`Application::OnDeviceStateChanged` (`main/application.cc` ~line 888)
hard-codes `SetEmotion("neutral")` for every non-error device state
(idle / connecting / listening / speaking / wifi-configuring all map
to "neutral"; only FatalError → "sad"). The framework's design is
that **richer emotion comes from the Agent**, pushed over Sentino /
Agora datastream as `display_emotion` actions.

**Current state (2026-05-14):** the default agent is now
**AgoraESP32S3** (`e15116ba-...`), which actively pushes
`display_emotion` actions during conversation. Payload protocol:

```json
{
  "type": "command",
  "actions": [
    {"executor": "display_emotion",
     "parameters": {"emotion_type": "happy"},
     "priority": 7}
  ]
}
```

Framework parses `executor` as an `action_type` alias and reads
`emotion_type` for the emotion string. Verified emotions seen on
hardware so far: `happy`, `confused`.

**Weather rendering correction (2026-05-14 update):** earlier handoff
text claimed `CONFIG_USE_WEATHER_MESSAGE_STYLE` was OFF on Stack-chan
and that the `ShowWeather` path was compiled out. That claim is wrong.
The board-level `main/boards/m5stack-stackchan/sdkconfig.defaults`
contains a *comment* saying weather is disabled, but no actual
`CONFIG_USE_WEATHER_MESSAGE_STYLE=n` line in any of the three sdkconfig
defaults layers. `main/Kconfig.projbuild:689` declares `default y`,
so the merged sdkconfig ends up with `=y`. The `display_weather` action
is reaching `LcdDisplay::ShowWeather` (`main/display/lcd_display.cc:26`),
loading a PNG from `main/assets/weather/meteocons/` and rendering on
LCD. **Q#11 is therefore NOT silently safe** -- the panic backtrace
sites it shares with the FT6336 family are exposed to whatever bus
contention `ShowWeather` adds. The AXP2101 graceful-read fix
(`8a2f344`) almost certainly removed the common abort path; whether
any *other* I2cDevice subclass still panics under weather load needs
a focused long-soak test (ask "今天天气" repeatedly during a >=60s
conversation).

The original "No datastream" agent (`01f196d9-...`) is still in the
dropdown as a fallback. If a future agent's emotion string is not in
the emote asset table, `SetEmotion` is called but the visual doesn't
change — log line still appears.

### 9. `idf.py fullclean` does NOT delete `sdkconfig` — re-merge after editing board defaults

This branch uses a three-layer sdkconfig merge:

```
sdkconfig.defaults                     (project-root, ESP32-S3 generic)
sdkconfig.defaults.esp32s3             (target-specific defaults)
main/boards/<board>/sdkconfig.defaults (board-specific overrides)
                ↓ merged by scripts/select_board.py
sdkconfig                              (project-root, generated, USED BY BUILD)
```

**Pitfall:** `idf.py fullclean` clears `build/` but leaves the
generated `sdkconfig` alone. If you edit
`main/boards/<board>/sdkconfig.defaults` and just run
`idf.py fullclean && idf.py build`, the active `sdkconfig` still has
the previous merge result — silently. Real bug we hit on 2026-05-14
during the agent switch: the new AgoraESP32S3 agent was in
`main/boards/m5stack-stackchan/sdkconfig.defaults`, build succeeded,
but the captive portal still showed the old dropdown because the
binary embedded the stale `CONFIG_SENTINO_AGENT_OPTIONS_JSON`.

**Cure:** after editing any `sdkconfig.defaults` (board or root), run
```
python scripts/select_board.py m5stack-stackchan
```
before `idf.py build`. That script regenerates `sdkconfig` from
the three-layer merge and calls `idf.py reconfigure`. Verify with
```
grep "SENTINO_DEFAULT_AGENT_ID\|<your-new-symbol>" sdkconfig
```
or for paranoid confirmation against the binary:
```
strings build/esp32s3-20260523.bin | grep -i <token>
```

## Immediate next 3 actions (in order)

### 1. ✅ DONE — AXP2101 graceful read (commit `8a2f344`)

The original task description is preserved in git history; the fix
landed as designed (standalone `Pmic`, owns handle, graceful txn
helpers, last-good cache for polled reads, init ladder routed through
graceful path). `Aw9523` left alone per the original plan.

Short hardware test (brief conversation + one weather query) showed no
panic and confirmed graceful logs were quiet. **Outstanding follow-up:
extended hold test (>=60s conversation + idle minutes + repeated
weather queries)** -- see "Smoke-test details" below. This is now the
single most important hardware check for this branch.

While verifying the fix we also discovered that the assumed
"`CONFIG_USE_WEATHER_MESSAGE_STYLE` is OFF" guard for Q#11 was never
actually applied -- the value is `=y` in the merged sdkconfig because
`main/Kconfig.projbuild:689` defaults to `y` and no sdkconfig.defaults
layer sets it explicitly. Earlier handoff text claiming Q#11 was
"compiled out" was therefore incorrect; the path is live and the
absence of crashes during basic testing is almost certainly because
the AXP2101 graceful-read change covers the same backtrace site.
Long-soak test required to confirm no *other* I2cDevice subclass
panics on weather actions.

### 2. Then commit + handoff update for the next stage

If Task 10 polish is functionally done after the AXP2101 fix:
- LED stability ✓ (Task 7 stab)
- FT6336 graceful ✓ (`b267d1c`)
- AXP2101 graceful ✓ (your work)
- Touch wake ✓ (`4468a35`)
- Audio gain ✓ (`00fc720`)
- Agent + datastream ✓ (`3ca911c`)

Remaining Task 10 items (queue for follow-up sessions if time):
- Step 3b PollTouchpad double-tap (mis-touch protection)
- Step 5 Battery + recovery checks
- Step 6 toD capability matrix doc
- Reset-settings UX feature (designed but unimplemented; 5-second
  LCD long-press → `EnterWifiConfigMode()` without NVS wipe)

### 3. Smoke-test details to probe (was old Task 9, now optional)

If you want a structured pass before declaring "demo-ready":

- **LCD face**: should now change in response to agent emotion
  (`happy` / `confused` confirmed so far). Other emotion strings may
  not exist in the emote asset table — `SetEmotion: <name>` shows in
  the log but the visual won't change for those. List the unsupported
  ones, decide whether to add custom assets later.
- **Touch latency**: with Ft6336 graceful-read in place, single taps
  should still register reliably — distinguish from the user's known
  preference to migrate to double-tap.
- **Long idle**: leave the device in `listening` for ≥ 5 minutes
  silent, then try to speak — agent should still respond. The
  AXP2101 fix above is needed for this not to crash.
- **State-channel sync**: LED + servo + LCD react within ~300 ms of
  each other on touch. If one lags >1 s, polling cadence is the knob.

## Build / flash / monitor reference

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
. ~/esp/esp-idf-v5.5.4/export.sh   # equivalent of the user's `get_idf` alias

# Only when changing board, NOT every flash. We're already on m5stack-stackchan.
# python scripts/select_board.py m5stack-stackchan

# When editing main/boards/<board>/sdkconfig.defaults (see gotcha #9):
python scripts/select_board.py m5stack-stackchan   # re-merge into root sdkconfig
# (idf.py fullclean alone is NOT enough — it does not delete sdkconfig)
idf.py fullclean

# After adding NEW source files (see gotcha #3):
idf.py reconfigure

# Build + flash + monitor
idf.py -p /dev/cu.usbmodem1101 flash monitor

# Full reset (clears NVS — usually NOT needed; user has WiFi creds + agent ID
# already provisioned. Only erase-flash if you genuinely need a clean NVS.)
idf.py -p /dev/cu.usbmodem1101 erase-flash flash monitor
```

Exit monitor with `Ctrl+]`.

## Discipline reminder (`docs/upstream-merge-strategy.md`)

- New code lives in `main/boards/m5stack-stackchan/**` — add freely
- `main/Kconfig.projbuild` and `main/CMakeLists.txt` — edit in **isolated
  commits** tagged `[needed-for-stackchan]` (we already used this tag for
  `b4f8ae4 cmake: include optional per-board CMakeLists`)
- `main/application.cc`, `main/audio/**`, `main/agora/**`,
  `main/display/**`, `main/boards/common/**`, other boards' directories —
  **do not modify**. (This includes `main/boards/common/i2c_device.cc`,
  which is the source of the FT6336 contention panic — mitigate locally,
  see gotcha #7.)

## Borrow vs new — running log

A running record of "what came from where" — append to this whenever
you ship a feature that's a clear borrow (Stack-chan hardware,
M5Stack vendored MIT, framework reuse) or clear new work
(written from scratch / re-written / re-architected). Task 10's
toD capability matrix (Step 6) will be the formal rewrite of this log
into a developer-facing one-pager.

| Capability | Source | Where |
|---|---|---|
| Audio path (dual mic + AEC + speaker, 16 kHz) | Stack-chan hardware (ES7210 + ES8311 + AW88298) + reused M5Stack-CoreS3 codec driver, **tuned for desktop-distance demo** (mic gain 36 dB, output volume 90) | `main/boards/m5stack-stackchan/cores3_audio_codec.{h,cc}` (forked from m5stack-core-s3; mic mask + gain values diverge from upstream) |
| Device-side AEC enable | **New** — flipped `CONFIG_USE_DEVICE_AEC=y` for this board via Kconfig isolated commit | `[needed-for-stackchan] kconfig: allow USE_DEVICE_AEC` + `sdkconfig.defaults` |
| Agora RTC link (RTSA-Lite + Sentino) | **New (project-wide)** — uses the existing Agora IoT SDK static libs, application-layer state machine inherited from project base | `main/agora/`, `main/application.cc` (not stackchan-specific) |
| Sentino conversation agent | **New** — default agent for Stack-chan is now AgoraESP32S3 (`e15116ba-...`), an agent that **pushes `display_emotion` datastream actions** for live face changes during conversation. Previous "No datastream" agent (`01f196d9-...`) kept in dropdown as fallback. | commit `3ca911c` (AgoraESP32S3 default) supersedes `0054d95` (no-datastream default) |
| Sentino datastream → LCD emotion routing | Framework reuse — `application.cc:1297-1374` parses `display_emotion` action, calls `display->SetEmotion(name)` → `emote_set_anim_emoji`. **No board-level code; supports `executor` alias and `emotion_type` field already.** | `main/application.cc` (framework), no Stack-chan addition |
| PY32IOExpander I2C driver | Vendored MIT from `m5stack/StackChan` upstream | `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/` (SPDX preserved verbatim) |
| Feetech SCS bus protocol | **New** — MIT clean-room re-implementation (upstream `SCServo_lib` rejected for GPL v3 contamination of Agora IoT SDK link) | `main/boards/m5stack-stackchan/feetech_scs.{h,cc}` |
| Servo motion state machine (idle sway / listening tilt / speaking nod / error shake) | **New** — driven off `Application::GetDeviceState()`, drives X+Y SCS0009 via `FeetechScsBus` | `main/boards/m5stack-stackchan/stackchan_motion.{h,cc}` |
| 12-LED state→colour patterns | **New** — batch-write + dirty-check on top of vendored PY32 driver | `main/boards/m5stack-stackchan/stackchan_rgb_led.{h,cc}` |
| FT6336 touch driver (graceful read) | Started from m5stack-core-s3 inheritance of framework `I2cDevice`, **re-written** as standalone I2C device handle with `ESP_ERR_TIMEOUT`-skip-not-abort semantics | `main/boards/m5stack-stackchan/m5stack_stackchan.cc` `Ft6336` class |
| AXP2101 PMIC | Started from framework `Axp2101 : I2cDevice` inheritance, **re-written** (commit `8a2f344`) as standalone class owning its `i2c_master_dev_handle_t` with `ESP_ERR_TIMEOUT`-skip-not-abort reads and last-good cache for polled values. Mirrors the `Ft6336` fix. | `m5stack_stackchan.cc` `Pmic` class |
| AW9523 IO expander | Framework / m5stack-core-s3 base, reused. Write-mostly at boot — low panic risk. | `m5stack_stackchan.cc` `Aw9523` class |
| LCD panel init (ILI9342, SPI, backlight) | M5Stack-CoreS3 inheritance, reused | `m5stack_stackchan.cc` `InitializeIli9342Display` |
| LCD face rendering (state-driven emoji) | Framework `emote::EmoteDisplay`, reused under `CONFIG_USE_EMOTE_MESSAGE_STYLE`. **Emotion mapping is framework-defined** (all non-error states → "neutral"; agent pushes richer emotion via datastream — see gotcha #8). | `m5stack_stackchan.cc` `InitializeIli9342Display` `#if CONFIG_USE_EMOTE_MESSAGE_STYLE` branch |
| Camera (DVP / ESP-Video) | M5Stack-CoreS3 inheritance, reused (not yet wired into Range B) | `m5stack_stackchan.cc` `InitializeCamera` |
| Power-save timer (60 s dim, 300 s shutdown) | Framework `PowerSaveTimer`, reused with stackchan-tuned thresholds | `m5stack_stackchan.cc` `InitializePowerSaveTimer` |
| Per-board CMakeLists hook (allow vendored `.cpp` glob under `vendor/`) | **New** — minimal optional-include in parent `main/CMakeLists.txt`, isolated commit | `[needed-for-stackchan] cmake: include optional per-board CMakeLists` (commit `b4f8ae4`) |

## Commit chain so far (34 commits since main)

```
8a2f344 feat(stackchan): graceful AXP2101 reads to survive shared-I2C contention  (← Task 10)
3ca911c feat(stackchan): switch default Sentino agent to AgoraESP32S3 (datastream)  (← Task 10)
6dd6c81 docs: record audio-gain pass (Task 10 Step 1) + future tuning knobs
00fc720 feat(stackchan): bump mic gain to 36 dB and output volume default to 90  (← Task 10)
5b623f4 docs: Q#9 redefined -- Speaking is dead code in Agora ConvoAI path
4468a35 feat(stackchan): wake LCD from PowerSave dim on any touch  (← Task 10)
b256043 docs: close Task 8; queue emote state-mapping for Task 10
0ddf70b feat(stackchan): switch LCD to EmoteDisplay; verify touch -> state  (← Task 8)
e5e1c6f docs: close Task 7 stability work; prep handoff for Task 8
b267d1c feat(stackchan): graceful FT6336 reads to survive shared-I2C contention  (← Task 7 stab)
eb32efc refactor(stackchan): RGB LED batch-write + dirty-check + transition settle (← Task 7 stab)
46ad7e9 docs: session handoff update for Task 8
719f101 feat(stackchan): RGB LED state->colour driver via PY32 expander  (← Task 7)
dc80ba8 fix(stackchan): SCSCL endianness + cold-start retry for first PING
50afe08 feat(stackchan): motion state machine driving SCS0009 servos
3b96324 feat(stackchan): vendor PY32IOExpander_Class from m5stack/StackChan (MIT)
b4f8ae4 [needed-for-stackchan] cmake: include optional per-board CMakeLists
ca5ce56 feat(stackchan): MIT clean-room Feetech SCS driver
457b31e docs(stackchan): record SCServo_lib GPL v3 rejection
7185a60 docs: session handoff notes for next Claude session  (← previous handoff)
0054d95 chore(stackchan): override Sentino default agent to no-datastream variant
9ee3e09 spec: record framework I2C-contention crash on display_weather action
9f2942c spec: defer audio quality + state UI; add MIT LICENSE for vendor tree
7b11397 [needed-for-stackchan] kconfig: allow USE_DEVICE_AEC for m5stack-stackchan
17051aa fix(stackchan): enable CONFIG_USE_DEVICE_AEC for software_ref(common) AEC
f8013ee feat(stackchan): fork m5stack-core-s3 into m5stack-stackchan board
19b4c31 [needed-for-stackchan] cmake: add build branch for m5stack-stackchan
465441f [needed-for-stackchan] kconfig: add BOARD_TYPE_M5STACK_STACKCHAN
e9c1412 docs: record what we borrow vs ignore from m5stack/StackChan layers
ac2e818 docs: remove stale references to non-existent main/protocols/
76e1d54 plan: fold Task 1 recon findings into Tasks 4 / 6 / 7
e3cbcf6 docs(stackchan): pre-step-0 vendored-driver recon
3cf153b plan: stackchan agora demo implementation plan (10 tasks, ~6 days)
0fe07ae spec: switch to path alpha-prime (vendor MIT drivers from m5stack/StackChan)
1b12561 spec: backfill hardware facts from M5Stack docs
aa5ed85 docs: add Stack-chan demo design + upstream merge strategy
81d2825 chore: gitignore local .worktrees/ directory
53b5245 Initial import: esp32s3 multi-board firmware snapshot
```

## Open questions still active

- Task 10 motion polish — Idle sway jitter, subtle Listening/Speaking
  motion (user explicitly accepted deferral)
- Task 10 LED visual polish (brightness; Listening vs Speaking
  differentiation re-evaluated after Q#9 fix) and PollTouchpad
  double-tap (single tap is mis-touch prone); optional FT6336 INT-pin
  event-driven path
- Task 10 toD capability matrix doc (formal rewrite of the
  borrow-vs-new running log above into a developer-facing one-pager
  at `docs/stackchan-capability-matrix.md`)
- Task 8 / spec Q#7 Si12T head-touch deferred (FT6336 LCD touch is the
  trigger for Range B)
- Spec Q#8 `dependencies.lock` gitignored — discuss with upstream
  colleague at migration time
- Spec Q#9 State UI stuck on "listening" — re-investigated 2026-05-14;
  actual cause is `kDeviceStateSpeaking` is **dead code** in the Agora
  ConvoAI framework path (no `SetDeviceState(kDeviceStateSpeaking)`
  call anywhere in `main/`). Original `agent_uid_hint=0` hypothesis
  superseded. Fix requires a framework PR adding a remote-audio
  activity signal in `main/audio/` or `main/agora/`. Deferred from
  this branch. See updated spec design doc §"Open question #9".
- Spec Q#10 Audio quality tuning (Task 10)
- Spec Q#11 Framework I2C-contention crash on `display_weather` action
  — same family as the FT6336 contention; we fixed FT6336 locally
  (`b267d1c`) and AXP2101 locally (`8a2f344`). **Status update
  2026-05-14:** `CONFIG_USE_WEATHER_MESSAGE_STYLE` is actually `=y`
  (Kconfig default; earlier handoff incorrectly claimed it was OFF),
  so weather rendering is live. Short hardware test asking for weather
  did not panic, but a focused long-soak test is required before
  declaring Q#11 mitigated. `Aw9523` and any remaining I2cDevice
  subclasses still keep panic-on-timeout behaviour; root fix is a
  global I2C mutex in `i2c_device.cc` at upstream-merge time.

## What the next session should reply with first

Skip introductions and project context discovery. Open with:

> "Read the 2026-05-14 handoff. Tasks 4–8 + several Task 10 polish
> items are done, including AXP2101 graceful reads (`8a2f344`).
> AgoraESP32S3 datastream emotion is verified on hardware (`3ca911c`).
> Weather is actually `=y` not OFF (handoff text was wrong); short
> test was clean but Q#11 still needs a >=60s soak with repeated
> weather queries to declare resolved. Next item is the user's call
> from the Task 10 polish list (PollTouchpad double-tap, reset-settings
> UX, capability matrix doc) or further hardening if soak reveals new
> issues."

Then proceed to whichever Task 10 / hardening item the user picked.
Don't burn cycles re-deriving the path-selection rationale or asking
which task is next — both are pinned above.
