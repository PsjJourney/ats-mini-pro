# Network-radio regression checks

These tests compile production sources with small host-only hardware/network stubs.
They do not access a radio, fetch a stream or play audio. Run from the repository root
with a C++17 compiler (GCC/MinGW). Put the compiler's runtime directory on `PATH`.

```sh
mkdir -p firmware/build/tests
g++ -std=c++17 -Wall -Wextra -Werror -finput-charset=UTF-8 -fexec-charset=UTF-8 -Ifirmware/tests/stubs firmware/tests/radio_navigation_test.cpp -o firmware/build/tests/radio_navigation_test
g++ -std=c++17 -Wall -Wextra -Werror -finput-charset=UTF-8 -fexec-charset=UTF-8 -Ifirmware/tests/stubs firmware/tests/radio_playback_test.cpp -o firmware/build/tests/radio_playback_test
firmware/build/tests/radio_navigation_test
firmware/build/tests/radio_playback_test
```

- Navigation: all final Back entries match long press, empty categories remain escapable,
  cursors persist, browsing does not switch playback, same-station confirmation does not
  reconnect, volume clamps, mute is independent, and exit waits for stop acknowledgement.
  Remote commands coalesce, reserve network mode before execution, reject Wi-Fi/scan
  conflicts, cancel pending playback on exit, and restore analog volume and mute.
  The production main-loop tick is exercised in connecting, playing, error and stopped
  states to ensure Web volume/mute/exit commands do not depend on analog RSSI polling.
- Button: 650 ms network long press fires once, release cannot generate a short press,
  and analog mode retains its 2 s threshold.
- Playback: decoded PCM confirms success, queued play/stop cancellation, exit lock,
  mute without disconnect, 10 s startup timeout, bounded 1/2/4 s retries, recent-history
  deduplication/cap, and persistence including removing the final favourite.
  Explicit mute/favourite setters are idempotent; only real catalogue changes advance revision.
  Catalogue tests cover persistent add/delete, built-in removal, duplicate URLs, UTF-8/name
  and URL validation, the 32-entry custom limit, allocation/NVS write failures, restart,
  deletion during playback, favourites/history cleanup, reused-slot stale requests, all-empty
  lists, and refusal to overwrite corrupt stored data.
  Built-in grouping covers 113 visible stations retaining all 144 sources, migration of
  saved aliases, primary-only legacy deletions, whole-station removal, source failover,
  no-PCM timeout, cancellation, and selecting a station already playing a backup source.
  Custom categories cover V1 migration, V2 corruption, atomic station/category writes,
  same-name reuse, UTF-8 validation, reserved names, capacity, restart, empty-category
  removal and stale ID/name rejection. Navigation preserves the selected category and
  remembered cursors as categories are added/removed, including the final Back entry.

## Web integration

With Node.js 22+ and Chrome installed, run from the repository root:

```sh
node firmware/tests/web_radio_test.cjs "/path/to/chrome"
```

On Windows the default executable is `C:\Program Files\Google\Chrome\Application\chrome.exe`.
The test starts a loopback mock API and headless Chrome with a temporary profile, loads the
actual `data/` assets, blocks external HTTPS requests, and closes its browser/server when done.
It checks the rich analog dashboard, no autoplay, safe text rendering, explicit favourites,
same-station playback, mute/volume ordering, cancellation before acknowledgement, one-click
exit, timeout/retry, device-side state updates, offline/reconnect, catalogue errors, temporary
URLs, version mismatch, and 320px layouts. Screenshots are saved under `firmware/build/tests/`.
It also exercises catalogue add/delete, no autoplay after saving, delete confirmation/cancel,
duplicate and byte-length errors, failed-save form preservation/retry, removal of an active
station, stale removal conflicts, updates by another client and mobile management dialogs.
Multiple-source stations appear in one row with a source-count label.
Custom-category Web checks cover the new-category field, byte limits, failed-save input
retention, plain-text rendering, automatic selection, reuse, 320px layout and capability
fallback with older firmware. None of these catalogue edits start playback.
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
