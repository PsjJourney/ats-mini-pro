# Network-radio regression checks

These tests compile production sources with small host-only hardware/network stubs.
They do not access a radio, fetch a stream or play audio.

## Host tests

```sh
python3 firmware/tests/test_radio_interactions.py
python3 firmware/tests/test_web_lifecycle.py
```

- `test_radio_interactions.py` extracts the production input handlers and state machines
  from `Menu.cpp`, `Ui.cpp`, `Radio.cpp` and `ats-mini.cpp`, compiles them with doubles,
  and exercises the device UI: one hold opens the flat filter list (全部 / 收藏 / 最近),
  a second hold exits, Back navigation and remembered cursors, favourites add/remove,
  hold progress feedback, playback failure/EOF handling, and exit waiting for stop
  acknowledgement. The v2 state-machine checks cover stop/exit acknowledgement,
  timeouts, stale errors and retry recovery.
- `test_web_lifecycle.py` checks HTTP route registration, Wi-Fi/lwIP lifecycle, the
  HTTP watchdog and the STA→AP UDP keepalive.

## Web integration

With Node.js 22+ and Chrome installed, run from the repository root:

```sh
node firmware/tests/web_radio_test.cjs "/path/to/chrome"
```

On Windows the default executable is `C:\Program Files\Google\Chrome\Application\chrome.exe`.
The test starts a loopback mock API and headless Chrome with a temporary profile, loads the
actual `data/` assets, blocks external HTTPS requests, and closes its browser/server when done.
It checks the rich analog dashboard, no autoplay, safe text rendering, flat filters
(全部 / 收藏 / 最近) with counts and empty states, explicit favourites, same-station
playback, mute/volume ordering, cancellation before acknowledgement, one-click exit,
timeout/retry, device-side state updates, offline/reconnect, catalogue errors, temporary
URLs, version mismatch, and 320px layouts. Screenshots are saved under `firmware/build/tests/`.
It also exercises catalogue add/delete, no autoplay after saving, delete confirmation/cancel,
duplicate and byte-length errors, failed-save form preservation/retry, removal of an active
station, stale removal conflicts, updates by another client and mobile management dialogs.
Multiple-source stations appear in one row with a source-count label. The add form has no
category fields; new stations go straight into the flat list. None of these catalogue edits
start playback.
The mock does not execute the real HTTP handler or decode audio; firmware compilation and
the production C++ controller tests above cover the complementary paths.

Firmware compilation remains a separate required check: run `idf.py build` in `firmware`.
Host stubs cannot validate I2S output, actual HTTP/HLS/TLS timing, heap headroom,
cross-core scheduling, physical input or LCD rendering. Test these on the device before
declaring hardware acceptance. No hardware pins or partitions are changed by this work.

## Font regeneration

The generator keeps existing glyphs, adds non-ASCII characters from C/C++ literals,
and preserves LVGL-symbol fallbacks. Supply the existing `lv_font_conv` tool and source font:

```sh
node firmware/tools/generate_cn_fonts.cjs /path/to/lv_font_conv.js /path/to/simhei.ttf
```

Generated outputs are `firmware/main/lv_font_cn_{14,16,20,32}.c`. Append one or more
sizes (e.g. `32`) to regenerate only those fonts. The 32px font is used for the
full-width player station name; smaller fonts retain LVGL symbol fallbacks.
The source font is not
copied into this repository. Arbitrary live metadata can still contain characters
outside the embedded subset.
