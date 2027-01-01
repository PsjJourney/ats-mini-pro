# ATS-Mini Pro

An enhanced firmware for the **ATS-Mini** SI4732 / ESP32-S3 handheld radio receiver, with a
modern **LVGL** interface, a spectrum + waterfall **bandscope**, a full **HTTP control API**, a
rich **web UI served straight from the device**, and an **MCP server** so an AI agent (Claude
Code, OpenAI Codex, …) can drive the radio.

Forked from [esp32-si4732/ats-mini](https://github.com/esp32-si4732/ats-mini) (MIT). The entire
radio core (SI4735/SSB/RDS/EIBI/scan/memory/network) is kept — only the TFT_eSPI draw layer was
replaced by a native `esp_lcd` + LVGL 9 UI, and the new features below were added.

> Hardware: ESP32-S3 (WROOM-1-N16R8, 16 MB flash / 8 MB PSRAM) + SI4732, ST7789 320×170 display
> (8-bit 8080 parallel).

## Features

- **LVGL UI** — anti-aliased typography, a custom **Orbitron** frequency font, 9 live color
  **themes**, a band scale, a segmented S-unit **S-meter** with a signal history graph,
  STEP / BW / AGC / VOL readouts, and a left **sidebar menu** that keeps the frequency
  visible (great for Seek).
- **Bandscope** — full-screen **spectrum + waterfall** (green→amber→red), a tuning cursor, and
  automatic re-scan as you pan across the band.
- **Boot splash** and an idle **clock screensaver**.
- **HTTP control API** — `tune`, `mode`, `band`, `volume`, `bandwidth`, `seek`, `memory`
  (list/recall/save/clear), a generic `set` for every device setting, and `autoscan`
  (sweep the band → store every station to memory). See [API](#http-control-api).
- **Web UI in the firmware** — the device serves a full control interface from LittleFS; no
  external server needed. Includes a **spectrum scan** of the band with a list of found signals
  (click a peak to tune), signal history, memories, keyboard shortcuts and a tabbed phone layout.
  Themed `/config` (WiFi/login/timezone) and a `/mcp` helper page.
- **Network radio** — stream MP3/AAC/HLS radio through the board's I2S DAC using
  ESP32-audioI2S. Includes an LVGL station browser and a Web control view (top bar
  「普通收音 / 网络电台」): flat station list with all/favourites/recent filters,
  search, custom station add/remove, temporary URL playback, volume/mute and ICY status,
  synchronized with the device. Design and verification notes in
  [`docs/research/network-radio-web-control-plan.md`](docs/research/network-radio-web-control-plan.md).
- **Serial / BLE** control (single-char protocol, incl. absolute `F<freq>` tune).
- **Agent control via MCP** — the [`mcp/`](./mcp) server + `SKILL.md` let an agent operate the
  radio through the HTTP API.

## Screenshots

The radio's own screen, in two of the nine themes:

<p>
  <img src="images/device-main.png" alt="Main screen, Bluesky theme" width="400">
  <img src="images/device-theme.png" alt="Main screen, Orange theme" width="400">
</p>

Web UI, served by the radio itself (shown with demo data):

![Web UI on a desktop](images/web-desktop.png)

<p>
  <img src="images/web-phone-tune.png" alt="Web UI on a phone: tuning" width="300">
  <img src="images/web-phone-scope.png" alt="Web UI on a phone: spectrum scan" width="300">
</p>

## Repository layout

```
firmware/   ESP-IDF project (Arduino-as-component). main/, components/, data/ (web UI), tools/
mcp/        MCP server (server.py) + SKILL.md + README — agent control over the HTTP API
```

## Build & flash

**Just want to flash it?** Prebuilt binaries + a `flash.sh` are in
[`firmware/prebuilt/`](./firmware/prebuilt) — no build needed.

The firmware is built with **ESP-IDF v5.3** (not 5.5+ — arduino-esp32's legacy I2C HAL for
IDF < 5.4 is what tolerates the SI4735's clock stretching). Arduino core, LVGL and the async web
server come in as managed components.

```bash
cd firmware
idf.py set-target esp32s3          # first time only
idf.py build
```

### LittleFS web-UI image

The web UI (`firmware/data/`: index.html, style.css, app.js, radio.css, radio.js, mcp.html, SKILL.md) is served from
the `littlefs` partition. Build the image with [`littlefs-python`](https://pypi.org/project/littlefs-python/):

```bash
pip install littlefs-python
python tools/pack_lfs.py data littlefs.bin 0x1d0000   # 0x1d0000 = littlefs partition size
```

### Flash (ESP32-S3 on /dev/ttyACM0)

```bash
# app + bootloader + partition table
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash "@build/flash_args"
# web UI image at the littlefs partition offset (see partitions.csv → 0x610000)
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x610000 littlefs.bin
```

(`idf.py flash` also works for the app; the LittleFS image must be flashed separately.)

## HTTP control API

Enable WiFi on the device (Menu → Settings → WiFi); its IP shows in Menu → Settings → About.
All endpoints return the status JSON (or `{"error": …}`).

| Endpoint | Params |
|----------|--------|
| `GET /api/status` | — |
| `GET /api/diagnostics` | Network lifecycle, listener state and internal/PSRAM heap metrics; see [Web recovery](docs/web-recovery.md) |
| `GET/POST /api/radio` | `action=play&index=N` or `action=play&url=http://...`, `resume`, `stop` (stops audio, stays in network mode), `exit` (stops audio and restores analog), `next`, `prev`, `mute&value=0\|1`, `volume&value=0..63`, `favorite&index=N&value=0\|1`, POST `add` (`name`/`url`; `group`/`groupName` are ignored) and `remove` (`index`/`url`), GET `list&category=N` (`-3` recent, `-2` all, `-1` favourites), `categories` (flat filters only), or no params for status |
| `GET/POST /api/tune` | `freq=N` (band units: FM 10 kHz, AM/SSB kHz) |
| `GET/POST /api/mode` | `dir=up\|down` |
| `GET/POST /api/band` | `dir=up\|down` or `index=N` |
| `GET/POST /api/volume` | `dir=up\|down` or `level=0..63` |
| `GET/POST /api/bandwidth` | `dir=up\|down` |
| `GET/POST /api/seek` | `dir=next\|prev` |
| `GET/POST /api/set` | `name=<setting>&dir=up\|down` (step, squelch, agc, avc, softmute, brightness, calibration, rds, utc, fmregion, theme, ui, sleep, zoom, scroll, …) |
| `GET /api/memory` · `POST` | list, or `slot=N&action=recall\|save\|clear&name=…` |
| `GET/POST /api/autoscan` | `clear=0\|1` — sweep band → memory |
| `GET/POST /api/scan` | `from=F&step=S&count=N` starts a spectrum sweep (band units, up to 500 points); `stop=1` stops it; `since=K` returns progress and the RSSI/SNR points from index K |
| `GET /api/screenshot` | — returns the device screen as a 320×170 BMP picture |

Sound is muted during a spectrum sweep, and other control requests get HTTP 409 until it ends.
`/api/scan` returns the sweep JSON and `/api/screenshot` returns a picture, not the status JSON.

Network-radio example (replace the IP with the radio's address):

```bash
curl 'http://atsmini.local/api/radio?action=list'
curl 'http://atsmini.local/api/radio?action=play&index=0'
curl 'http://atsmini.local/api/radio?action=next'
curl 'http://atsmini.local/api/radio?action=favorite&index=0&value=1'
curl 'http://atsmini.local/api/radio?action=stop'
curl 'http://atsmini.local/api/radio?action=exit'
curl 'http://atsmini.local/api/radio'
```

Both `/api/status` (as `radio`) and `/api/radio` return the v2 radio state object
(`version: 2`, `mode`, `playState`, `pending`, `stopping`, `exiting`, `requested`,
`completed`, `catalogRevision`, `catalogEditable`, …). `202` only acknowledges a
queued command; wait for the state to settle before treating playback or exit as complete.
`stop` keeps network mode; use `exit` to return to analog radio.

On the device, open **Menu → Net Radio**. The home page shows the current stream;
rotate for volume, tap to play/stop and hold for 0.5 seconds to open the flat filters
(**全部 / 收藏 / 最近**). Rotation while holding the button is ignored; each hold performs
only one action. A thin progress line indicates the hold threshold; footer hints follow
the current playback state (play, stop, cancel connection or retry).
In the filter list, rotate and short-press to open a list; in a station list, short-press
plays the selection (or returns home if it is already playing) and long-press toggles
the favourite marker. Both lists have a first **Back** row: short-press it to return
from stations to filters, or from filters to the radio home, without changing playback.
The rows explicitly say **返回筛选** or **返回播放页**. Empty favourites still show Back.
Select **退出网络电台** in filters, or long-press there, to stop network playback and
return to the receiver screen. The catalogue is a flat list containing **中国之声**
(Voice of China) on first boot; there are no station categories and the add form only
asks for name and URL. The first boot of this catalogue revision clears the previous
radio catalogue preferences, favourites and selected station. Other device settings are
retained; new favourites persist across reboots.
`action=categories` returns only the three flat filters (全部 / 收藏 / 最近) and
`action=list&category=N` filters the list (`-2` = all, `-1` = favourites, `-3` = recent;
legacy category ids return the flat list).

Network playback owns GPIO3/GPIO10 and disables analog tuning, seek and scan until stopped.
The CPU runs at 240 MHz while the network player is active.

## Agent control (MCP)

See [`mcp/README.md`](./mcp/README.md). In short: run the `ats-mini` MCP server (a thin wrapper
over the API), point it at the radio (`ATS_MINI_HOST`), and register it with your agent. The
device also serves a ready-to-paste prompt at `http://<radio-ip>/mcp`.

## Credits & license

- Forked from [esp32-si4732/ats-mini](https://github.com/esp32-si4732/ats-mini) — MIT.
- Bundled Arduino libraries (SI4735, TFT_eSPI, NTPClient) keep their own licenses.
- ESP32-audioI2S 3.4.0 — GPL-3.0.
- This project: GPL-3.0 (see [LICENSE](./LICENSE)); linking ESP32-audioI2S requires GPL-3.0 distribution.
