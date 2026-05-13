# Session Handoff Notes — 2026-05-13 (Task 8 ready)

> **Next Claude session: read this file first.**
> Then read `docs/superpowers/specs/2026-05-12-stackchan-agora-demo-design.md`
> (spec), `docs/superpowers/specs/2026-05-12-path-selection-rationale.md`
> (rationale — note the "Late finding: SCServo_lib rejected GPL v3"
> section at the top), `docs/upstream-merge-strategy.md` (discipline),
> and `docs/superpowers/plans/2026-05-12-stackchan-agora-demo.md` (plan).
>
> The previous handoff (`docs/superpowers/specs/2026-05-12-session-handoff.md`
> and the earlier same-day 2026-05-13 file before this revision) are
> backstory only; this file supersedes both on current state.

## Current state at a glance

- **Branch:** `feature/m5stack-stackchan`
- **Latest commit:** `719f101 feat(stackchan): RGB LED state->colour driver via PY32 expander`
- **Working tree:** clean
- **Hardware:** M5Stack Stack-chan plugged in at `/dev/cu.usbmodem1101`
- **Where in plan:** Tasks 4 / 5 / 6 / 7 complete. **Task 8 (EmoteDisplay swap) is next.**
- **What works on hardware (validated on real Stack-chan today):**
  - WiFi via Hotspot captive portal (user has WiFi set up)
  - Sentino conversation creation + Agora RTC join + bidirectional voice
  - PY32IOExpander I2C init + VM rail control
  - Feetech SCS bus protocol (PING, WritePos, ReadPos) — big-endian!
  - Servo cold-start: typically clears after ~700 ms / 2 retries
  - Head centers cleanly at boot, holds with full torque
  - Idle-state sway visible (slightly jittery — Task 10 polish)
  - RGB LED state→colour: idle cyan breathe, listening green fill,
    speaking amber pulse, error red triple-blink, transitional states
    suspend rendering (see gotcha #6 — this is a tactical patch).
- **What does not work yet:**
  - EmoteDisplay swap (Task 8 — your next job)
  - Full integration smoke test (Task 9)
  - Motion polish + LED root-cause batch-write — Task 10
  - LED L/R fill is asymmetric (index ordering); Listening vs Speaking
    visually similar (both warm-ish). Deferred to Task 10 Step 3b.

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

### 6. RGB LED ships with two tactical I2C mitigations — both retire in Task 10

`stackchan_rgb_led.cc` currently has:

- `kTickPeriod = 100 ms` (10 fps). The plan called for 30 fps, but at
  that rate each frame issues 14 I2C transactions on the shared bus
  (12× `setLedColor` + `refreshLeds` does 1 read + 1 write). That
  starved FT6336's 20 ms touch poll and panicked `i2c_device.cc` on
  its 100 ms ESP_ERROR_CHECK timeout.
- An early `continue` in `Loop()` for the transitional states
  (`Starting / WifiConfiguring / Connecting / Upgrading / Activating /
  AudioTesting`). Without this, the LED still pushed FT6336 over the
  edge during TLS handshake (~1.8 s in `agora_agent_start`) + audio
  codec init that runs at conversation start.

Both are explicitly called out in Task 10 Step 3 as "remove and replace
with proper batch-write + dirty-check using `PY32IOExpander_Class::setLedData`".
That drops per-frame I2C from 14 → 3 transactions and skips refresh
entirely on unchanged frames. At that point both mitigations become
redundant and the strip can return to 30 fps with animation across
all states.

**Do not increase the LED refresh rate or remove the transitional-state
guard before Task 10 lands the batch-write.** If you must add new I2C
consumers in Tasks 8/9, keep them low-rate and synchronous to events,
not polled.

### 7. FT6336 + framework `i2c_device.cc` has a thin contention margin

`main/boards/common/i2c_device.cc:34` does
`ESP_ERROR_CHECK(i2c_master_transmit_receive(..., 100))`. That's a
panic-on-timeout for any I2C read that can't get the bus within 100 ms.
FT6336 polling is on a 20 ms esp_timer cadence (`PollTouchpad`), so every
20 ms there's a transaction that **must** complete within 100 ms or the
firmware aborts.

This is the same family as **Spec Q#11** (framework crash on the
`display_weather` action). The real fix is a global I2C mutex inside
`i2c_device.cc`, but that file is upstream-shared and per
`docs/upstream-merge-strategy.md` we don't modify it. We mitigate
locally instead (see gotcha #6 and Task 10).

When you add new I2C touchpoints, ask: "could this hold or queue the
bus for >100 ms while FT6336 is also asking to read?" If yes, throttle
or event-drive it.

## Immediate next 3 actions (in order)

### 1. Task 8 — EmoteDisplay swap + FT6336 touch wiring

Plan reference: `docs/superpowers/plans/2026-05-12-stackchan-agora-demo.md`
section "Task 8: Step 2d — EmoteDisplay swap + FT6336U touch wiring"
starting line 1321.

Design contract:

- Append to `main/boards/m5stack-stackchan/sdkconfig.defaults`:
  - `CONFIG_USE_EMOTE_MESSAGE_STYLE=y`
  - `CONFIG_FLASH_EXPRESSION_ASSETS=y`
- In `main/boards/m5stack-stackchan/m5stack_stackchan.cc`, swap the
  `SpiLcdDisplay` construction in `InitializeIli9342Display` for the
  framework's `EmoteDisplay`. Find a reference pattern by grepping
  `grep -rln "new emote::EmoteDisplay\|new EmoteDisplay" main/boards/`
  and copy its construction signature.
- Update the `display_` member type accordingly.
- `PollTouchpad` already calls `Application::GetInstance().ToggleChatState()`
  — that part needs no change. Motion and RGB pick up state from
  `Application::GetInstance().GetDeviceState()` via their own loops,
  so they don't need explicit notification either.

After the sdkconfig edit:

```bash
idf.py fullclean   # required because sdkconfig.defaults changed
idf.py reconfigure # picks up the EmoteDisplay sources (gotcha #3)
idf.py build
```

### 2. Hand off to user for flash + integration check

Board still at `/dev/cu.usbmodem1101`. User flashes and verifies:

- Boot: default emoji face shown on LCD (instead of message log)
- Short-press LCD → face transitions, LED gradient fills green,
  head tilts forward
- Agent speaks → face changes again, LED pulses amber, head nods
- All three feedback channels (LCD / LED / motion) react together —
  if one lags the others, the polling cadence in motion/LED is the
  knob to adjust (don't change the framework's state notification)
- No I2C panic during connecting (LED transitional-state guard from
  gotcha #6 should make this happen; if it doesn't, that's a real
  regression to investigate)

### 3. (After Task 8 works) commit and update this handoff for Task 9

Single focused commit, message of the form
`feat(stackchan): EmoteDisplay swap; verify touch -> state pipeline`.

## Build / flash / monitor reference

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
. ~/esp/esp-idf-v5.5.4/export.sh   # equivalent of the user's `get_idf` alias

# Only when changing board, NOT every flash. We're already on m5stack-stackchan.
# python scripts/select_board.py m5stack-stackchan

# After sdkconfig.defaults change (Task 8 will do this):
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

## Commit chain so far (23 commits since main)

```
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
- Task 10 LED root-cause — batch-write via `setLedData` + dirty-check;
  remove the transitional-state guard + restore 30 fps animation;
  fix L/R asymmetric fill in `RenderListening`; strengthen visual
  difference between Listening (green fill) and Speaking (amber pulse)
- Task 8 / spec Q#7 Si12T head-touch deferred (FT6336 LCD touch is the
  trigger for Range B)
- Spec Q#8 `dependencies.lock` gitignored — discuss with upstream
  colleague at migration time
- Spec Q#9 State UI stuck on "listening" (agent_uid_hint=0; cosmetic)
- Spec Q#10 Audio quality tuning (Task 10)
- Spec Q#11 Framework I2C-contention crash on `display_weather` action
  — same family as the LED contention; root fix is a global I2C mutex
  in `i2c_device.cc` at upstream-merge time, not in this branch

## What the next session should reply with first

Skip introductions and project context discovery. Open with:

> "Read the 2026-05-13 handoff. Tasks 4–7 are done; SCS driver,
> PY32 vendor, motion state machine, and RGB LED state→colour driver
> are all validated on hardware. Starting Task 8 — EmoteDisplay swap
> + FT6336 touch wiring. I will append the sdkconfig defaults, swap
> `SpiLcdDisplay` for `EmoteDisplay` in the board class, build-verify,
> then hand off to you for the flash + LCD-face/LED/motion integration
> check."

Then proceed directly to Task 8. Don't burn cycles re-deriving the
path-selection rationale or asking which task is next — both are
pinned above.
