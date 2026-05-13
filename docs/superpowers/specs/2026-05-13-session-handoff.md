# Session Handoff Notes — 2026-05-13

> **Next Claude session: read this file first.**
> Then read `docs/superpowers/specs/2026-05-12-stackchan-agora-demo-design.md`
> (spec), `docs/superpowers/specs/2026-05-12-path-selection-rationale.md`
> (rationale — note the "Late finding: SCServo_lib rejected GPL v3"
> section at the top), `docs/upstream-merge-strategy.md` (discipline),
> and `docs/superpowers/plans/2026-05-12-stackchan-agora-demo.md` (plan).
>
> The previous handoff was `docs/superpowers/specs/2026-05-12-session-handoff.md`
> — read for backstory only; this file supersedes it on current state.

## Current state at a glance

- **Branch:** `feature/m5stack-stackchan`
- **Latest commit:** `dc80ba8 fix(stackchan): SCSCL endianness + cold-start retry for first PING`
- **Working tree:** clean
- **Hardware:** M5Stack Stack-chan plugged in at `/dev/cu.usbmodem1101`
- **Where in plan:** Tasks 4 / 5 / 6 complete. **Task 7 (StackchanRgbLed) is next.**
- **What works on hardware (validated on real Stack-chan today):**
  - WiFi via Hotspot captive portal (user has WiFi set up)
  - Sentino conversation creation + Agora RTC join + bidirectional voice
  - PY32IOExpander I2C init + VM rail control
  - Feetech SCS bus protocol (PING, WritePos, ReadPos) — big-endian!
  - Servo cold-start: typically clears after ~700 ms / 2 retries
  - Head centers cleanly at boot, holds with full torque
  - Idle-state sway visible (slightly jittery — Task 10 polish)
- **What does not work yet:**
  - RGB LED (no driver yet — Task 7, your next job)
  - EmoteDisplay swap (Task 8)
  - Full integration smoke test (Task 9)
  - Motion polish — Listening/Speaking sequences exist but are subtle;
    Idle sway is visible but jittery (50 ms tick collides with 220 ms
    `time_ms` so each move is preempted before settling). Punt to Task 10.

## CRITICAL gotchas — read before writing code

These are non-obvious facts that cost real hardware iterations to discover.
Internalise them before you touch the servo or PY32 paths.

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

If you need to expose additional vendored headers (e.g., when you start
referencing PY32IOExpander_Class from `stackchan_rgb_led.cc`), the
include dir is already there — just `#include "PY32IOExpander_Class.hpp"`.

### 5. SCServo_lib is GPL v3 — never vendor it

If you find yourself reaching for any servo helper from
`/tmp/stackchan-recon/firmware/main/hal/drivers/SCServo_lib/`, **stop**.
That code is GPL v3 and would contaminate the proprietary Agora IoT SDK
linkage. Use our own MIT `FeetechScsBus` at
`main/boards/m5stack-stackchan/feetech_scs.{h,cc}`. The rationale is
recorded prominently at the top of
`docs/superpowers/specs/2026-05-12-path-selection-rationale.md`
("Late finding: SCServo_lib rejected (GPL v3 contamination)").

## Immediate next 3 actions (in order)

### 1. Task 7 — `StackchanRgbLed` (state → 12-LED colour patterns)

Plan reference: `docs/superpowers/plans/2026-05-12-stackchan-agora-demo.md`
section "Task 7: Step 2c part 2 — StackchanRgbLed (state → colour patterns)"
starting line 1063.

Design contract (mirror what we did for `StackchanMotion`):

- New file `main/boards/m5stack-stackchan/stackchan_rgb_led.{h,cc}`
- Class `stackchan::StackchanRgbLed`, constructor takes
  `m5::PY32IOExpander_Class&` like Motion does
- `Start()` does the **PY32 pin 13 init dance** from
  `vendor/m5stack-stackchan-MIT/README.md` "RGB init sequence" — that
  init is **not** part of `InitializePy32()` today; the motion class
  only configures pin 0 (VM_EN). The LED class owns pin 13 setup +
  `setLedCount(12)` + the double-clear pattern.
- Spawn a low-rate FreeRTOS task (5–10 Hz is plenty; LEDs don't need
  20 Hz) that polls `Application::GetInstance().GetDeviceState()` and
  paints the 12 LEDs.
- Simple state → colour map for Range B (refine later):
  | State | Pattern |
  | --- | --- |
  | Idle / Unknown | dim blue breathing |
  | Connecting | yellow chase |
  | Listening | solid green |
  | Speaking | solid yellow + subtle pulse |
  | WifiConfiguring | white blink |
  | FatalError | solid red |
- Per-frame: `for i in 0..11: py32.setLedColor(i, r, g, b)` then
  `py32.refreshLeds()`. Each refresh is one I2C transaction.

Wire into `m5stack_stackchan.cc`:

- Add private member `stackchan::StackchanRgbLed* rgb_ = nullptr;`
- New `InitializeRgbLed()` method (skip if `!py32_`, like `InitializeMotion`)
- Call from ctor after `InitializeMotion()`

**Do not flash in your first build pass.** Build clean first. LED bugs
manifest as solid weird colours or all-off, both visually unambiguous,
so the first flash is the only real test.

### 2. Build verify

```bash
idf.py reconfigure   # because we added new files; see gotcha #3
idf.py build
```

### 3. Hardware test (needs the user — board is at /dev/cu.usbmodem1101)

```bash
idf.py -p /dev/cu.usbmodem1101 flash monitor
```

Ask user to observe the 12-LED strip behaviour and report:
- Boot: brief flash then dim blue breathing (idle)
- WiFi connecting: yellow chase
- After connect → idle: dim blue breathing
- Touch LCD short-press → green
- Agent speaking → yellow pulse

If LEDs are all-off, the most likely cause is the pin 13 init didn't
take — try the double-clear pattern in vendor README (the first
`refreshLeds()` after a cold boot is known to sometimes drop).

### 4. (After Task 7 works) commit and update this handoff for Task 8

Single focused commit, message of the form
`feat(stackchan): RGB LED state-colour driver via PY32 expander`.

## Build / flash / monitor reference

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
. ~/esp/esp-idf-v5.5.4/export.sh   # equivalent of the user's `get_idf` alias

# Only when changing board, NOT every flash. We're already on m5stack-stackchan.
# python scripts/select_board.py m5stack-stackchan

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
  `main/display/**`, other boards' directories — **do not modify**

## Commit chain so far (22 commits since main)

```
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
- Task 8 / spec Q#7 Si12T head-touch deferred (FT6336 LCD touch is the
  trigger for Range B)
- Spec Q#8 `dependencies.lock` gitignored — discuss with upstream
  colleague at migration time
- Spec Q#9 State UI stuck on "listening" (agent_uid_hint=0; cosmetic)
- Spec Q#10 Audio quality tuning (Task 10)
- Spec Q#11 Framework I2C-contention crash on `display_weather` action

## What the next session should reply with first

Skip introductions and project context discovery. Open with:

> "Read the 2026-05-13 handoff. Tasks 4–6 are done; SCS driver,
> PY32 vendor, motion state machine all validated on hardware.
> Starting Task 7 — `StackchanRgbLed`. I will write the class +
> board wiring, build-verify, then hand off to you for the flash
> + visual check."

Then proceed directly to writing the LED driver. Don't burn cycles
re-deriving the path-selection rationale or asking which task is
next — both are pinned above.
