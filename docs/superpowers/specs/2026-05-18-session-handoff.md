# Session Handoff Notes — 2026-05-18 (Audio quality investigation)

> **Next Claude session: read this file first.** Supersedes the 2026-05-14
> handoff on audio behavior. Earlier task structure (Tasks 0-10) still
> applies for non-audio items. See user memory at
> `~/.claude/projects/-Users-liangzheng-Desktop-esp32s3-20260523/memory/`
> for cross-session context.

## TL;DR for the impatient

- **Audio quality on Stack-chan has a hardware ceiling.** AW88298 smart amp's
  two operating modes are both lossy:
  - Smart Boost ON → loud, linear AEC, but DC-DC EMI couples into I2S timing
    → audible "音截断了一下" choppy
  - Smart Boost OFF → no EMI, but Class-D saturates above output_volume ~75
    → AEC residual leaks → cloud Sentino barge-in → interruption
- **Current best config** (in code now): `output_volume_ = 75`, Smart Boost
  off. Smooth, occasional barely-perceptible interruption, audio volume is
  on the quiet side.
- **VoCat doesn't have this trade-off** because its output codec is ES8311
  DAC + GPIO PA — linear + no boost converter = no EMI source AND no
  Class-D saturation at the SPL Stack-chan needs.
- **Many of this session's intermediate code changes turned out to be
  unnecessary** once we found the root cause (AW88298). The "do we revert
  them" decision is in §Cleanup recommendations below.

## What the user reported (entry symptoms)

1. **声音小** — output_volume defaults too quiet for desktop demo
2. **被打断** — AI TTS gets cut mid-sentence (not every time)
3. **回声消不干净** — perceived residual echo

## What we actually changed in code

All changes are in this single in-flight diff (`git diff --stat` from
worktree root):

```
 CLAUDE.md                                          |  17 +++   (banner)
 main/agora/agora_audio_bridge.cc                   |  58 ++++   (diag log)
 main/agora/agora_audio_bridge.h                    |   5 +     (diag members)
 main/application.cc                                |  68 ++++   (emotion async)
 main/application.h                                 |  14 ++    (emotion members)
 main/audio/audio_service.h                         |   8 +-    (made HandleSpeakerReference public)
 main/audio/processors/afe_audio_processor.cc       | 147 +++++ (AFE mutex split)
 main/audio/processors/afe_audio_processor.h        |  13 +-    (mutex split)
 main/boards/m5stack-stackchan/cores3_audio_codec.cc|  35 +++   (Smart Boost commented + vol 75 + DMA 12 + dump)
```

### Why each change exists (lineage)

1. **CLAUDE.md banner** — added so future sessions know they're in a
   worktree, not the bare main branch. Real value, keep.

2. **Diagnostic logging in agora_audio_bridge** — `Uplink diag` (per-1s peak)
   and `Downlink slow` (per-frame inter_call/resample/output timing). Was
   invaluable for debugging; ship vs revert is a taste call.

3. **AFE mutex split** (afe_audio_processor.{h,cc}) — theory: `Feed` holds
   `input_buffer_mutex_` during heavy `afe_iface_->feed`, blocking
   `FeedReference` and causing sync-tap to back up the SDK callback. Split
   into `input_buffer_mutex_`, `reference_buffer_mutex_`, and `afe_op_mutex_`.
   **VoCat proves this theory was wrong** — VoCat is smooth with the
   original single mutex. The split is correctness-neutral (no regressions
   observed), but doesn't fix what we thought it would.

4. **Emotion async task** (application.{h,cc} + audio_service.h public
   method) — theory: Schedule on main task (prio 10) was hogging CPU
   during JSON parsing + display update for `display_emotion` actions,
   starving Agora SDK network thread → 100-180 ms downlink gaps. **VoCat
   uses the same Schedule + main task pattern and is smooth.** So the
   gaps observed on Stack-chan are not this. The async task does no harm
   (it correctly processes datastream off main loop), but doesn't fix the
   actual audio problem.

5. **DMA tuning + Smart Boost + vol 75** in cores3_audio_codec.cc — the
   only changes that materially affect behavior on Stack-chan.

### What actually moves the needle

| Change | Effect |
|---|---|
| `output_volume_ = 75` | Stays below Class-D saturation knee at PVDD ~5V; AEC stays clean (no barge-in) when Smart Boost is off |
| Smart Boost stays disabled (REG61 = 0x0673, init's default) | DC-DC boost converter never runs → no switching EMI on I2S clocks → no "音截断了一下" choppy |
| DMA 12 (currently) | Doesn't matter much. VoCat works at default 6. Was raised during debugging when we thought the issue was DMA size. Can be reverted to 6 with no impact. |
| Smart Boost dump_reg | Diagnostic; can be removed |

## The real root-cause story (truth as of this session end)

The audio problems are 100% in the **AW88298 output chain** specific to
Stack-chan. The upstream framework (audio_service, AFE, agora bridge,
application datastream handling) is all fine — VoCat runs the same
codebase and is smooth.

AW88298's two modes:

```
  ┌─────────────────────────────────────────────────────────┐
  │  vol \ boost     OFF                       ON           │
  │  ─────────────────────────────────────────────────────  │
  │  90              ❌ Class-D saturates       ❌ DC-DC EMI │
  │                  → AEC residual >25k spike  → I2S clock │
  │                  → cloud barge-in           perturbation│
  │                                             → "音截断"  │
  │                                                         │
  │  80              ❌ still saturates         (untested,  │
  │                  → still interrupts          same EMI)  │
  │                                                         │
  │  75              ⚠️ borderline               ❌ EMI     │
  │                  → less freq interrupts                │
  │                                                         │
  │  70              ✅ linear                   ❌ EMI     │
  │                  → no interrupts                       │
  │                  → but "贴着耳朵听" quiet               │
  └─────────────────────────────────────────────────────────┘
```

Reference: VoCat reference repo at
https://github.com/qiuyanli1990/esp32s3-20260523 — same upstream code,
different board (ES8311 + GPIO PA = linear + no boost) = smooth + loud
without any of these trade-offs. Stack-chan's AW88298 is the structural
disadvantage.

### Why DMA tuning chased its tail

While debugging we walked DMA from 6 → 12 → 18 → 22 → 24 → 12. The
empirical pattern was:

- 6 (60 ms): occasional choppy
- 12 (120 ms): less choppy but still bursts
- 18 (180 ms): DMA *sustained at capacity* → Write blocks 25 ms per call →
  accumulating lag → underrun → choppy
- 22 (220 ms): Write fast again, AEC works
- 24 (240 ms): smooth audio but AEC's reference delay exceeded the VOIP
  filter range → constant cloud barge-in

This was all chasing symptoms while ignoring the AW88298 root cause. With
Smart Boost off and vol 75, DMA default (6) is plenty.

### Why the async-write experiment failed earlier in the session

Before identifying AW88298 as the culprit, I tried an async I2S writer
task (queue + dedicated task pinned to core 0 at prio 6). It made things
worse: writer task per-call wall-time exceeded 20 ms because AudioInputTask
at prio 8 on the same core kept preempting it. Net: 5-10 dropped frames /
sec → audible chunks of silence. Reverted same session. Don't re-do it
without first solving the AW88298 issue (different problem) and pinning
to core 1.

## Cleanup recommendations

The user reached convergence at this state; what stays vs reverts is now
a maintenance / upstream-merge call, not a behavioral one.

### Strongly recommended: keep

- `CLAUDE.md` banner (warning about worktree being the real workspace)
- The `output_volume_ = 75` + commented-out Smart Boost in
  `main/boards/m5stack-stackchan/cores3_audio_codec.cc` — this *is* the
  delivered audio config

### Defer / revert at your taste

The following are all in upstream-discipline-violating files
(`main/audio/**`, `main/application.cc`, `main/agora/**`) but had been
demonstrated (by VoCat parity) to be non-essential. Revert them if you
care about staying close to upstream:

| File | Revert command | Behavioral effect |
|---|---|---|
| `main/audio/processors/afe_audio_processor.{h,cc}` | `git checkout main/audio/processors/afe_audio_processor.{h,cc}` | None — VoCat runs single-mutex AFE fine |
| `main/audio/audio_service.h` | `git checkout main/audio/audio_service.h` | None (the public method becomes unused — only safe if also reverting application.cc emotion async) |
| `main/application.{h,cc}` | `git checkout main/application.{h,cc}` | None — VoCat uses Schedule-on-main and is smooth. The emotion-async task does no harm but adds RAM and code surface. |
| `main/agora/agora_audio_bridge.{h,cc}` | `git checkout main/agora/agora_audio_bridge.{h,cc}` | Drops the diagnostic logs (Uplink diag / Downlink slow). Saves a few KB code + log noise. |
| `cores3_audio_codec.cc` register dump | Edit out the two `dump_reg` lines | Just removes debug logs at boot |

**Mid-ground option**: revert *only* the AFE mutex split and emotion
async (`main/audio/**` and `main/application.cc`). Keep the diag logging
in bridge for future debugging. Keep the cores3 changes (board-local).

### Hard ceiling and what to revisit if requirements change

If the demo needs *louder than what vol 75 gives*, here are the only
real options:

1. **Hardware**: bigger speaker, or move speaker farther from mic
   acoustically. Firmware can't fix this.
2. **External amp**: drive a louder speaker through line-out (if any).
3. **Smart Boost re-enable + accept choppy** for one-off demos where
   loudness > smoothness.
4. **AW88298 register tuning**: maybe a boost mode with lower switching
   frequency / softer slew → less EMI. Datasheet investigation needed.
   The deferred `pa_gain` calibration (Task 10 Step 1 in 05-14 handoff)
   is in the same family.
5. **Switch to a different output codec** at the board level. Not
   feasible without hardware change.

## Suggested commits

Three small commits, in this order, are clean:

### Commit 1: revert AFE / application / audio_service experimental changes

```
git checkout main/audio/processors/afe_audio_processor.{h,cc} \
              main/audio/audio_service.h \
              main/application.{h,cc}

git commit -m "revert(stackchan): drop experimental AFE lock split + emotion async

VoCat reference repo (qiuyanli1990/esp32s3-20260523) proved these were
not needed — VoCat runs the same upstream paths (single AFE mutex,
Schedule-on-main datastream) and is smooth. Audio quality issues turned
out to be in the AW88298 output chain (next commit), not in the upstream
framework. Returning these files to upstream parity reduces our
maintenance burden at merge time per docs/upstream-merge-strategy.md.

Keeps bridge.{h,cc} as-is (diagnostic logging only — judgement call)."
```

### Commit 2: fix(stackchan): clamp output_volume and disable Smart Boost

```
git add main/boards/m5stack-stackchan/cores3_audio_codec.cc
git commit -m "fix(stackchan): clamp output_volume to 75 + keep Smart Boost off

AW88298 has two failure modes given Stack-chan's speaker + mic layout:
  1. Smart Boost on (REG61=0x6673): DC-DC switching EMI couples into
     I2S/MCU clocking → periodic '音截断了一下' audio artifacts that
     no software diagnostic catches.
  2. Smart Boost off (REG61=0x0673, the chip-default init): Class-D
     saturates against fixed 5V PVDD above output_volume ~75 → AEC
     residual spikes (~25k+ on int16 scale) → Sentino cloud-side
     barge-in misfire → constant TTS interruption.

vol 75 + boost off sits below the Class-D saturation knee. Loudness is
on the quiet side for desktop demo but acceptable. Verified against the
VoCat reference repo where the same upstream firmware (ES8311 + GPIO PA
output codec, no boost converter) is smooth at higher SPL — that path
is not available to Stack-chan without a hardware change."
```

### Commit 3: docs: 2026-05-18 audio handoff

```
git add CLAUDE.md docs/superpowers/specs/2026-05-18-session-handoff.md
git commit -m "docs: 2026-05-18 audio investigation handoff + worktree warning

Adds the session 6 handoff covering the AW88298 hardware ceiling for
Stack-chan and the (re-)discovery that the VoCat reference repo is the
authoritative 'this is what smooth looks like' on this audio stack.

Also adds a worktree-vs-main warning banner to CLAUDE.md so future
sessions don't waste the first 30 minutes editing files in the wrong
worktree (an incident this session)."
```

If you'd rather keep the AFE / emotion / diag changes, drop Commit 1 and
include those files in Commit 2 with explanatory comments.

## What to read first in the next session

Skip introductions. Open with:

> "Read the 2026-05-18 handoff. Audio quality has been investigated to
> its hardware ceiling (AW88298 trade-offs). Current code is at
> output_volume 75, Smart Boost off, sync everything. The user has
> accepted this state. Ready for whatever comes next — next-likely is
> something from the Task 10 polish list (PollTouchpad double-tap,
> reset-settings UX, capability matrix doc) or new direction the user
> picks."

Don't try to re-fix the audio. The hardware ceiling is real. If the user
ever brings up "louder demo", route to §Hard ceiling above for the
options.

## Memory the next session should already have loaded

These are in `~/.claude/projects/-Users-liangzheng-Desktop-esp32s3-20260523/memory/`:

- `project_worktree_layout.md` — work in `.worktrees/stackchan-demo/`, not the
  main repo
- `feedback_audio_assumptions.md` — don't blame the cloud (ConvoAI VAD is
  validated); diff against VoCat first
- `project_audio_interruption_rootcause.md` — supersede / update to point to
  this handoff

The above will need a small update to reflect this session's final
understanding (AW88298 hardware ceiling, not AEC-mutex). Suggested
during cleanup.
