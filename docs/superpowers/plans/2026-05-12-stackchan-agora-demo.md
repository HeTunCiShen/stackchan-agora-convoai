# Stack-chan Agora Demo Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a `m5stack-stackchan` board to the existing ESP-IDF multi-board firmware, reusing 99% of the framework infrastructure plus MIT-vendored hardware drivers from `m5stack/StackChan`, so an M5Stack Stack-chan robot can hold real-time voice conversations with an Agora ConvoAI Agent with synchronised servo motion, RGB LED state, and emote display feedback.

**Architecture:** Path α' (board-level reuse). The Stack-chan board lives entirely under `main/boards/m5stack-stackchan/`. It reuses the framework's `WifiBoard`, `AudioCodec`, `EmoteDisplay`, `Application` state machine, Agora IoT SDK + Sentino link, AEC matrix, and Hotspot provisioning. Hardware-specific drivers (PY32IOExpander_Class for LED + VM rail, SCServo_lib for SCS0009 servos) are MIT-vendored from `m5stack/StackChan` under a `vendor/m5stack-stackchan-MIT/` subdirectory with copyright preserved.

**Tech Stack:** ESP-IDF v5.5.4, C++17, FreeRTOS, Agora IoT SDK, Sentino REST API, I2C/I2S/UART, MIT-vendored M5Stack drivers.

**Prerequisites:**
- Spec: [`docs/superpowers/specs/2026-05-12-stackchan-agora-demo-design.md`](../specs/2026-05-12-stackchan-agora-demo-design.md)
- Path rationale: [`docs/superpowers/specs/2026-05-12-path-selection-rationale.md`](../specs/2026-05-12-path-selection-rationale.md)
- Upstream merge discipline: [`docs/upstream-merge-strategy.md`](../../upstream-merge-strategy.md)

**Discipline reminder (per upstream-merge-strategy.md):**
- All new code lives under `main/boards/m5stack-stackchan/**`
- `main/Kconfig.projbuild` and `main/CMakeLists.txt` changes go in **isolated commits** with `[needed-for-stackchan]` in the message
- Do NOT modify `main/application.cc`, `main/audio/**`, `main/agora/**`, `main/display/**`, or other boards' directories

---

## Task 0: Environment preparation

Install ESP-IDF v5.5.4, verify it's the exact version the framework requires, and confirm the Stack-chan hardware enumerates a serial port.

**Files:** none (system setup only)

- [ ] **Step 1: Install system dependencies**

```bash
brew install cmake ninja dfu-util ccache python@3.11
```

Skip if already present. No expected output beyond brew's normal install logs.

- [ ] **Step 2: Clone ESP-IDF v5.5.4 with submodules**

```bash
mkdir -p ~/esp
cd ~/esp
git clone -b v5.5.4 --recursive https://github.com/espressif/esp-idf.git esp-idf-v5.5.4
cd esp-idf-v5.5.4
./install.sh esp32s3
```

The `--recursive` is mandatory — ESP-IDF puts substantial functionality in submodules (bluedroid, mbedtls, tinyusb). The `install.sh esp32s3` only fetches the xtensa-esp32s3 toolchain, saving ~3 GB vs `install.sh all`.

Expected: `install.sh` ends with `All done!`.

- [ ] **Step 3: Add an alias for activation**

Edit `~/.zshrc` and append:

```bash
alias get_idf='source ~/esp/esp-idf-v5.5.4/export.sh'
```

Reload: `source ~/.zshrc`

Run `get_idf && idf.py --version`. Expected output: `ESP-IDF v5.5.4`.

- [ ] **Step 4: Verify Stack-chan enumerates**

Plug Stack-chan into USB-C and run:

```bash
ls /dev/cu.usbserial-*
```

Expected: at least one line, e.g., `/dev/cu.usbserial-58FE0851121`. If empty, install M5Stack's CH9102 macOS driver from https://docs.m5stack.com/en/download.

Record the path; subsequent tasks need it as `<port>`.

---

## Task 1: Pre-Step-0 — Vendored-driver recon

Read M5Stack's MIT drivers from the StackChan factory firmware, identify the exact APIs we will call, and write an attribution README that documents what we found.

**Files:**
- Create: `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/README.md`

- [ ] **Step 1: Clone m5stack/StackChan shallowly to a scratch location**

```bash
cd /tmp
git clone --depth 1 https://github.com/m5stack/StackChan.git stackchan-recon
```

Expected: `Cloning into 'stackchan-recon'... done.`

- [ ] **Step 2: Read PY32IOExpander_Class to extract the LED + VM_EN APIs**

```bash
less /tmp/stackchan-recon/firmware/main/hal/drivers/PY32IOExpander_Class/PY32IOExpander_Class.hpp
less /tmp/stackchan-recon/firmware/main/hal/drivers/PY32IOExpander_Class/PY32IOExpander_Class.cpp
```

Write down:

- The exact method names for LED operations (expected: `setLedCount`, `setLedColor(idx, r, g, b)`, `setLedData`, `refreshLeds`)
- How VM_EN is exposed: a dedicated method (e.g., `enableVm(bool)`) OR a generic `digitalWrite(pin, level)` with a magic pin number. Find the pin or method by greping `hal_io_expander.cpp` / `hal_servo.cpp` for `VM`, `vm_en`, `setDirection`, `digitalWrite`:

```bash
grep -n "VM\|vm_en\|setDirection\|digitalWrite" /tmp/stackchan-recon/firmware/main/hal/hal_io_expander.cpp /tmp/stackchan-recon/firmware/main/hal/hal_servo.cpp
```

- The I2C address constant (expected `DEFAULT_ADDRESS = 0x6F`, alt `0x71`)
- The boot-time `begin()` requirement

- [ ] **Step 3: Read SCServo_lib to extract the SCS0009 API**

```bash
ls /tmp/stackchan-recon/firmware/main/hal/drivers/SCServo_lib/src/
less /tmp/stackchan-recon/firmware/main/hal/drivers/SCServo_lib/src/SCSCL.h
less /tmp/stackchan-recon/firmware/main/hal/drivers/SCServo_lib/src/SCSerial.cpp
```

Write down:

- The class name for SCS0009 (likely `SCSCL`)
- The method to set goal position (likely `WritePos(id, pos, time)`)
- The method to ping (likely `Ping(id)`)
- The default baud rate constant (probably `1000000`)
- The serial-IO virtual methods we need to override (likely in `SCSerial.h` — `writeSCS`, `readSCS`, `flushSCS`)

- [ ] **Step 4: Read M5Stack's wiring of these drivers**

```bash
less /tmp/stackchan-recon/firmware/main/hal/hal_servo.cpp
less /tmp/stackchan-recon/firmware/main/hal/hal_io_expander.cpp
```

Note the UART instance they use, baud rate constant, and any setup ordering (e.g., "expander.begin() before scservo.begin()").

- [ ] **Step 5: Create the vendor README**

Create `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/README.md` from the worktree root:

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
mkdir -p main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT
```

Write the file content:

````markdown
# Vendored MIT sources from m5stack/StackChan

This directory contains source files copied from
https://github.com/m5stack/StackChan (commit `<sha-from-clone>`) under
the MIT license. The copyright headers (`SPDX-FileCopyrightText` /
`SPDX-License-Identifier: MIT`) are preserved verbatim in every file.

## Why vendored

See [path-selection rationale](../../../../docs/superpowers/specs/2026-05-12-path-selection-rationale.md).
Short version: M5Stack already wrote and tested the PY32L020 and
SCS0009 drivers as clean ESP-IDF C++. We reuse them as-is rather than
reimplement.

## Contents

- `LICENSE` — M5Stack's MIT license, verbatim
- `PY32IOExpander_Class/` — PY32L020 IO + LED + ADC + PWM driver
- `SCServo_lib/` — Feetech SCS0009 servo protocol driver
- `m5log_shim.h` — local shim mapping `mclog` calls to `ESP_LOG` so
  vendored sources compile without modification
- `scservo_uart_adapter.{h,cc}` — wires SCServo_lib's serial-IO
  virtual methods to ESP-IDF `uart_driver_install` /
  `uart_write_bytes` / `uart_read_bytes`

## API summary (from Pre-Step-0 recon)

### PY32IOExpander_Class — LED API

- `setLedCount(uint8_t n)` — declare strip length
- `setLedColor(uint8_t idx, uint8_t r, uint8_t g, uint8_t b)`
- `setLedData(const uint8_t* buf, size_t len)` — bulk write
- `refreshLeds()` — push current buffer to LEDs

### PY32IOExpander_Class — VM_EN

<fill in from Step 2 recon: method name or pin number>

### SCServo_lib — SCS0009 API

- Class: `SCSCL` (or whatever was found)
- `Ping(uint8_t id)` returns servo ID or -1 on timeout
- `WritePos(uint8_t id, int16_t pos, uint16_t time)` — set goal
- Default baud constant: <fill in>

### Serial-IO callback structure

<fill in from Step 3 recon>

## Upstream

- Repo: https://github.com/m5stack/StackChan
- Path within upstream: `firmware/main/hal/drivers/{PY32IOExpander_Class,SCServo_lib}/`
- License: MIT (see `LICENSE` in this directory)
````

Fill in the `<fill in>` blocks with the findings from Steps 2 and 3. Replace `<sha-from-clone>` with the actual commit SHA from:

```bash
git -C /tmp/stackchan-recon rev-parse HEAD
```

- [ ] **Step 6: Commit the recon doc**

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
git add main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/README.md
git commit -m "docs(stackchan): pre-step-0 vendored-driver recon notes

API summary of m5stack/StackChan's MIT-licensed PY32IOExpander_Class
and SCServo_lib drivers, captured before vendoring. Documents the
exact methods we will call from stackchan_rgb_led and stackchan_motion."
```

---

## Task 2: Step 0 — Borrowed-shell validation

Flash the existing `m5stack-core-s3` board firmware onto the Stack-chan hardware (no code changes) and verify audio path + AEC + WiFi + voice agent all work. This validates our hardware-compatibility hypothesis before we invest in a new board.

**Files:**
- Modify: `main/agora_project_config.h` (Sentino credentials — local only, do not commit)

- [ ] **Step 1: Select the m5stack-core-s3 board**

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
get_idf
python scripts/select_board.py m5stack-core-s3
```

Expected: log line confirming the board switch and `.sdkconfig/m5stack-core-s3.sdkconfig` produced.

- [ ] **Step 2: Configure Sentino credentials**

Go to https://studio.sentino.jp/home, register, create an agent. Note the `API token` and `agent id`.

Edit `main/agora_project_config.h`. Set:

```c
#define SENTINO_API_BEARER_TOKEN "<your-token>"
#define SENTINO_USER_ID          "stackchan-test-001"
#define SENTINO_DEVICE_ID        12345
#define CONFIG_SENTINO_DEFAULT_AGENT_ID "<your-agent-id>"
```

Keep `SENTINO_API_BASE_URL` at default. **Do not commit these credentials** — they're for local validation only.

- [ ] **Step 3: Build**

```bash
idf.py build
```

Expected: builds to completion with `Project build complete`. First build takes 5–10 min as it pulls managed components per `dependencies.lock`.

- [ ] **Step 4: Flash and monitor**

```bash
idf.py -p <port> flash monitor
```

Replace `<port>` with the path recorded in Task 0 Step 4. If flashing fails: hold Stack-chan's reset button for ~3 seconds until the internal LED turns green, release, retry.

Expected in monitor: device boots, `I2cDetect` log shows AXP2101 / AW9523 / FT6336 / ES7210 / AW88298 all responding, Hotspot SSID appears.

Exit monitor with `Ctrl+]`.

- [ ] **Step 5: Connect to Hotspot and provision WiFi**

On your phone or laptop, connect to the SSID Stack-chan advertises (likely `Agora-Convo-AP` or similar — note exact name from monitor). A captive portal page should open automatically. Enter your home/event WiFi credentials. Stack-chan should reboot and connect.

Expected in monitor after reconnect: `WIFI_EVENT_STA_CONNECTED` followed by `IP_EVENT_STA_GOT_IP`.

- [ ] **Step 6: Hold a 30-second voice conversation**

Wait for the device to reach idle state. Trigger a conversation (LCD touch short-press). Speak for 30 seconds, at least 3 turns with the Agent.

Pass criteria:
- Agent responds within ~1 second of your turn ending
- Stack-chan speaker output is audible at normal demo volume
- The Agent does NOT trigger on its own playback (no echo-into-ASR loop)
- No `ESP_ERR_*` panics in monitor during the conversation

- [ ] **Step 7: Record findings**

If any fail-mode showed up (silent audio / I2C device missing / echo loop / Hotspot didn't appear / panic), append to a scratch note `findings.txt` in your home directory (not committed). Cross-reference the spec's "Fail-mode triage" table to localise the issue:

- Missing I2C devices → AW9523 / AXP2101 init order
- Silent audio → AW88298 reset via AW9523 P0 not firing
- Echo into ASR → ES7210 channel mask
- Hotspot absent → menuconfig setting or stale NVS

Do not fix yet — Task 3 forks to our own board where we can iterate without touching m5stack-core-s3.

- [ ] **Step 8: Verification gate**

Before proceeding to Task 3, you must be able to answer "yes" to all of:

- Did Stack-chan boot cleanly?
- Did Hotspot provisioning work?
- Did a 30-second voice conversation complete?
- Is AEC adequate (no echo loop)?

If any "no", investigate using the spec's fail-mode triage table before proceeding. Do NOT proceed to Task 3 if Step 0 fails — that means the hardware-compatibility hypothesis is wrong and the entire plan must be reconsidered.

---

## Task 3: Step 1 — Fork m5stack-core-s3 into m5stack-stackchan

Create the new board directory by copying m5stack-core-s3, rename the class and identifiers, register it in Kconfig and CMakeLists, and verify it builds and runs with identical behaviour to Task 2.

**Files:**
- Create: `main/boards/m5stack-stackchan/` (all files copied from m5stack-core-s3)
- Modify: `main/Kconfig.projbuild` — append new BOARD_TYPE
- Modify: `main/CMakeLists.txt` — append new elseif branch

- [ ] **Step 1: Copy the m5stack-core-s3 directory**

```bash
cd /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo
cp -R main/boards/m5stack-core-s3 main/boards/m5stack-stackchan
ls main/boards/m5stack-stackchan/
```

Expected file listing: `README.md  config.h  config.json  cores3_audio_codec.cc  cores3_audio_codec.h  m5stack_core_s3.cc`

- [ ] **Step 2: Rename the board class file**

```bash
git -C /Users/liangzheng/Desktop/esp32s3-20260523/.worktrees/stackchan-demo \
    mv main/boards/m5stack-stackchan/m5stack_core_s3.cc \
       main/boards/m5stack-stackchan/m5stack_stackchan.cc
```

Note: file is not yet tracked since the directory was just copied. Use plain `mv` if `git mv` complains:

```bash
mv main/boards/m5stack-stackchan/m5stack_core_s3.cc \
   main/boards/m5stack-stackchan/m5stack_stackchan.cc
```

- [ ] **Step 3: Rename class + tag in the .cc**

Edit `main/boards/m5stack-stackchan/m5stack_stackchan.cc`. Find every occurrence of:

- `#define TAG "M5StackCoreS3Board"` → `#define TAG "StackchanBoard"`
- `class M5StackCoreS3Board` → `class StackchanBoard`
- `M5StackCoreS3Board()` (constructor) → `StackchanBoard()`
- `DECLARE_BOARD(M5StackCoreS3Board);` → `DECLARE_BOARD(StackchanBoard);`

Use a single sed for safety:

```bash
sed -i.bak 's/M5StackCoreS3Board/StackchanBoard/g' \
    main/boards/m5stack-stackchan/m5stack_stackchan.cc
rm main/boards/m5stack-stackchan/m5stack_stackchan.cc.bak
grep -n "StackchanBoard\|M5StackCoreS3Board" main/boards/m5stack-stackchan/m5stack_stackchan.cc | head -10
```

Expected: only `StackchanBoard` matches, no remaining `M5StackCoreS3Board`.

- [ ] **Step 4: Update config.json**

Edit `main/boards/m5stack-stackchan/config.json`. Change the `name` field from `"m5stack-core-s3"` to `"m5stack-stackchan"`. Keep `target` as `"esp32s3"`.

```json
{
    "target": "esp32s3",
    "builds": [
        {
            "name": "m5stack-stackchan"
        }
    ]
}
```

- [ ] **Step 5: Update README**

Rewrite `main/boards/m5stack-stackchan/README.md`:

```markdown
# m5stack-stackchan

Board support for the M5Stack Stack-chan (K151 / CoreS3 main + base).

This board reuses the audio path, display, touch, PMIC, and I2C
configuration from m5stack-core-s3 (the main board electronics are
identical). The base-specific peripherals (servos, RGB LEDs, head
touch, NFC, IR, INA226 battery gauge) are exposed via vendored MIT
drivers from https://github.com/m5stack/StackChan — see
`vendor/m5stack-stackchan-MIT/`.

## Build

```bash
python scripts/select_board.py m5stack-stackchan
idf.py build
```

## Flash

```bash
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

To enter download mode if flashing fails: hold the reset button for
~3 seconds until the internal LED turns green, then release.

## Design

See `docs/superpowers/specs/2026-05-12-stackchan-agora-demo-design.md`.
```

- [ ] **Step 6: Add the BOARD_TYPE to Kconfig.projbuild (isolated commit)**

Open `main/Kconfig.projbuild`. Find the `choice BOARD_TYPE` block. Find the end of the choice (look for `endchoice`). Just before `endchoice`, add:

```kconfig
    config BOARD_TYPE_M5STACK_STACKCHAN
        bool "M5Stack Stack-chan (K151 / CoreS3)"
        depends on IDF_TARGET_ESP32S3
```

Commit only this change with the `[needed-for-stackchan]` prefix so it's easy to migrate to upstream later:

```bash
git add main/Kconfig.projbuild
git commit -m "[needed-for-stackchan] kconfig: add BOARD_TYPE_M5STACK_STACKCHAN

Register the Stack-chan board variant so scripts/select_board.py and
menuconfig can select it. Single-line addition, isolated for clean
migration when the colleague's upstream becomes available (see
docs/upstream-merge-strategy.md)."
```

- [ ] **Step 7: Add the build branch to CMakeLists.txt (isolated commit)**

Open `main/CMakeLists.txt`. Find the elseif chain that handles other boards (search for `CONFIG_BOARD_TYPE_M5STACK_CORE_S3` to find the m5stack-core-s3 entry and use it as a model). After the m5stack-core-s3 elseif, add:

```cmake
elseif(CONFIG_BOARD_TYPE_M5STACK_STACKCHAN)
    set(BOARD_TYPE "m5stack-stackchan")
    set(BUILTIN_TEXT_FONT font_puhui_basic_20_4)
    set(BUILTIN_ICON_FONT font_awesome_20_4)
    set(DEFAULT_EMOJI_COLLECTION twemoji_64)
```

Commit only this change:

```bash
git add main/CMakeLists.txt
git commit -m "[needed-for-stackchan] cmake: add build branch for m5stack-stackchan

Single elseif addition mirroring m5stack-core-s3's branch. Sets BOARD_TYPE,
font, and emoji collection for the new board. Isolated commit to
simplify upstream migration."
```

- [ ] **Step 8: Build the new board and verify identical behaviour**

```bash
python scripts/select_board.py m5stack-stackchan
idf.py build
idf.py -p <port> flash monitor
```

Expected: Stack-chan behaviour is identical to Task 2 (Hotspot, voice conversation, AEC). The only visible difference is that some logs reference `StackchanBoard` instead of `M5StackCoreS3Board`.

If this fails, the typical culprits are:
- Kconfig entry typo → menuconfig can't find the option
- CMakeLists font/emoji name typo → build error mentioning missing asset
- `DECLARE_BOARD` not properly renamed → linker error about missing `M5StackCoreS3Board`

- [ ] **Step 9: Commit the new board directory (NOT including Kconfig/CMakeLists, which are already committed separately)**

```bash
git add main/boards/m5stack-stackchan/
git commit -m "feat(stackchan): fork m5stack-core-s3 into m5stack-stackchan board

Created via cp -R + class rename M5StackCoreS3Board -> StackchanBoard.
Behaviour identical to m5stack-core-s3 at this point; the directory
exists to receive base-specific peripheral additions in subsequent
commits (servos, LEDs, head touch) without polluting the original
m5stack-core-s3 board which other users may depend on.

Also gives Stack-chan its own board identity for OTA-channel
purposes (see docs/custom-board.md warning)."
```

---

## Task 4: Step 2a — Vendor SCServo_lib (no adapter needed)

Copy M5Stack's MIT-licensed SCServo_lib into the vendor subdirectory
with its copyright header preserved. **Task 1 recon discovered that
`SCSerial::begin(uart_port_t, baud, tx, rx, buf_size)` already wires
ESP-IDF `uart_driver_install` / `uart_param_config` / `uart_set_pin`
internally** — the `scservo_uart_adapter.{h,cc}` originally planned
in Step 4 is NOT needed. Skip steps that build it.

**Files:**
- Create: `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/LICENSE`
- Create: `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/SCServo_lib/...` (multiple)
- Modify: `main/boards/m5stack-stackchan/CMakeLists.txt` (if board-level CMakeLists exists; otherwise the parent build picks up sources automatically — verify)

- [ ] **Step 1: Copy the MIT license verbatim**

```bash
cp /tmp/stackchan-recon/firmware/LICENSE \
   main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/LICENSE
```

Verify the copyright line `Copyright (c) 2026 M5Stack Technology CO LTD` is intact:

```bash
head -3 main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/LICENSE
```

- [ ] **Step 2: Copy SCServo_lib verbatim**

```bash
cp -R /tmp/stackchan-recon/firmware/main/hal/drivers/SCServo_lib \
      main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/SCServo_lib
ls main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/SCServo_lib/src/
```

Expected: `INST.h  SCS.cpp  SCS.h  SCSCL.cpp  SCSCL.h  SCSerial.cpp  SCSerial.h` (or similar — the exact file list depends on M5Stack's library).

Verify SPDX headers survived:

```bash
head -5 main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/SCServo_lib/src/SCSCL.h
```

Expected to see `SPDX-FileCopyrightText` / `SPDX-License-Identifier: MIT`. If they're not in M5Stack's version, that's OK — the LICENSE file at the vendor root covers them.

- [ ] **Step 3: (skipped — no logger shim needed)**

Task 1 recon confirmed the vendored driver headers and impls do
**not** use `mclog` directly — only the M5Stack factory wrapper files
(`hal_io_expander.cpp` / `hal_servo.cpp`) do, and we are NOT vendoring
those. If a build error during Step 6 mentions `mooncake_log.h` or
`mclog::`, then create `m5log_shim.h` matching the macros in the
offending file. Otherwise skip.

- [ ] **Step 4: (skipped — no UART adapter needed)**

Task 1 recon confirmed `SCSerial::begin(uart_port_t, int baud, int
tx_pin, int rx_pin, int buf_size=1024)` already calls
`uart_driver_install` + `uart_param_config` + `uart_set_pin` for us.
The board / motion code calls `SCSCL::begin(UART_NUM_1, 1000000, 6, 7)`
directly. No adapter class to write.

- [ ] **Step 5: Ensure the board CMakeLists picks up vendored sources**

Check whether `main/boards/m5stack-stackchan/` has its own `CMakeLists.txt`:

```bash
ls main/boards/m5stack-stackchan/CMakeLists.txt 2>&1
```

If yes, edit it to add the vendored sources and include directories. If no, the framework's top-level CMakeLists.txt likely globs `main/boards/<active-board>/**/*.cc`. Check:

```bash
grep -n "boards/" main/CMakeLists.txt | head -10
```

If globbing is used, the vendored .cpp files will be picked up automatically. If not, add an explicit CMakeLists.txt in `main/boards/m5stack-stackchan/` modelled on other boards (e.g., look at `main/boards/sensecap-watcher/CMakeLists.txt` if present).

If you must create one, write `main/boards/m5stack-stackchan/CMakeLists.txt`:

```cmake
# Auto-discovered by parent CMakeLists for the active board.
# Pulls in our wrappers + the vendored MIT sources.

file(GLOB_RECURSE STACKCHAN_BOARD_SRC
    "${CMAKE_CURRENT_LIST_DIR}/*.cc"
    "${CMAKE_CURRENT_LIST_DIR}/*.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/vendor/m5stack-stackchan-MIT/*.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/vendor/m5stack-stackchan-MIT/SCServo_lib/src/*.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/*.cpp"
)

set(BOARD_SOURCES ${STACKCHAN_BOARD_SRC} PARENT_SCOPE)
set(BOARD_INCLUDE_DIRS
    "${CMAKE_CURRENT_LIST_DIR}"
    "${CMAKE_CURRENT_LIST_DIR}/vendor/m5stack-stackchan-MIT"
    PARENT_SCOPE)
```

This is a **template** — adjust variable names to match what the parent CMakeLists expects (look at how m5stack-core-s3 publishes its sources to the parent build, if it has its own CMakeLists).

- [ ] **Step 6: Build and verify it compiles**

```bash
idf.py build 2>&1 | tail -30
```

Expected: completes successfully. If there are compile errors in the vendored SCServo_lib code, the most likely cause is:

- A header not found → adjust `#include` paths in `scservo_uart_adapter.h`
- Missing `Arduino.h` (some M5Stack vendored code may include this) → add stub or replace with `<cstdint>`
- C++ standard mismatch → check that the SCServo_lib doesn't require Arduino-only types

If you hit `Arduino.h not found`, the cleanest fix is to add `vendor/m5stack-stackchan-MIT/Arduino_stub.h` declaring just the types the library uses (typically nothing — most SCServo_lib code is plain C++).

- [ ] **Step 7: Commit the vendored library + adapter**

```bash
git add main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/
git add main/boards/m5stack-stackchan/CMakeLists.txt   # if you created one
git commit -m "feat(stackchan): vendor SCServo_lib from m5stack/StackChan (MIT)

Imports the SCS0009 protocol driver verbatim under MIT license from
https://github.com/m5stack/StackChan/firmware/main/hal/drivers/SCServo_lib.
Adds an ESP-IDF UART adapter (scservo_uart_adapter.{h,cc}) and a
logger shim (m5log_shim.h) so the vendored sources compile inside
this project without modification.

Vendor sources are isolated under vendor/m5stack-stackchan-MIT/
with LICENSE preserved verbatim and SPDX headers untouched."
```

---

## Task 5: Step 2c part 1 — Vendor PY32IOExpander_Class

Copy M5Stack's MIT-licensed PY32 driver. It is self-contained ESP-IDF C++ — no UART adapter needed.

**Files:**
- Create: `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/PY32IOExpander_Class.{hpp,cpp}`

- [ ] **Step 1: Copy PY32IOExpander_Class verbatim**

```bash
cp -R /tmp/stackchan-recon/firmware/main/hal/drivers/PY32IOExpander_Class \
      main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/PY32IOExpander_Class
head -5 main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/PY32IOExpander_Class.hpp
```

Expected: `SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD` / `SPDX-License-Identifier: MIT`.

- [ ] **Step 2: Build to verify it compiles standalone**

```bash
idf.py build 2>&1 | tail -30
```

Expected: build completes (no one uses the class yet, but it should still compile). If the .cpp references `mclog` or another M5Stack-specific helper, add `#include "../m5log_shim.h"` near its top.

- [ ] **Step 3: Commit**

```bash
git add main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/
git commit -m "feat(stackchan): vendor PY32IOExpander_Class from m5stack/StackChan (MIT)

Imports the PY32L020 expander driver (LED + GPIO + ADC + PWM via I2C)
verbatim under MIT license from
https://github.com/m5stack/StackChan/firmware/main/hal/drivers/PY32IOExpander_Class.
No adapter needed — it is already a clean ESP-IDF C++ class using
the i2c_master driver directly."
```

---

## Task 6: Step 2b — StackchanMotion (servos + VM_EN)

Build the motion state machine that drives the X (yaw) and Y (pitch) servos based on the application's device state, gated through the PY32L020 VM rail.

**Files:**
- Modify: `main/boards/m5stack-stackchan/config.h` — add SCS UART pins + IDs
- Create: `main/boards/m5stack-stackchan/stackchan_motion.{h,cc}`
- Modify: `main/boards/m5stack-stackchan/m5stack_stackchan.cc` — instantiate motion in board ctor

- [ ] **Step 1: Add servo config to config.h**

Append to `main/boards/m5stack-stackchan/config.h` (above the `#endif`):

```c
// Stack-chan base — SCS0009 servo bus
#define STACKCHAN_SCS_UART_PORT  UART_NUM_1
#define STACKCHAN_SCS_TX_GPIO    GPIO_NUM_6
#define STACKCHAN_SCS_RX_GPIO    GPIO_NUM_7
#define STACKCHAN_SCS_BAUD       1000000

// Servo IDs (Feetech ID assignment — verify by PING during Task 6 Step 5)
#define STACKCHAN_SERVO_ID_X     1
#define STACKCHAN_SERVO_ID_Y     2

// Centre / range constants (positions are SCS0009 raw 0..1023)
#define STACKCHAN_SERVO_X_CENTER 512
#define STACKCHAN_SERVO_Y_CENTER 512
#define STACKCHAN_SERVO_X_RANGE  150  // ±150 raw units ≈ ±26°
#define STACKCHAN_SERVO_Y_RANGE  80   // ±80 raw units ≈ ±14°
```

If Task 1 Step 4 revealed different servo IDs (M5Stack may have assigned `0x14` / `0x15` etc), adjust `STACKCHAN_SERVO_ID_X/Y` here.

- [ ] **Step 2: Write stackchan_motion.h**

```cpp
/*
 * Stack-chan motion state machine — drives the X (yaw) and Y (pitch)
 * SCS0009 servos in response to Application device state changes.
 * Servo power (VM rail) is gated by the PY32IOExpander_Class
 * instance owned by the board, passed in by reference.
 */
#pragma once

#include <atomic>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "device_state.h"
#include "vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/PY32IOExpander_Class.hpp"
#include "vendor/m5stack-stackchan-MIT/SCServo_lib/src/SCSCL.h"

namespace stackchan {

class StackchanMotion {
public:
    explicit StackchanMotion(m5::PY32IOExpander_Class& expander);
    ~StackchanMotion();

    bool Start();           // creates the motion task, enables VM rail
    void Stop();            // disables VM rail, kills the task
    void OnStateChange(DeviceState s);

private:
    static void TaskTrampoline(void* arg);
    void Loop();

    void EnableVm(bool on);
    void WritePos(uint8_t id, int16_t pos, uint16_t time_ms);

    // Motion sequence implementations
    void TickIdle(uint32_t t_ms);
    void TickListening(uint32_t t_ms);
    void TickSpeaking(uint32_t t_ms);
    void TickError(uint32_t t_ms);

    m5::PY32IOExpander_Class& _expander;
    SCSCL _servo;  // self-contained; Start() calls _servo.begin(uart, baud, tx, rx)
    std::atomic<DeviceState> _state{DeviceState::kIdle};  // adjust if framework uses a different enum
    TaskHandle_t _task = nullptr;
    bool _vm_on = false;
};

}  // namespace stackchan
```

**Note:** Replace `DeviceState::kIdle` / `kListening` / `kSpeaking` / `kError` with the actual identifiers from `main/device_state.h`. Confirm by:

```bash
grep -n "kDeviceState\|enum.*DeviceState" main/device_state.h
```

The framework very likely uses names like `kDeviceStateIdle`, `kDeviceStateListening`, etc. Adjust the include and identifier usage to match exactly.

- [ ] **Step 3: Write stackchan_motion.cc**

```cpp
/*
 * SPDX-License-Identifier: MIT  -- our own glue, not vendored
 */
#include "stackchan_motion.h"

#include "config.h"
#include "esp_log.h"
#include "esp_timer.h"

static constexpr char TAG[] = "Motion";

namespace stackchan {

StackchanMotion::StackchanMotion(m5::PY32IOExpander_Class& expander)
    : _expander(expander) {
    // SCSCL inherits SCSerial which has built-in ESP-IDF uart_driver
    // wiring (per Task 1 recon). Start() calls _servo.begin() with
    // pins/baud from config.h. Nothing more needed in the ctor.
}

StackchanMotion::~StackchanMotion() {
    Stop();
}

bool StackchanMotion::Start() {
    // 1. Configure VM pin once (output, pull-up) — required before digitalWrite
    _expander.setDirection(0, true);
    _expander.setPullMode(0, true);

    // 2. Power up VM rail
    EnableVm(true);
    vTaskDelay(pdMS_TO_TICKS(200));  // let VM stabilise (matches factory firmware)

    // 3. Bring up SCS bus — SCSerial::begin handles UART driver install
    if (!_servo.begin(STACKCHAN_SCS_UART_PORT, STACKCHAN_SCS_BAUD,
                      STACKCHAN_SCS_TX_GPIO, STACKCHAN_SCS_RX_GPIO)) {
        ESP_LOGE(TAG, "SCSCL begin failed");
        return false;
    }

    // 4. PING the servos to confirm they're alive before centring.
    //    SCSCL inherits Ping() from the SCS base class.
    if (_servo.Ping(STACKCHAN_SERVO_ID_X) < 0 ||
        _servo.Ping(STACKCHAN_SERVO_ID_Y) < 0) {
        ESP_LOGE(TAG, "servo PING failed (X or Y) — check VM rail + ID assignment");
        return false;
    }
    WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER, 500);
    WritePos(STACKCHAN_SERVO_ID_Y, STACKCHAN_SERVO_Y_CENTER, 500);

    xTaskCreatePinnedToCore(TaskTrampoline, "stackchan_motion",
                            4096, this, /*prio*/ 3, &_task, /*core*/ 1);
    return true;
}

void StackchanMotion::Stop() {
    if (_task) { vTaskDelete(_task); _task = nullptr; }
    EnableVm(false);
}

void StackchanMotion::OnStateChange(DeviceState s) {
    _state.store(s);
}

// ---- VM rail control ----
// Per Task 1 recon (m5stack/StackChan hal_io_expander.cpp): VM_EN is
// PY32 pin 0. setDirection + setPullMode happen once in Start();
// here we just toggle the level.
void StackchanMotion::EnableVm(bool on) {
    if (on == _vm_on) return;
    _expander.digitalWrite(0, on);
    _vm_on = on;
    ESP_LOGI(TAG, "VM rail %s", on ? "ON" : "OFF");
}

void StackchanMotion::WritePos(uint8_t id, int16_t pos, uint16_t time_ms) {
    // SCSCL::WritePos(id, pos, time, speed) — speed=0 means use time only
    _servo.WritePos(id, pos, time_ms, /*speed*/0);
}

void StackchanMotion::TaskTrampoline(void* arg) {
    static_cast<StackchanMotion*>(arg)->Loop();
}

void StackchanMotion::Loop() {
    const TickType_t period = pdMS_TO_TICKS(50);  // 20 Hz
    TickType_t last_wake = xTaskGetTickCount();
    const uint32_t t0 = esp_timer_get_time() / 1000;

    while (true) {
        vTaskDelayUntil(&last_wake, period);
        const uint32_t t = (esp_timer_get_time() / 1000) - t0;
        switch (_state.load()) {
            case DeviceState::kIdle:      TickIdle(t); break;
            case DeviceState::kListening: TickListening(t); break;
            case DeviceState::kSpeaking:  TickSpeaking(t); break;
            case DeviceState::kError:     TickError(t); break;
            default: break;
        }
    }
}

// ---- per-state motion sequences ----
void StackchanMotion::TickIdle(uint32_t t_ms) {
    // Gentle gaze sway: sinusoidal X around centre, ±5°, 4 s period
    static uint32_t last_write = 0;
    if (t_ms - last_write < 200) return;
    last_write = t_ms;
    const double phase = (t_ms % 4000) / 4000.0 * 2.0 * 3.14159;
    const int16_t off = static_cast<int16_t>(sin(phase) * 25);
    WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER + off, 200);
}

void StackchanMotion::TickListening(uint32_t t_ms) {
    // Slight forward lean (Y tilts up by 10° equivalent), hold X centre
    static bool done = false;
    if (done) return;
    done = true;
    WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER, 300);
    WritePos(STACKCHAN_SERVO_ID_Y, STACKCHAN_SERVO_Y_CENTER + 50, 300);
}

void StackchanMotion::TickSpeaking(uint32_t t_ms) {
    // Periodic Y nod every ~1.5 s
    static uint32_t last_nod = 0;
    if (t_ms - last_nod < 1500) return;
    last_nod = t_ms;
    WritePos(STACKCHAN_SERVO_ID_Y, STACKCHAN_SERVO_Y_CENTER - 30, 200);
    vTaskDelay(pdMS_TO_TICKS(250));
    WritePos(STACKCHAN_SERVO_ID_Y, STACKCHAN_SERVO_Y_CENTER + 30, 200);
}

void StackchanMotion::TickError(uint32_t t_ms) {
    // Sharp head shake: X ±20° twice, then settle
    static bool done = false;
    if (done) return;
    done = true;
    for (int i = 0; i < 2; ++i) {
        WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER - 100, 150);
        vTaskDelay(pdMS_TO_TICKS(180));
        WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER + 100, 150);
        vTaskDelay(pdMS_TO_TICKS(180));
    }
    WritePos(STACKCHAN_SERVO_ID_X, STACKCHAN_SERVO_X_CENTER, 200);
}

}  // namespace stackchan
```

**Fix-up needed before this compiles cleanly:**
- Replace `_expander.digitalWrite(...)` in `EnableVm` with the exact VM_EN method from Task 1 Step 2 findings.
- Replace `_servo.pSerial = &_uart` with the actual binding mechanism (member assignment, constructor parameter, or virtual override) found in Task 1 Step 3.
- Replace `DeviceState::kIdle` etc. with the actual enum values from `main/device_state.h`.

- [ ] **Step 4: Instantiate motion in the board class**

Edit `main/boards/m5stack-stackchan/m5stack_stackchan.cc`. Add includes near the top:

```cpp
#include "vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/PY32IOExpander_Class.hpp"
#include "stackchan_motion.h"
#include "esp_timer.h"
```

Inside the `StackchanBoard` class, add private members:

```cpp
m5::PY32IOExpander_Class* py32_ = nullptr;
stackchan::StackchanMotion* motion_ = nullptr;
```

In the constructor, after `InitializeI2c()`, add:

```cpp
void InitializePy32() {
    // Per Task 1 recon: PY32 may need up to ~1200 ms after power-on
    // before begin() succeeds (matches m5stack/StackChan factory
    // hal_io_expander.cpp retry pattern).
    py32_ = new m5::PY32IOExpander_Class(i2c_bus_);
    const uint32_t deadline_ms = (esp_timer_get_time() / 1000) + 1200;
    while ((esp_timer_get_time() / 1000) < deadline_ms) {
        vTaskDelay(pdMS_TO_TICKS(200));
        if (py32_->begin()) {
            ESP_LOGI(TAG, "PY32 ready");
            return;
        }
        ESP_LOGW(TAG, "PY32 begin retrying...");
    }
    ESP_LOGE(TAG, "PY32 begin timeout — LED + servo power disabled");
    delete py32_;
    py32_ = nullptr;
}

void InitializeMotion() {
    if (!py32_) {
        ESP_LOGW(TAG, "skipping motion init — no PY32");
        return;
    }
    motion_ = new stackchan::StackchanMotion(*py32_);
    motion_->Start();  // brings up VM rail + SCS bus internally
}
```

And call them from the constructor after `InitializeI2c()`:

```cpp
InitializeI2c();
InitializeAxp2101();
InitializeAw9523();
InitializePy32();      // <-- new
I2cDetect();
InitializeSpi();
InitializeIli9342Display();
InitializeCamera();
InitializeFt6336TouchPad();
InitializeMotion();    // <-- new (after display so failures are visible)
GetBacklight()->RestoreBrightness();
```

- [ ] **Step 5: Wire motion to application state**

Find how the framework notifies boards of state changes. Search:

```bash
grep -rn "OnStateChange\|state_changed\|kDeviceState" main/application.cc main/boards/common/ | head -10
```

If `Application` has an observable-pattern callback (e.g., `OnDeviceStateChanged([](DeviceState s) { ... })`), register in `InitializeMotion`. Otherwise, poll in the motion task by calling `Application::GetInstance().GetDeviceState()` periodically — change `TaskTrampoline::Loop` to:

```cpp
const DeviceState s = Application::GetInstance().GetDeviceState();
if (s != _state.load()) {
    _state.store(s);
}
// ... rest of switch
```

Whichever pattern the framework supports is fine — pick the one that fits and adjust.

- [ ] **Step 6: Build, flash, and observe motion**

```bash
idf.py build && idf.py -p <port> flash monitor
```

Expected after boot:

```
I (xxxx) Motion: VM rail ON
I (xxxx) ScsUart: SCS UART up: port=1 tx=6 rx=7 baud=1000000
```

Then physically observe: Stack-chan's head should perform the centre-then-idle sway motion. Trigger a chat (touch LCD short-press) and watch listening → speaking → idle transitions.

- [ ] **Step 7: Fail-mode triage**

If "servo PING failed":
- VM rail not actually on → check `EnableVm` is calling the correct PY32 method (review Task 1 Step 2 findings)
- Wrong UART pins → re-verify `STACKCHAN_SCS_TX_GPIO` / `STACKCHAN_SCS_RX_GPIO` against M5Stack docs
- Wrong baud → check the constant in vendored `SCSCL.h` and update `STACKCHAN_SCS_BAUD`
- Wrong servo IDs → flash a one-shot debug PING loop over IDs 0..15 in `Start()` to discover IDs

If servos move but jitter wildly:
- Period too short → reduce 20 Hz to 5 Hz in `Loop`
- Sequence math wrong → run only `TickIdle` first (comment out others) to isolate

- [ ] **Step 8: Commit**

```bash
git add main/boards/m5stack-stackchan/config.h
git add main/boards/m5stack-stackchan/stackchan_motion.h
git add main/boards/m5stack-stackchan/stackchan_motion.cc
git add main/boards/m5stack-stackchan/m5stack_stackchan.cc
git commit -m "feat(stackchan): motion state machine driving SCS0009 servos

Adds StackchanMotion class that observes the Application device state
and drives the X/Y servos through the vendored SCServo_lib. Servo
power is gated via the vendored PY32IOExpander_Class (VM_EN).

Motion sequences:
- idle: gentle X sway
- listening: forward Y tilt
- speaking: periodic Y nod
- error: X head-shake

Non-blocking: runs on its own 20 Hz task on core 1, motion failure
never blocks the audio path on core 0."
```

---

## Task 7: Step 2c part 2 — StackchanRgbLed (state → colour patterns)

Thin wrapper around the vendored PY32IOExpander_Class that maps device states to LED colour patterns and runs the animation on a low-priority task.

**Files:**
- Create: `main/boards/m5stack-stackchan/stackchan_rgb_led.{h,cc}`
- Modify: `main/boards/m5stack-stackchan/m5stack_stackchan.cc` — instantiate in board

- [ ] **Step 1: Write stackchan_rgb_led.h**

```cpp
#pragma once

#include <atomic>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "device_state.h"
#include "vendor/m5stack-stackchan-MIT/PY32IOExpander_Class/PY32IOExpander_Class.hpp"

namespace stackchan {

class StackchanRgbLed {
public:
    explicit StackchanRgbLed(m5::PY32IOExpander_Class& expander);
    ~StackchanRgbLed();

    bool Start();   // creates animation task; assumes expander.begin() already called
    void Stop();
    void OnStateChange(DeviceState s);

private:
    static void TaskTrampoline(void* arg);
    void Loop();

    void RenderBoot(uint32_t t);
    void RenderIdle(uint32_t t);
    void RenderListening(uint32_t t);
    void RenderSpeaking(uint32_t t);
    void RenderError(uint32_t t);

    void SetAll(uint8_t r, uint8_t g, uint8_t b);
    void SetAllScaled(uint8_t r, uint8_t g, uint8_t b, float scale);

    m5::PY32IOExpander_Class& _expander;
    std::atomic<DeviceState> _state{DeviceState::kIdle};
    TaskHandle_t _task = nullptr;
    static constexpr int LED_COUNT = 12;
};

}  // namespace stackchan
```

- [ ] **Step 2: Write stackchan_rgb_led.cc**

```cpp
#include "stackchan_rgb_led.h"

#include <math.h>
#include "esp_log.h"
#include "esp_timer.h"

static constexpr char TAG[] = "RgbLed";

namespace stackchan {

StackchanRgbLed::StackchanRgbLed(m5::PY32IOExpander_Class& expander)
    : _expander(expander) {}

StackchanRgbLed::~StackchanRgbLed() {
    Stop();
}

bool StackchanRgbLed::Start() {
    // Per Task 1 recon (hal_io_expander.cpp): WS2812 data line is
    // PY32 pin 13. Setup must happen before any LED writes.
    _expander.setDirection(13, true);     // output
    _expander.setPullMode(13, true);      // pull-up
    _expander.setDriveMode(13, false);    // push-pull
    _expander.setLedCount(LED_COUNT);

    // Cold-boot guard: factory firmware writes black twice (first
    // write occasionally drops on power-on).
    SetAll(0, 0, 0);
    _expander.refreshLeds();
    vTaskDelay(pdMS_TO_TICKS(50));
    SetAll(0, 0, 0);
    _expander.refreshLeds();

    xTaskCreatePinnedToCore(TaskTrampoline, "stackchan_rgb",
                            3072, this, /*prio*/ 2, &_task, /*core*/ 1);
    return true;
}

void StackchanRgbLed::Stop() {
    if (_task) { vTaskDelete(_task); _task = nullptr; }
    SetAll(0, 0, 0);
    _expander.refreshLeds();
}

void StackchanRgbLed::OnStateChange(DeviceState s) {
    _state.store(s);
}

void StackchanRgbLed::SetAll(uint8_t r, uint8_t g, uint8_t b) {
    for (int i = 0; i < LED_COUNT; ++i) {
        _expander.setLedColor(i, r, g, b);
    }
}

void StackchanRgbLed::SetAllScaled(uint8_t r, uint8_t g, uint8_t b, float s) {
    if (s < 0) s = 0; if (s > 1) s = 1;
    SetAll(static_cast<uint8_t>(r * s),
           static_cast<uint8_t>(g * s),
           static_cast<uint8_t>(b * s));
}

void StackchanRgbLed::TaskTrampoline(void* arg) {
    static_cast<StackchanRgbLed*>(arg)->Loop();
}

void StackchanRgbLed::Loop() {
    const TickType_t period = pdMS_TO_TICKS(33);  // ~30 fps
    TickType_t last_wake = xTaskGetTickCount();
    const uint32_t t0 = esp_timer_get_time() / 1000;

    while (true) {
        vTaskDelayUntil(&last_wake, period);
        const uint32_t t = (esp_timer_get_time() / 1000) - t0;
        switch (_state.load()) {
            case DeviceState::kIdle:      RenderIdle(t); break;
            case DeviceState::kListening: RenderListening(t); break;
            case DeviceState::kSpeaking:  RenderSpeaking(t); break;
            case DeviceState::kError:     RenderError(t); break;
            default:                      RenderBoot(t); break;
        }
        _expander.refreshLeds();
    }
}

// ---- Render impls ----
void StackchanRgbLed::RenderBoot(uint32_t t) {
    // Single white pixel sweeps the strip
    SetAll(0, 0, 0);
    const int idx = (t / 60) % LED_COUNT;
    _expander.setLedColor(idx, 80, 80, 80);
}

void StackchanRgbLed::RenderIdle(uint32_t t) {
    // Slow cyan breathe — 2 s period
    const float phase = (t % 2000) / 2000.0f * 2.0f * 3.14159f;
    const float s = (sinf(phase) + 1.0f) * 0.4f;  // 0..0.8
    SetAllScaled(0, 180, 200, s);
}

void StackchanRgbLed::RenderListening(uint32_t t) {
    // Green gradient fill, sweeps left to right then holds
    const int filled = (t / 80) % (LED_COUNT * 2);
    const int n = (filled > LED_COUNT) ? LED_COUNT : filled;
    SetAll(0, 0, 0);
    for (int i = 0; i < n; ++i) {
        _expander.setLedColor(i, 0, 200, 60);
    }
}

void StackchanRgbLed::RenderSpeaking(uint32_t t) {
    // Warm amber pulse — faster
    const float phase = (t % 800) / 800.0f * 2.0f * 3.14159f;
    const float s = (sinf(phase) + 1.0f) * 0.45f + 0.1f;
    SetAllScaled(255, 140, 30, s);
}

void StackchanRgbLed::RenderError(uint32_t t) {
    // Three rapid red blinks then off until state changes
    const uint32_t cycle = t % 1500;
    const bool on = (cycle < 150) || (cycle >= 300 && cycle < 450) || (cycle >= 600 && cycle < 750);
    SetAllScaled(255, 0, 0, on ? 1.0f : 0.0f);
}

}  // namespace stackchan
```

Same `DeviceState::k*` substitution caveat as Task 6 Step 2.

- [ ] **Step 3: Instantiate in board**

Edit `main/boards/m5stack-stackchan/m5stack_stackchan.cc`:

Add include:

```cpp
#include "stackchan_rgb_led.h"
```

Add private member:

```cpp
stackchan::StackchanRgbLed* led_ = nullptr;
```

Add `InitializeRgbLed()`:

```cpp
void InitializeRgbLed() {
    led_ = new stackchan::StackchanRgbLed(*py32_);
    led_->Start();
}
```

Call it in the constructor right after `InitializeMotion()`:

```cpp
InitializeMotion();
InitializeRgbLed();    // <-- new
```

If you implemented state observation via polling in `StackchanMotion::Loop`, do the same in `StackchanRgbLed::Loop`. If via callback, register a second callback.

- [ ] **Step 4: Build and flash**

```bash
idf.py build && idf.py -p <port> flash monitor
```

Expected:
- Boot: white sweep on the 12 LEDs
- Idle: slow cyan breathe
- Trigger listening → green gradient fills
- Speaking → amber pulse
- Force error (kill WiFi briefly with a physical block) → red blink ×3

- [ ] **Step 5: Tune brightness for room**

If the LEDs look too bright in a dim demo room, lower the `s` multipliers in the `Render*` functions (e.g., `s * 0.6f`). If too dim, raise. Re-flash and verify.

- [ ] **Step 6: Commit**

```bash
git add main/boards/m5stack-stackchan/stackchan_rgb_led.h
git add main/boards/m5stack-stackchan/stackchan_rgb_led.cc
git add main/boards/m5stack-stackchan/m5stack_stackchan.cc
git commit -m "feat(stackchan): RGB LED state→colour patterns via vendored PY32 driver

Adds StackchanRgbLed: 12 WS2812C state animations rendered at ~30 fps
on a low-priority task on core 1. Uses the vendored
PY32IOExpander_Class for I2C-mediated LED writes (the PY32L020 handles
WS2812 timing internally).

Pattern map:
- boot: white sweep
- idle: slow cyan breathe
- listening: green gradient fill
- speaking: warm amber pulse
- error: red blink x3"
```

---

## Task 8: Step 2d — EmoteDisplay swap + FT6336U touch wiring

Switch the StackchanBoard from the `SpiLcdDisplay` inherited from m5stack-core-s3 to the framework's `EmoteDisplay`, and keep the FT6336U short-press → `Application::ToggleChatState` behaviour.

**Files:**
- Modify: `main/boards/m5stack-stackchan/m5stack_stackchan.cc` — replace `SpiLcdDisplay` with `EmoteDisplay`
- Modify: `main/boards/m5stack-stackchan/sdkconfig.defaults` — enable Emote flags

- [ ] **Step 1: Enable Emote build flags**

Edit `main/boards/m5stack-stackchan/sdkconfig.defaults` and append:

```
CONFIG_USE_EMOTE_MESSAGE_STYLE=y
CONFIG_FLASH_EXPRESSION_ASSETS=y
```

If the file does not exist yet, copy from m5stack-core-s3 and add these lines.

- [ ] **Step 2: Replace SpiLcdDisplay with EmoteDisplay in the board class**

Locate `InitializeIli9342Display` in `main/boards/m5stack-stackchan/m5stack_stackchan.cc`. The current last lines construct an `SpiLcdDisplay`. Replace those lines with `EmoteDisplay` construction.

Look at how another board (`sensecap-watcher` or any other `*emote*` board) constructs `EmoteDisplay`:

```bash
grep -rln "new emote::EmoteDisplay\|new EmoteDisplay" main/boards/ | head -5
```

Open one of those examples and copy the construction pattern. It will be roughly:

```cpp
#include "display/emote_display.h"
// ...

void InitializeIli9342Display() {
    // ... existing panel + panel_io setup unchanged ...

    // OLD: display_ = new SpiLcdDisplay(...);
    // NEW:
    display_ = new emote::EmoteDisplay(panel, panel_io, DISPLAY_WIDTH, DISPLAY_HEIGHT);
}
```

Also update the `display_` member type from `LcdDisplay*` to `emote::EmoteDisplay*` (or just `Display*` if the framework prefers the base type).

- [ ] **Step 3: Verify the existing touch wiring still drives state changes**

The inherited `PollTouchpad` in `m5stack_stackchan.cc` already calls `Application::GetInstance().ToggleChatState()`. No change needed unless you want to also call `motion_->OnStateChange(...)` / `led_->OnStateChange(...)` explicitly here as belt-and-braces — but the Application's state-changed event should fire and propagate to motion + LED via the observation mechanism set up in Tasks 6 and 7.

- [ ] **Step 4: Build and flash**

```bash
idf.py fullclean   # required after sdkconfig.defaults change
idf.py build && idf.py -p <port> flash monitor
```

Expected on boot: Emote idle face (default emoji) appears on the LCD instead of the generic message log. Short-press the LCD: face changes to listening expression, LED gradient fills green, head tilts forward.

- [ ] **Step 5: Verify all three feedback channels react in sync**

Conduct a full conversation. Watch for sync between:
- LCD expression (handled by framework)
- LED colour (from Task 7)
- Servo motion (from Task 6)

All three should transition together when state changes. If LED or motion lag, that means the observation mechanism in Tasks 6/7 isn't getting state changes fast enough — investigate the polling interval or callback registration.

- [ ] **Step 6: Commit**

```bash
git add main/boards/m5stack-stackchan/m5stack_stackchan.cc
git add main/boards/m5stack-stackchan/sdkconfig.defaults
git commit -m "feat(stackchan): switch display to EmoteDisplay; verify touch -> state

Replaces SpiLcdDisplay (inherited from m5stack-core-s3) with the
framework's emote::EmoteDisplay so the LCD shows facial expressions
that track device state. Enables CONFIG_USE_EMOTE_MESSAGE_STYLE and
CONFIG_FLASH_EXPRESSION_ASSETS in the board sdkconfig.defaults.

FT6336U short-press wiring inherited from m5stack-core-s3 is
unchanged; the Application's state-changed event drives all three
feedback channels (LCD emote, LED colour, servo motion) in unison."
```

---

## Task 9: Step 2e — End-to-end smoke test

Run a structured manual test that exercises every state transition. Capture screen/audio observations for the demo rehearsal.

**Files:** none (testing only)

- [ ] **Step 1: Cold-boot sequence**

Power-cycle Stack-chan. From cold boot:

- [ ] Boot animation: LED white sweep visible
- [ ] LCD shows idle face within 5 s
- [ ] Head settles to centre position
- [ ] Hotspot SSID appears (if no saved WiFi) OR `STA_CONNECTED` reached (if WiFi cached)

- [ ] **Step 2: Conversation cycle (5 turns minimum)**

Trigger via LCD touch, hold a 5-turn conversation with the Agent. For each turn:

- [ ] Touch → idle→listening transition fires within 200 ms (visible on LED + LCD + head)
- [ ] Speaking your prompt → no echo into ASR (verify by listening to the Agent's reply: it should respond to your words, not to its own previous output)
- [ ] Agent reply → speaking state visible (amber LED + head bob + speaking face)
- [ ] Reply ends → idle state visible (cyan breathe + centre head + idle face)

- [ ] **Step 3: Resilience checks**

- [ ] Force WiFi disconnect: physically move Stack-chan away from the router (or briefly block the antenna) → error state should fire within ~10 s (red blink + shake head + error face). Restoration: move back → recovery to idle within ~15 s
- [ ] Mid-conversation interruption: speak again while the Agent is mid-reply → Agent should pause/end its turn and listen
- [ ] Long-press touch: should NOT trigger chat (the existing `TOUCH_THRESHOLD_MS = 500` filter inherited from m5stack-core-s3 — verify the threshold still applies)

- [ ] **Step 4: Commit a "smoke test passed" tag for the demo rehearsal baseline**

If everything passed:

```bash
git tag -a smoke-test-passed-2026-05-XX -m "Stack-chan smoke test passed on hardware

All Range B feedback channels (LCD emote, LED, servo motion) sync on
device state changes. 5-turn conversation completed cleanly. AEC
adequate at normal demo volume. Resilience checks (WiFi drop,
interruption, long-press filter) pass.

Tagged for demo rehearsal baseline."
```

Replace `XX` with today's date.

If something failed, do not tag — return to the relevant Task (6, 7, or 8) and iterate. Re-run Task 9 from scratch after fixes.

---

## Task 10: Step 3 — Polish + demo rehearsal

Final tuning before the event. Each item is independent — pick what matters for your demo room.

**Files:**
- Possibly modify: motion timing/amplitude in `stackchan_motion.cc`
- Possibly modify: LED brightness scaling in `stackchan_rgb_led.cc`
- Possibly modify: ES7210 channel mask in `cores3_audio_codec.cc` (only if AEC is poor)

- [x] **Step 1: Audio gain pass (mic 36 dB / output 90, applied 2026-05-14)**

Initial Task 3 voice validation worked but pickup distance and output
loudness were both too low — the demo required shouting at the device
and holding it near the ear. Investigated in commit `00fc720`:

- ES7210 channel-1 mic gain bumped 30 → **36 dB** in
  `CoreS3AudioCodec` ctor. Takes effect immediately (no NVS).
- Class-default `output_volume_` bumped 70 → **90** (0..100 scale).
  AudioCodec base reads NVS `audio/output_volume` first; on a fresh
  device or after `erase-flash` the new default takes effect, on a
  previously-provisioned device the stored value still wins. Confirmed
  on hardware: device was unprovisioned for this key, so new default
  is live.
- Added diagnostic `ESP_LOGI` lines in `EnableInput` / `EnableOutput`
  so applied values appear in the monitor at session start.

**Remaining audio knobs** (not currently pulled; demo-tunable if
needed):

- `output_volume_` 90 → 95 or 100. Roughly +3 to +6 dB at the DAC
  digital side. Risk shifts from algorithm-cancellable linear echo
  (which the hardware AEC + software_ref(common) AEC handle well) to
  **non-linear chassis-resonance echo** that AEC cannot cover at high
  SPL. Listen for "agent interrupts itself mid-reply" as the symptom
  that the line has been crossed.
- `aw88298_cfg.hw_gain.pa_gain` declared at 1 dB. The struct documents
  this as "PA amplify coefficient in decibel unit" and the codec
  driver does `volume -= hw_gain` when computing the DAC register
  (see `managed_components/.../aw88298.c:187`). Setting it lower
  could squeeze a bit more loudness out of the same digital target,
  but the value should match the AW88298's real PA gain on Stack-chan
  hardware. **Don't touch without measurement** — wrong value
  produces clipping or under-driven output that's worse than the
  baseline.
- `aw88298_cfg.hw_gain.pa_voltage` / `codec_dac_voltage` are
  declarations of supply voltages used to compute MAX_GAIN
  (`20 * log(Vpa / Vdac)`); only change if the schematic disagrees
  with current 5.0 / 3.3 V values.
- If AEC starts breaking after raising `output_volume_` past 95,
  try reducing back rather than further tuning AEC -- chassis
  coupling is a hardware limit, not an algorithm gap.

ES7210 mic channel mask (originally mooted as Step 1) was settled in
the Task 3 fork: `mic_selected = ES7210_SEL_MIC1` proved to be the
only channel carrying real signal on Stack-chan; the original
`MIC1 | MIC2 | MIC3` mask added silent slots that the framework
mistook for the real mic. See `cores3_audio_codec.cc:67-75` comment.

- [ ] **Step 2: Motion timing tuning**

Run a conversation and watch the head. If motion feels too jerky, slow it (`vTaskDelay(pdMS_TO_TICKS(180))` → `pdMS_TO_TICKS(280)` in `TickError`, etc.). If too sluggish, reduce. Adjust amplitudes to fit the room — large motions look good on camera, subtle motions look good in person.

- [x] **Step 3: ~~LED root-cause — batch-write + dirty-check~~ (done in Task 7 stability work)**

LED I2C contention root-cause was resolved during Task 7 rather than
waiting for Task 10. See commits:

  - `eb32efc refactor(stackchan): RGB LED batch-write + dirty-check + transition settle`
  - `b267d1c feat(stackchan): graceful FT6336 reads to survive shared-I2C contention`

The Task 7 build ended up shipping:
  - `setLedData` batch-write (12× `setLedColor` → 1 I2C tx)
  - Dirty-check via cached `last_buf_` (static frames cost 0 I2C)
  - 800 ms commit-suppression after every device-state transition
  - Ft6336 detached from framework `I2cDevice` and treats
    `ESP_ERR_TIMEOUT` as "skip this poll" instead of `abort()`

`kTickPeriod` is still 100 ms (10 fps). Returning it to 33 ms (30 fps)
is still a viable polish here if visual smoothness matters more than
the contention margin against very long sessions.

- [ ] **Step 3b: LED + touch interaction polish**

  - **Brightness for ambient room**: adjust the `* 0.4f`, `* 0.45f`,
    `* 0.5f` multipliers in `Render*` functions, or expose a single
    `kBrightness` constant at the top of `stackchan_rgb_led.cc`.
  - **Listening vs Speaking differentiation** is **blocked on Q#9**.
    Investigated 2026-05-14: `kDeviceStateSpeaking` is dead code in
    the Agora ConvoAI framework path (no `SetDeviceState` call sites
    in `main/`). `RenderSpeaking`, `TickSpeaking`, and the Speaking
    arm of `OnDeviceStateChanged` are unreachable on this hardware.
    Reopen once Q#9 has a framework-level fix path; until then,
    don't bother tuning Speaking visuals -- they will never display.
  - **PollTouchpad: single-tap → double-tap to prevent mis-touch**.
    Current `PollTouchpad()` toggles chat state on any short tap,
    which is easy to mis-trigger. Add a tap-counting state machine:
    record short-tap release time; if a second short-tap arrives
    within ~400 ms, fire `ToggleChatState()`; otherwise drop. ~10 LOC
    addition in `PollTouchpad`. Inherits FT6336 graceful-read robustness
    automatically.
  - **FT6336 INT-pin event-driven path (optional)**. The chip has an
    `INT` output that asserts when a touch event occurs; with this
    wired we can stop polling at 20 ms and only read the touch
    registers on the interrupt. Cuts steady-state I2C touch traffic
    to ~0 and removes the last remaining touch-side contention
    source. Requires locating the GPIO that M5Stack wired the INT
    line to (M5Stack docs or Stack-chan schematic).

- [ ] **Step 3c: LCD emote state mapping**

The framework's `Application::OnDeviceStateChanged` (`main/application.cc`
~line 888) hard-codes `SetEmotion("neutral")` for every non-error state,
relying on the **Agent** to push richer emotions via `display_emotion`
datastream actions. We deliberately use the "No datastream" Sentino
agent to dodge Spec Q#11, so the face stays neutral throughout idle
and listening. Three options to break this tie, pick whichever fits
the demo budget:

  1. **Accept as-is** (current state). LED + servo carry the
     state-differentiation load.
  2. **A/B with the "Agent emotion" Sentino agent** (already in the
     dropdown). Validate Q#11 still triggers on that one before
     committing; if it does, this path is closed without an upstream
     framework fix.
  3. **Board-local state→emotion override**. Subscribe to state
     changes in the board and call `display_->SetEmotion(...)`
     after the framework's neutral assignment. Need to grep
     `main/display/expression_emote.h` for the available emotion
     strings first. Cleanest long-term path -- doesn't depend on
     Agent behaviour, and will carry over when stage-2 vector-graphics
     display replaces `EmoteDisplay`.

- [ ] **Step 4: Conversation persona tuning**

In your Sentino studio agent settings, refine the system prompt for demo-appropriate persona (e.g., "friendly desktop robot, replies in short sentences, never longer than 2 turns of thought aloud"). Trial 3 conversations; iterate until persona feels right.

- [ ] **Step 4b: Touch-to-wake-from-dim**

When the device sits idle for 60 s, `PowerSaveTimer::OnEnterSleepMode`
dims the LCD to brightness 10. Expected UX: tap the screen → backlight
restores. Observed: tapping during the dimmed window does **not** wake
the screen — it stays at brightness 10 even after `PollTouchpad` fires
`Application::ToggleChatState()`.

Root cause hypothesis: `PollTouchpad` doesn't directly call
`power_save_timer_->WakeUp()`, so `OnExitSleepMode` never fires.
Framework `SetPowerSaveLevel` wakes the timer only on certain
power-level transitions, and entering listening from a dim-idle state
may not cross the threshold the framework cares about.

Minimal fix: at the **top** of `PollTouchpad` (before the
short-press / long-press decision), call
`power_save_timer_->WakeUp()` unconditionally on any detected touch
event. Wakes the dim regardless of what `ToggleChatState` does next.
~3 LOC.

Note: the 300 s `OnShutdownRequest` path calls `pmic_->PowerOff()` —
once that fires, the device is genuinely off and only the physical
side-button can power it back on. That's expected behaviour; the
fix above only addresses the 60 s ≤ idle < 300 s dim window.

- [ ] **Step 5: Battery + recovery checks**

- [ ] Run on battery for 30 minutes — should NOT brown out or restart
- [ ] LED should breathe red as a warning when AXP2101 reports < 15%
- [ ] Confirm reboot from low-battery shutdown by plugging in USB-C — should boot to idle and re-connect to last WiFi automatically

- [ ] **Step 6: toD capability matrix doc**

Write `docs/stackchan-capability-matrix.md` — a developer-facing
matrix that **clearly separates** what Stack-chan brings to the table
vs. what this project newly added or rewrote. The path-selection
rationale doc has a "borrow vs ignore" table but it's an
engineering-decision view, not a capability view, and it doesn't list
what we wrote ourselves.

Columns:

| Capability | Source | Implementation |
|---|---|---|
| Capability surface (user-perceived) | Stack-chan hardware / Stack-chan firmware / M5Stack vendored MIT / **this project new** | File path + 1-line note |

Rows should cover at minimum: dual-mic + hardware AEC (Stack-chan
hardware + reused CoreS3 codec path); 12 RGB LEDs (Stack-chan hardware,
PY32 driver vendored MIT, **state machine new**); X/Y servo motion
(Stack-chan hardware, Feetech protocol **MIT clean-room re-written**
because upstream is GPL v3, motion sequencer **new**); Agora RTC link
(**all new**); Sentino conversation (**all new**); FT6336 touch
(Stack-chan hardware, framework provides I2cDevice, **graceful read
path written here**); EmoteDisplay face (framework provides);
PowerSaveTimer (framework provides, base-board reuses).

This grew out of the running borrow-vs-new log we kept in the handoff
across Tasks 7-9 (see the latest `docs/superpowers/specs/YYYY-MM-DD-session-handoff.md`).
Treat that log as the raw source -- rewrite into matrix form here.

Keep this in mind across Tasks 8 & 9 as well: when you do something
that's a clear "borrow" or "new", append a line to the running log in
the handoff so this final pass is just a re-format.

- [ ] **Step 7: Final commit + tag**

```bash
git add -A
git commit -m "polish(stackchan): demo rehearsal tuning

- AEC: mic mask <final value>
- Motion: timing/amplitude tuned for <room>
- LED: brightness scaled for <ambient>
- Persona: refined system prompt in Sentino studio"

git tag -a demo-ready-2026-05-XX -m "Stack-chan Agora demo ready for event"
```

---

## Spec coverage map

| Spec section | Implemented by |
| --- | --- |
| Goal — voice + LCD + LED + servo | Tasks 2 (audio), 7 (LED), 6 (servo), 8 (LCD) |
| Hardware mapping | Task 3 (config.h, reuse of CoreS3 codec) |
| Critical fact 1 — audio reuse | Tasks 2, 3 (CoreS3AudioCodec used unchanged) |
| Critical fact 2 — PY32L020 indirection | Tasks 1, 5 (vendoring), 6, 7 (use) |
| Pre-Step-0 recon | Task 1 |
| Step 0 borrowed-shell | Task 2 |
| Step 1 fork | Task 3 |
| Step 2a SCS lib | Task 4 |
| Step 2b motion | Task 6 |
| Step 2c LED | Tasks 5, 7 |
| Step 2d Emote + touch | Task 8 |
| Step 2e smoke | Task 9 |
| Step 3 polish | Task 10 |
| Error handling — WiFi/Agent/Servo failure | Task 6 Step 7, Task 9 Step 3 |
| Testing (manual) | Tasks 2, 6, 7, 8, 9 all end with on-device verification |
| Open Q #6 mic mask | Task 10 Step 1 |
| Open Q #7 touch trigger | Task 8 (FT6336U; Si12T deferred per spec) |
| License compliance | Tasks 4, 5 (LICENSE preserved, SPDX intact, vendor subdir) |
| Upstream-merge discipline | Task 3 (isolated commits for Kconfig + CMakeLists) |

## What this plan does NOT cover

These are spec non-goals; if requested later, write a separate plan:

- Audio-driven mouth-sync (state-machine animation in EmoteDisplay is used instead)
- BluFi BLE provisioning (Hotspot is sufficient)
- OTA, multi-language, factory reset UX
- Camera / video upstream
- IMU, NFC, IR, microSD, Si12T head-touch (deferred)
- Persisted user settings beyond `esp-wifi-connect`'s built-in
