# Upstream Merge Strategy

## Why this document exists

This repository was initialized via `git init` on a **zip snapshot** of an
upstream multi-board ESP32-S3 firmware project. There is no shared git
history with the original upstream repo. If/when a teammate pushes their
working tree to a real upstream git remote, attempting to `git merge upstream/main`
will fail with `fatal: refusing to merge unrelated histories`, and forcing
the merge will produce conflicts on every file that differs by even one byte.

This document defines:

1. The **discipline to follow while developing locally** so the eventual
   migration is cheap, and
2. The **migration procedure** to run once an upstream remote becomes
   available.

The goal is that the move takes minutes, not days.

## Discipline: minimise touched non-board files

The Stack-chan work happens almost entirely under `main/boards/m5stack-stackchan/`
— a new directory that no one else will touch. Beyond that directory, follow
this matrix:

| File / directory | Rule | Why |
| --- | --- | --- |
| `main/boards/m5stack-stackchan/**` | Add freely | New code, zero overlap |
| `docs/superpowers/specs/**` | Add freely | New design notes |
| `docs/upstream-merge-strategy.md` (this file) | Add | New file |
| `main/Kconfig.projbuild` | Edit in an **isolated commit** | Add only `BOARD_TYPE_M5STACK_STACKCHAN` choice entry at end |
| `main/CMakeLists.txt` | Edit in an **isolated commit** | Add only one `elseif(CONFIG_BOARD_TYPE_M5STACK_STACKCHAN)` branch |
| `scripts/select_board.py` | Don't touch | Auto-detects boards from directory listing |
| `main/application.cc` | Don't touch | Common state machine — most likely upstream churn |
| `main/audio/**` | Don't touch | Shared audio service / AEC / codecs |
| `main/agora/**` | Don't touch | Sentino + Agora bridge |
| `main/protocols/**` | Don't touch | Shared transports |
| `main/display/**` | Don't touch | Shared display backends |
| Existing board directories under `main/boards/` | Don't touch | Other people's hardware |

If a change to a "don't touch" file is **unavoidable** (e.g., to expose a
hook the framework didn't), make it a separate, small, focused commit with
a message prefixed `[needed-for-stackchan]` so it can be identified,
isolated, and proposed upstream as a tiny PR.

## Migration procedure

Run this once your colleague hands you an upstream git URL.

```bash
# 0. Get the URL from your colleague
UPSTREAM_URL=git@github.com:<owner>/<repo>.git
LOCAL_REPO=/Users/liangzheng/Desktop/esp32s3-20260523

# 1. Clone the real upstream to a fresh location
cd ~/Desktop
git clone "$UPSTREAM_URL" esp32s3-stackchan-fresh
cd esp32s3-stackchan-fresh

# 2. Copy the new board directory wholesale — no conflicts possible
cp -R "$LOCAL_REPO/main/boards/m5stack-stackchan" main/boards/

# 3. Copy new docs (specs + this strategy file)
mkdir -p docs/superpowers
cp -R "$LOCAL_REPO/docs/superpowers/specs" docs/superpowers/
cp "$LOCAL_REPO/docs/upstream-merge-strategy.md" docs/

# 4. Migrate isolated commits to common-layer files via patch
git -C "$LOCAL_REPO" format-patch \
  --output-directory /tmp/stackchan-patches \
  main..feature/m5stack-stackchan -- \
  main/Kconfig.projbuild main/CMakeLists.txt
git am /tmp/stackchan-patches/*.patch
# If a hunk rejects: see "Manual resolve" section below

# 5. Commit the new additions
git checkout -b feature/m5stack-stackchan
git add main/boards/m5stack-stackchan docs/superpowers/specs docs/upstream-merge-strategy.md
git commit -m "feat: add m5stack-stackchan board"

# 6. Push and open a PR
git push -u origin feature/m5stack-stackchan
gh pr create --title "feat: add m5stack-stackchan board" --body "..."
```

## When to execute

Trigger the migration as soon as **all three** are true:

1. Your colleague has pushed their working tree to a real git URL
2. You have read access to that URL
3. Stack-chan demo is at least at "Step 0 borrowed-shell validation passing"
   — i.e., `m5stack-core-s3` builds and runs on Stack-chan hardware

Do **not** wait until the demo is fully finished. The earlier you migrate
after Step 0, the smaller the delta to move; if you wait until Step 3, any
upstream churn since the snapshot will pile up against your work.

## Manual resolve (when a "don't touch" file had to be touched)

If discipline was violated and a shared file was modified, `git am` in
step 4 will reject the patch. Procedure:

1. Inspect the rejection: `cat <file>.rej`
2. Diff intent against the upstream version: `git diff HEAD <file>`
3. Re-apply the intent manually on top of the upstream content
4. `git add <file>` and `git am --continue`

To minimise this pain, keep `[needed-for-stackchan]` commits **as small
and focused as possible**. Single-line nudges are trivial to re-apply;
sweeping refactors are not.

## Open question: `dependencies.lock`

The current `.gitignore` includes `dependencies.lock` (the ESP-IDF
Component Manager lockfile). This is unusual — typically lockfiles are
committed for reproducible builds. If your upstream colleague's repo
commits this file, take their version at migration time and remove it
from `.gitignore`.
