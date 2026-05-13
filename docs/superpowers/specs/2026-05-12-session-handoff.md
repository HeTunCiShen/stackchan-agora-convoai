# Session Handoff Notes — 2026-05-12

> **Next Claude session: read this file first.**
> Then read `docs/superpowers/specs/2026-05-12-stackchan-agora-demo-design.md`
> (spec), `docs/superpowers/specs/2026-05-12-path-selection-rationale.md`
> (rationale), `docs/upstream-merge-strategy.md` (discipline), and
> `docs/superpowers/plans/2026-05-12-stackchan-agora-demo.md` (plan).

## Current state at a glance

- **Branch:** `feature/m5stack-stackchan`
- **Latest commit:** `0054d95 chore(stackchan): override Sentino default agent`
- **Working tree:** clean
- **Hardware:** M5Stack Stack-chan plugged in at `/dev/cu.usbmodem1101`
- **Where in plan:** Task 3 complete; **Task 4 (vendor SCS driver) blocked by GPL v3** — pivoting to write our own MIT driver instead of vendoring
- **What works on hardware (validated):**
  - WiFi via Hotspot captive portal
  - Sentino conversation creation + Agora RTC join
  - Bidirectional voice with the Agent
  - AEC via `software_ref(common)` (no self-interrupt anymore)
  - State machine boots, transitions to listening on touch
- **What does not work yet:**
  - Servo motion (no driver yet — that's Task 4 + 5 + 6)
  - RGB LED (no driver yet — that's Task 5 + 7)
  - EmoteDisplay swap (Task 8)
  - Servo + LED + emote integration smoke test (Task 9)

## Immediate next 3 actions (in order)

User in last session approved option A (write our own MIT SCS driver) and asked
for **three things in this order**:

1. ~~Change default Sentino agent ID~~ **DONE** in commit `0054d95`.
2. **Highlight the GPL v3 / MIT decision in the right docs** so future
   maintainers and the upstream colleague immediately understand why we did
   not vendor `SCServo_lib`. Suggested edits:
   - `docs/superpowers/specs/2026-05-12-path-selection-rationale.md` — add a
     section "Why SCServo_lib was rejected (GPL v3)". Make it prominent — this
     is a critical decision record.
   - `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/README.md` —
     remove the stale "SCServo_lib/" directory mention from the layout
     diagram; replace with an explicit warning that `SCServo_lib` is GPL v3
     and the project re-implements the protocol from public spec under MIT.
3. **Write our own MIT SCS driver** at
   `main/boards/m5stack-stackchan/feetech_scs.{h,cc}` (NOT under `vendor/`;
   it is original work). API contract and protocol facts are below — use them
   verbatim. Roughly 120 LOC C++17.

User-driven action **pending** (independent of Claude work):

- Run `idf.py erase-flash flash monitor` to wipe NVS + re-provision via
  captive portal, picking the new "No datastream" agent from the dropdown.
  Without this, the previously selected NVS agentId still wins. This is
  blocking validation of the new agent ID, NOT blocking the SCS driver work.

## License discipline (critical — re-state in your work)

- **Never vendor GPL code into this project.** Agora IoT SDK is proprietary;
  any GPL-licensed code linked into our firmware would force the whole
  firmware to be GPL when distributed. Per the upstream-merge-strategy, the
  colleague's framework currently has zero GPL contamination, and we are
  obligated to keep it that way.
- M5Stack's `m5stack/StackChan` factory firmware has a license inconsistency:
  top-level `firmware/LICENSE` claims MIT, but `SCServo_lib/LICENSE.txt`
  inside is GPL v3. **M5Stack's own firmware is therefore effectively
  GPL when distributed**, but that is M5Stack's problem, not ours.
- For Stack-chan we use:
  - **Vendored MIT**: `PY32IOExpander_Class` (still to be done in Task 5;
    confirmed MIT and clean)
  - **Self-written MIT (new)**: `feetech_scs.{h,cc}` (replaces what we
    would have vendored)

## SCS driver design contract (for the next session)

Implement `stackchan::FeetechScsBus` as a single class in
`main/boards/m5stack-stackchan/feetech_scs.{h,cc}` (NOT inside `vendor/`).
File header should carry our own SPDX (e.g., `SPDX-License-Identifier: MIT`
plus a one-line reference: "Implementation from public Feetech SCS
protocol spec; not derived from any GPL source.").

### Public API (use exactly these names)

```cpp
namespace stackchan {

class FeetechScsBus {
public:
    FeetechScsBus() = default;
    ~FeetechScsBus();

    // Sets up ESP-IDF UART driver. Idempotent: calling twice is allowed.
    // Returns true on success.
    bool Begin(uart_port_t port, int baud, int tx_gpio, int rx_gpio);
    void End();

    // PING instruction. Returns true if the servo acknowledged.
    bool Ping(uint8_t id);

    // WRITE instruction to set goal position. pos is raw 0..1023.
    // time_ms is the movement duration; 0 means use default. speed
    // is the velocity register; 0 means time-driven only.
    // Returns true on success (servo acknowledged or no ack expected).
    bool WritePos(uint8_t id, uint16_t pos,
                  uint16_t time_ms = 0, uint16_t speed = 0);

    // READ instruction for the present position register. Returns
    // raw 0..1023 on success; -1 on timeout / checksum error.
    int ReadPos(uint8_t id);

private:
    bool initialized_ = false;
    uart_port_t port_ = UART_NUM_MAX;

    // Send an instruction packet; do not wait for response.
    bool SendPacket(uint8_t id, uint8_t inst,
                    const uint8_t* params, size_t plen);

    // Read a status packet into buf. Returns number of payload bytes
    // received (0..n) or -1 on timeout/checksum failure.
    int RecvStatus(uint8_t expected_id, uint8_t* buf, size_t buf_size);

    uint8_t Checksum(uint8_t id, uint8_t len, uint8_t inst,
                     const uint8_t* params, size_t plen) const;
};

}  // namespace stackchan
```

### Protocol facts (you do not need to re-derive these)

All from public Feetech / Dynamixel-style protocol spec; not copyrighted.

**Instruction packet layout** (host → servo):

```
| 0xFF | 0xFF | ID | LEN | INST | PARAMS... | CHK |
```

- `LEN = #params + 2` (counts INST + PARAMS + CHK byte slot)
- `CHK = ~(ID + LEN + INST + sum(PARAMS)) & 0xFF`

**Instruction codes** (use exactly these literal values):

- `PING = 0x01`, no params
- `READ = 0x02`, params = `[reg_addr, length_to_read]`
- `WRITE = 0x03`, params = `[reg_addr, data_bytes...]`

**Status packet layout** (servo → host):

```
| 0xFF | 0xFF | ID | LEN | ERR | PARAMS... | CHK |
```

- Same checksum rule (substitute `INST` slot with `ERR`)
- For PING: 6 bytes total, no params
- For READ of N bytes: 6 + N bytes total

**SCS0009 / SCSCL register addresses** (also public):

- `SCSCL_TORQUE_ENABLE = 40` (1 byte)
- `SCSCL_GOAL_POSITION_L = 42` (2 bytes, **big-endian** — factory SCS::Host2SCS with End=1, SCSCL default. Initial Task 4 handoff incorrectly claimed little-endian; corrected after Task 6 hardware bring-up.)
- `SCSCL_GOAL_TIME_L = 44` (2 bytes)
- `SCSCL_GOAL_SPEED_L = 46` (2 bytes)
- `SCSCL_PRESENT_POSITION_L = 56` (2 bytes, read-only)

**Note on `WritePos`**: writing a 6-byte block starting at register 42
(`pos_lo, pos_hi, time_lo, time_hi, speed_lo, speed_hi`) is the canonical
goal-position-with-trajectory call.

**Stack-chan-specific facts** (from
`main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/README.md`):

- UART: `UART_NUM_1` at **1 Mbps**, TX = `GPIO_NUM_6`, RX = `GPIO_NUM_7`
- Servo IDs: yaw (X) = 1, pitch (Y) = 2
- Default zero positions: yaw = 460, pitch = 620
- Raw position range: 0..1000 (note: spec says 0..1023 in the protocol but
  Stack-chan uses 0..1000 by software limit)
- VM power rail must be enabled via PY32IOExpander_Class.digitalWrite(0, true)
  before any PING / WritePos succeeds (this happens in Task 6, not in the
  SCS driver itself)

### Implementation tips

- Use `uart_driver_install` + `uart_param_config` + `uart_set_pin` in
  `Begin()`. RX buffer size 256 should be plenty.
- For half-duplex behaviour, the Stack-chan base wiring exposes separate
  TX/RX pins to the ESP32, so just use the UART driver as full-duplex with
  no direction GPIO. (See vendor README.)
- `RecvStatus` should validate header bytes `0xFF 0xFF`, expected `id`,
  and `LEN <= buf_size + 2`; recompute checksum and reject mismatches.
- Use `uart_read_bytes` with a ~20 ms timeout per read; total status
  packet should arrive within a few hundred microseconds at 1 Mbps but
  give margin.
- Do NOT use the `ESP_ERROR_CHECK` macro on UART calls — log and
  return false instead. We are not allowed to panic on transient
  servo communication errors.

### Compile + build verification

The next session must:

1. Add a CMakeLists.txt to `main/boards/m5stack-stackchan/` if absent, so
   the new `feetech_scs.cc` gets picked up. (Check first whether the parent
   build picks up `main/boards/<board>/*.cc` automatically via a glob.)
2. Run `idf.py build` to verify the new file compiles cleanly.
3. Do NOT flash to hardware in this session — flashing is Task 6 territory
   where the driver gets wired into `StackchanMotion`. Build is enough for
   Task 4 sign-off.

## Other context the next session needs

- **Path α'** (decided 2026-05-12): board-level reuse in the colleague's
  framework + vendored MIT drivers from `m5stack/StackChan`. See
  rationale doc.
- **Hardware AEC mapping fix** (Task 3): board uses
  `AUDIO_INPUT_REFERENCE=false` + `ES7210_SEL_MIC1` only +
  `BOARD_TYPE_M5STACK_STACKCHAN` added to `USE_DEVICE_AEC` Kconfig
  whitelist. Software-ref(common) path is what's running on hardware
  right now and is validated.
- **Sentino agent ID** changed in commit `0054d95` but does not take
  effect until user runs `erase-flash flash monitor` and re-provisions.
- **Open Questions still active in spec:**
  - #7 Si12T head-touch deferred (FT6336 LCD touch is the trigger for Range B)
  - #8 `dependencies.lock` gitignored — discuss with upstream colleague at
    migration time
  - #9 State UI stuck on "listening" (agent_uid_hint=0; cosmetic)
  - #10 Audio quality tuning (Task 10)
  - #11 Framework I2C-contention crash on `display_weather` (Task 10
    or upstream fix)

## Discipline reminder

From `docs/upstream-merge-strategy.md`:

- New code lives in `main/boards/m5stack-stackchan/**` — add freely
- `main/Kconfig.projbuild` and `main/CMakeLists.txt` — edit in **isolated
  commits** tagged `[needed-for-stackchan]`
- `main/application.cc`, `main/audio/**`, `main/agora/**`, `main/display/**`,
  other boards' directories — **do not modify** (unless absolutely forced,
  and even then in isolated tagged commits)

## Build / flash / monitor reference

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
get_idf

# Switch board (only when changing board, not every flash)
python scripts/select_board.py m5stack-stackchan

# Build + flash + monitor in one go
idf.py -p /dev/cu.usbmodem1101 flash monitor

# Full reset (clears NVS — needed to make the new agent ID take effect)
idf.py -p /dev/cu.usbmodem1101 erase-flash flash monitor
```

Exit monitor with `Ctrl+]`.

## Commit chain so far (16 commits since main)

```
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

## What the next session should reply with first

Skip all the introductions and project context discovery — that is in the
documents listed above. Open with:

> "Read the handoff. I will now do (2) doc updates for GPL/MIT decision,
> then (3) write `feetech_scs.{h,cc}` as a single class with the API
> contract above, then commit each as its own focused commit. No
> hardware flashing in this session."

Then proceed directly to the work. If anything in the handoff is unclear,
ask once before starting.
