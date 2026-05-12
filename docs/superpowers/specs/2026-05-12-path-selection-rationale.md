# Stack-chan Demo — Path Selection Rationale

- **Date:** 2026-05-12
- **Companion to:** [2026-05-12-stackchan-agora-demo-design.md](2026-05-12-stackchan-agora-demo-design.md)
- **Decision:** Proceed with **α'** (board-level reuse in framework + MIT-vendored drivers from `m5stack/StackChan`)
- **Late amendment (Task 4):** `SCServo_lib` was found to be **GPL v3**, not MIT
  as M5Stack's top-level `firmware/LICENSE` advertises. We do **not** vendor it.
  We re-implement the Feetech SCS protocol from its public spec under MIT in
  `main/boards/m5stack-stackchan/feetech_scs.{h,cc}`. See
  [Late finding: SCServo_lib rejected (GPL v3 contamination)](#late-finding-scservo_lib-rejected-gpl-v3-contamination)
  below for the full record.

## Late finding: SCServo_lib rejected (GPL v3 contamination)

> **This section overrides any inline claim further down that** `SCServo_lib`
> **is "MIT-vendored". It is not. It is GPL v3.** Inline stale claims have
> been marked but left in place for traceability.

### What we found

While starting Task 4 (vendor SCServo_lib) we discovered that
`m5stack/StackChan` at commit `ea96a40` ships a license inconsistency:

| Path inside upstream | License declared | Notes |
| --- | --- | --- |
| `firmware/LICENSE` | **MIT** (M5Stack Technology CO LTD, 2026) | Top-level claim |
| `firmware/main/hal/drivers/PY32IOExpander_Class/` | MIT (SPDX headers in files) | Consistent |
| `firmware/main/hal/drivers/SCServo_lib/LICENSE.txt` | **GPL v3** (FEETECH RC Model Co.,Ltd) | Inconsistent — overrides MIT |

`SCServo_lib/LICENSE.txt` declares GPL v3 explicitly:

```
                    GNU GENERAL PUBLIC LICENSE
                       Version 3, 29 June 2007
 Copyright (c) 2025 FEETECH RC Model Co.,Ltd
```

This means **M5Stack's own factory firmware, as distributed, is effectively
GPL v3** under the GPL v3 "viral" propagation rules — but that is M5Stack's
problem to reconcile with their MIT top-level claim, not ours.

### Why this is a hard block for our project

Our firmware links the **Agora IoT SDK**, which is proprietary and shipped
as binary-only static libs (`librtsa.a`, `libahpl.a`, `libagora-cjson.a`).
GPL v3's section 5 ("Conveying Modified Source Versions") and section 6
("Conveying Non-Source Forms") would force the **entire combined work**
(our firmware + the Agora SDK) to be distributed under GPL v3, including
"the corresponding source" of the proprietary SDK. We cannot satisfy that
obligation — Agora does not release SDK source — so linking GPL v3 code
into this firmware would put us in distribution-license violation the
moment we ship anything.

`docs/upstream-merge-strategy.md` already records the discipline: zero GPL
contamination, period. This finding is the first concrete test of that
discipline.

### Decision

| Option | Verdict |
| --- | --- |
| A. Vendor `SCServo_lib` as-is | **Rejected** — GPL v3 viral contamination |
| B. Re-license M5Stack's copy under MIT | **Impossible** — we are not the copyright holder |
| C. Re-implement the Feetech SCS protocol from public spec under MIT | **Selected** |

Option C is **clean-room safe** because the Feetech SCS / Dynamixel-style
serial protocol is publicly documented (datasheet + Robotis docs) and the
wire format is not copyrightable. Our `feetech_scs.{h,cc}` therefore
carries `SPDX-License-Identifier: MIT` plus an explicit one-line
provenance note: "Implementation from public Feetech SCS protocol spec;
not derived from any GPL source."

Cost: roughly 120 lines of C++17 to cover the four operations we need
(`Ping`, `WritePos`, `ReadPos`, plus checksum / framing). Trivial relative
to the value of keeping the project distributable.

### What changed in this rationale doc as a result

- The "What ends up where" list no longer vendors `SCServo_lib`.
- The "License attribution plan" no longer needs to preserve a GPL header
  inside our tree (because no GPL source lives in our tree).
- The `vendor/m5stack-stackchan-MIT/` tree only contains
  `PY32IOExpander_Class` plus `LICENSE` / `README.md`. The `SCServo_lib`
  subdirectory is **never created**.
- The new `feetech_scs.{h,cc}` lives at the **board top level**, not under
  `vendor/`, because it is original work, not vendored code.

## Why this document exists

This is the explicit decision record for *why* we chose path α' over α, β,
and γ. The path was not obvious from the start — the team initially picked
α, hit a risk (PY32L020 protocol unknown), the user asked "would γ be
better?", which triggered deeper recon, which revealed a third option α'
that strictly dominates the others.

Recording the rationale here so future maintainers (including ourselves)
can answer "why didn't we just fork m5stack/StackChan?" without
re-running the analysis.

## Starting position

Two real artifacts in hand:

1. **`esp32s3-20260523/` (colleague's zip)** — a mature ESP-IDF 5.5.4
   multi-board firmware framework derived from `78/xiaozhi-esp32`,
   carrying Agora IoT SDK + Sentino integration, AEC matrix, Emote display,
   Hotspot provisioning, and ~100 board variants. `esp-vocat` and
   `sensecap-watcher` are validated.
2. **`agent-with-cardputer-adv`** — a smaller single-board Cardputer demo
   from another colleague, using Agora RTSA-Lite directly.

Goal: build a Stack-chan (M5Stack CoreS3 + base) Agora ConvoAI demo at
**Range B** — event-grade ("talks + head moves + LEDs respond").

## Candidate paths

### α — board-level reuse in the existing framework

Add `main/boards/m5stack-stackchan/` to the colleague's framework. Write
our own drivers for PY32L020 / SCS0009 from the M5Stack docs and (if needed)
reverse-engineering the factory firmware.

- **Pros:** maximises infrastructure reuse (AEC, Sentino, Emote,
  Application, Hotspot are all already done); board addition follows the
  framework's conventions; isolates Stack-chan-specific code in a single
  new directory; trivial to migrate to upstream later.
- **Cons:** requires writing — and possibly reverse-engineering —
  PY32L020 I2C and SCS0009 protocol drivers from scratch.
- **Effort:** ~9 days (with 30% buffer)
- **Largest risk:** PY32L020 protocol undocumented; reverse engineering
  could fail.

### β — fork `78/xiaozhi-esp32` upstream

Take xiaozhi-esp32 directly, add a Stack-chan board, replace the
WebSocket/MQTT protocol layer with Agora.

- **Pros:** hypothetical — assumed before we knew the colleague's
  framework was already a xiaozhi-esp32 fork.
- **Cons:** the colleague's framework had already done the
  WebSocket-to-Agora protocol swap; β duplicates that work.
- **Eliminated early** in favour of α.

### γ — code-block-level reuse (fork `m5stack/StackChan`)

Fork the M5Stack StackChan factory firmware repo, keep all peripheral
drivers and behaviour intact, and graft the Agora protocol layer +
Sentino session creation in place of the existing AI agent path.

- **Pros:** harvests all of M5Stack's Stack-chan-specific peripheral code
  in place (PY32L020 + SCS0009 + Si12T + IMU + ESP-NOW remote + LCD
  avatar).
- **Cons:** requires grafting two repos' business layers — the
  colleague's `Application` state machine + Agora bridge has to be
  forced into M5Stack's `mooncake`-based application framework. Coupling
  is deep, the boundary is not clean, and the result is a hybrid that
  neither upstream wants to take.
- **Effort:** ~8.5 days, but with high integration risk.

### α' — α + MIT-vendored drivers from `m5stack/StackChan`

After the user asked "is γ better?" we shallow-cloned `m5stack/StackChan`
and discovered:

1. `firmware/` is **ESP-IDF v5.5.4** native (same stack as our framework)
2. It is a `78/xiaozhi-esp32 v2.2.4` fork with a **273-line patch only**
3. PY32L020 driver lives at
   `firmware/main/hal/drivers/PY32IOExpander_Class/` as a clean ESP-IDF
   C++ class with the API we need
   (`setLedColor(idx, r, g, b)`, `refreshLeds()`, `digitalWrite`, etc.)
4. SCS0009 driver lives at `firmware/main/hal/drivers/SCServo_lib/`
   — **but later found GPL v3, see [Late finding](#late-finding-scservo_lib-rejected-gpl-v3-contamination)
   at the top of this doc**
5. ~~Everything under `firmware/` is **MIT-licensed**~~ — claimed by
   `firmware/LICENSE`, but `SCServo_lib/LICENSE.txt` inside contradicts
   it with GPL v3 (Feetech). `PY32IOExpander_Class` is MIT and remains
   vendorable.

α' = α path unchanged, but Step 2a / 2c switch from "write own driver"
to "vendor M5Stack's MIT driver, preserve the copyright header, adapt
the logger to ESP_LOG." The largest risk in α (reverse engineering)
disappears.

## Comparison

| Dimension | α | γ | **α'** |
| --- | --- | --- | --- |
| Effort (with buffer) | ~9 days | ~8.5 days | **~6 days** |
| Largest risk | PY32L020 protocol unknown | grafting two business layers | (none material) |
| Infrastructure reuse | colleague's framework | M5Stack's repo | colleague's framework |
| Hardware-driver reuse | none | from M5Stack | **from M5Stack (MIT vendored)** |
| Module boundary | clean | tangled | clean |
| Upstream-merge cost | trivial | complex | trivial |
| Project base | colleague's zip | M5Stack's repo | colleague's zip |

α' strictly dominates both α (~3 days saved + risk eliminated) and γ
(same driver benefit without business-layer grafting).

## What ends up where

**Kept from the colleague's zip (~99% of the project):**

- `main/application.cc` device state machine
- `main/agora/` Agora + Sentino bridge
- `main/audio/` AEC matrix + codecs + audio service
- `main/display/emote_display.{h,cc}` + `expression_emote/`
- `main/boards/common/wifi_board.{h,cc}`
- `main/boards/m5stack-core-s3/` (borrowed-shell start + fork source)
- `main/Kconfig.projbuild` / `main/CMakeLists.txt` (single-line additions)
- `components/agora_iot_sdk/`
- `components/78__esp-wifi-connect/` (Hotspot SoftAP)
- Partition tables, `sdkconfig.defaults`, board adaptation docs

**Vendored from `m5stack/StackChan` (under `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/`):**

- `PY32IOExpander_Class.{hpp,cpp}` — LED + GPIO + ADC + PWM via I2C (MIT)
- `LICENSE` (M5Stack's MIT) preserved verbatim
- ~~`SCServo_lib/`~~ — **NOT vendored**, GPL v3, see [Late finding](#late-finding-scservo_lib-rejected-gpl-v3-contamination)

**Written by us (under `main/boards/m5stack-stackchan/`):**

- `config.h` — pin assignments, ES7210 channel mask, UART config
- `feetech_scs.{h,cc}` — MIT clean-room re-implementation of Feetech SCS
  protocol; replaces the GPL v3 `SCServo_lib` we cannot vendor
- `m5stack_stackchan.cc` — `StackchanBoard` class
- `stackchan_motion.{h,cc}` — non-blocking motion sequences (uses
  `feetech_scs.h`)
- `stackchan_rgb_led.{h,cc}` — state→colour mapping, calls vendored
  `PY32IOExpander_Class`
- `sdkconfig.defaults` — board-level Kconfig

## License attribution plan

M5Stack's MIT license requires the copyright and permission notice to be
preserved in copies or substantial portions. Compliance:

1. Vendored source lives under `main/boards/m5stack-stackchan/vendor/m5stack-stackchan-MIT/`
2. M5Stack's `LICENSE` file is placed in that subdirectory verbatim
3. SPDX headers in each source file are preserved untouched
4. `main/boards/m5stack-stackchan/README.md` cites the upstream URL

No code modification erases or moves the copyright header. Logger
adaptation (M5Stack's `mclog` → ESP_LOG) is the only mechanical change.

## What we borrow vs ignore from m5stack/StackChan's business layer

The factory firmware at `m5stack/StackChan` contains much more than
the two drivers we vendor — `firmware/main/apps/` and
`firmware/main/stackchan/` together implement avatar animations,
motion choreography, ESP-NOW remote, EzData cloud, an in-device app
launcher, and so on. Most of this is **out of scope for Range B** but
the decision deserves recording so future maintainers do not redo the
analysis:

| Module | Status | Reasoning |
| --- | --- | --- |
| `main/hal/drivers/PY32IOExpander_Class/` | **Vendored** | Hardware driver, MIT, clean ESP-IDF C++ |
| `main/hal/drivers/SCServo_lib/` | **Rejected (GPL v3)** | Re-implemented as own MIT driver `feetech_scs.{h,cc}`. See [Late finding](#late-finding-scservo_lib-rejected-gpl-v3-contamination). |
| `main/stackchan/avatar/` | **Future borrow candidate** | Frame data + cat-face artwork that defines the "Stack-chan look". If we later want to replicate the canonical Stack-chan visual instead of the framework's emoji set, we vendor the asset files. |
| `main/stackchan/motion/` | **Future borrow candidate** | Named motion sequences (nod / shake / look-left / look-right) and interpolation curves. More elegant than our `sin()` sway. Could be vendored as pure data + a small interpreter. |
| `main/stackchan/animation/` | **Possible borrow** | Easing functions. Small dependency, big visual improvement. |
| `main/stackchan/modifiers/` | **Do not borrow** | Couples to mooncake / smooth_ui_toolkit; cost-prohibitive to extract. |
| `main/apps/app_ai_agent` | **Do not borrow** | Implements the xiaozhi WebSocket protocol. Has nothing to do with our Agora link. |
| `main/apps/app_avatar` | **Do not borrow** | Whole-app framework on top of mooncake — extracting it means rebuilding the application layer. |
| `main/apps/app_launcher` / `app_setup` | **Do not borrow** | Desktop menu and settings UI; we use our own captive-portal provisioning. |
| `main/apps/app_dance` | **Do not borrow** | Choreographed dance app, but the underlying motion scripts are reachable via `main/stackchan/motion/` instead. |
| `main/apps/app_espnow_ctrl` | **Do not borrow** | ESP-NOW remote control, far beyond Range B. |
| `main/apps/app_ezdata` | **Do not borrow** | M5Stack cloud service, conflicts with Sentino. |

**Bottom line:**

- **Range B (current demo):** nothing more from `m5stack/StackChan`.
  EmoteDisplay + our simple `sin()` motion + state-mapped LEDs are
  already the "speaks + moves + lights up" goal.
- **Range C (future "looks like the real Stack-chan"):** vendor the
  asset data from `main/stackchan/avatar/` and `main/stackchan/motion/`
  as a new subdirectory under `vendor/m5stack-stackchan-MIT/`. Avoid
  the `main/apps/` business layer entirely — that path leads to
  re-grafting mooncake into our framework, which is exactly the γ
  failure mode we rejected.

## Effect on the upstream-merge strategy

See [docs/upstream-merge-strategy.md](../../upstream-merge-strategy.md).
The `vendor/m5stack-stackchan-MIT/` subdirectory migrates like any other
new file in `main/boards/m5stack-stackchan/` — `cp -R` and commit. No
special handling. When the eventual PR goes upstream, reviewers will see
the SPDX headers and an attribution README and should accept it under
MIT compatibility.

## Decision chronology (2026-05-12)

| Time | Event |
| --- | --- |
| ~11:00 | Initial brainstorm; user picks scope B, reuse strategy α |
| ~11:30 | Spec drafted at [2026-05-12-stackchan-agora-demo-design.md](2026-05-12-stackchan-agora-demo-design.md) |
| ~11:50 | User provides M5Stack hardware-docs URL; PY32L020 risk surfaces |
| ~12:00 | User asks "would γ be better?" — triggers deeper recon |
| ~12:05 | Clone `m5stack/StackChan`; find ESP-IDF + xiaozhi fork + MIT drivers |
| ~12:10 | Decide α' |
| ~12:15 | This document committed |
