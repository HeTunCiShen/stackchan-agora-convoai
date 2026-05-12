# m5stack-stackchan

Board support for the **M5Stack Stack-chan** (K151) — a CoreS3 main
unit plus a robot base with two SCS0009 servos, 12 × WS2812C RGB LEDs,
3-zone capacitive head touch, and 550 mAh battery.

This board started as a fork of `m5stack-core-s3` (the main-unit
electronics are identical) and adds Stack-chan base-specific peripheral
support through MIT-vendored drivers from
https://github.com/m5stack/StackChan — see
[`vendor/m5stack-stackchan-MIT/README.md`](vendor/m5stack-stackchan-MIT/README.md).

## Differences from m5stack-core-s3

| Item | m5stack-core-s3 | m5stack-stackchan |
| --- | --- | --- |
| AEC reference path | `hardware_ref` (inferred) | `software_ref(common)` — see `config.h` rationale |
| ES7210 mic_selected | `MIC1 \| MIC2 \| MIC3` | `MIC1` only |
| `AUDIO_INPUT_REFERENCE` | `true` | `false` |
| Base peripherals | none | servos + LEDs + head touch (via vendored PY32 + SCServo drivers) |

The audio change is a direct result of borrowed-shell validation on
real Stack-chan hardware: the real microphone signal arrives on TDM
slot 0, not slot 1 as `m5stack-core-s3` assumed. Switching to
`software_ref(common)` (the same path validated on `esp-vocat`) lets
slot 0 reach the framework as the microphone channel directly.

## Build

```bash
python scripts/select_board.py m5stack-stackchan
idf.py build
```

## Flash

```bash
idf.py -p /dev/cu.usbmodem1101 flash monitor
```

To enter download mode if flashing fails: hold the reset button for
~3 seconds until the internal LED turns green, then release.

## Design

See:

- [`docs/superpowers/specs/2026-05-12-stackchan-agora-demo-design.md`](../../../docs/superpowers/specs/2026-05-12-stackchan-agora-demo-design.md)
- [`docs/superpowers/specs/2026-05-12-path-selection-rationale.md`](../../../docs/superpowers/specs/2026-05-12-path-selection-rationale.md)
- [`docs/superpowers/plans/2026-05-12-stackchan-agora-demo.md`](../../../docs/superpowers/plans/2026-05-12-stackchan-agora-demo.md)
