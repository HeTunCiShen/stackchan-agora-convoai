# Managed-component overrides (2026-05-18)

`managed_components/` is in `.gitignore`, so any in-place edits there are not
tracked. ESP-IDF's component manager may overwrite them on `idf.py
reconfigure` or `fullclean`. This file records the patches so they can be
re-applied if the component gets refreshed.

If we end up cycling on these often, fork the component into a tracked
top-level `components/esp_emote_assets/` and adjust `main/idf_component.yml`
to depend on the local fork instead of `espressif2022/esp_emote_assets`.

## Overrides

### `managed_components/espressif2022__esp_emote_assets/320_240/emote.json`

**Change**: `surprised` was mapped to `Happy.eaf`, which is wrong semantically
(surprised should look closer to shocked). Re-mapped to `shocked.eaf` — no
new artwork, just a JSON mapping fix.

```diff
-    {"emote": "surprised",   "src": "Happy.eaf",     "loop": true,  "fps": 20},
+    {"emote": "surprised",   "src": "shocked.eaf",   "loop": true,  "fps": 20},
```

### `managed_components/espressif2022__esp_emote_assets/320_240/config.json`

**Change**: switched `emoji_collection` from `emoji_large` to `emoji_small`.

The `emoji_large/*.eaf` files are baked for the 360×360 VoCat-class screen
(Sad.eaf 177 KB, Happy.eaf 80 KB). On Stack-chan's 320×240 screen those frames
get scaled or cropped, which makes them look worse than the screen's native
budget allows. `emoji_small/` ships the same emote set at smaller native
frame sizes (Sad.eaf 143 KB, Happy.eaf 64 KB) — a closer match for the
320×240 framebuffer.

```diff
-    "emoji_collection": "emoji_large",
+    "emoji_collection": "emoji_small",
```

## Re-apply procedure

If `git clean -fdx` / `idf.py fullclean` / `idf.py reconfigure` is run and
the component gets re-downloaded:

1. Verify the upstream still has both `emoji_small/` and `emoji_large/` (it
   does in `espressif2022/esp_emote_assets@2.4.0`, the version pinned in
   `dependencies.lock`).
2. Re-apply the two diffs above with `sed` or by hand:
   ```sh
   cd managed_components/espressif2022__esp_emote_assets/320_240
   sed -i.bak 's/"surprised",   "src": "Happy.eaf"/"surprised",   "src": "shocked.eaf"/' emote.json
   sed -i.bak 's/"emoji_collection": "emoji_large"/"emoji_collection": "emoji_small"/' config.json
   rm emote.json.bak config.json.bak
   ```
3. Build + flash; verify in device log that the assets partition is rebuilt.

## Risk

`CHECKSUMS.json` inside the component lists sha256 of every file. If
ESP-IDF's component manager runs an integrity check, our edits will be
flagged. As of this session, plain `idf.py flash` does not run that check
(builds from the on-disk content) but `idf.py reconfigure` may.
