# Web availability and network lifecycle

Web routes are registered once for the lifetime of the process. Reconnecting Wi-Fi
closes and restarts the listener without appending another handler table. Stop,
initialization and NTP socket access are serialized. Only one wake-reconnect task
and one NTP task may run at a time; a failed reconnect task allocation schedules a
retry, and stopping networking invalidates an older queued wake request.

AsyncTCP is pinned to 3.6.1. `firmware/cmake/asynctcp-reuseaddr.cmake` builds a
patched copy with `SO_REUSEADDR` enabled before binding the listener. This allows
port 80 to reopen while old accepted connections are still closing or in
`TIME_WAIT`; the managed component files remain unchanged. Configuration fails
if the expected patch location is missing or lwIP address reuse is disabled.
If the listener still fails to start (for example during temporary allocation
pressure), the main loop retries every three seconds without cycling Wi-Fi or
registering additional handlers. Stopping networking cancels these retries.

HTTP starts before background time synchronization. Sync-only Wi-Fi mode still
synchronizes and disconnects without providing a Web server. CPU light-sleep still
turns Wi-Fi off, so HTTP is unavailable until the receiver wakes and reconnects.
While serving HTTP, Wi-Fi modem sleep is disabled, including after stopping a
network stream. This favors LAN responsiveness at the cost of higher awake power
consumption; CPU light-sleep behavior is unchanged.
The sleep policy is selected before starting Wi-Fi: the pinned Arduino 3.3.5
implementation applies its previous cached value if `setSleep()` is called after
STA has started.

`GET /api/diagnostics` returns uptime, free/minimum/largest internal heap blocks,
free/largest PSRAM blocks, network initialization and Web start counts, route
registration count, listening/reconnect/NTP flags, Wi-Fi status, IP and sleep mode.
`webStartFailures` counts unsuccessful listener starts, including retries.
`routeRegistrations` should remain 1 across reconnects; it counts registrations of
the entire route table, not individual routes. `internalMin` is a historical low
water mark and is not expected to recover. Compare free and largest-block values
after requests and background tasks settle, rather than only comparing minima.

Over USB serial, send `?` to read the same JSON over the serial
port when HTTP is unreachable. Send `!` to request a background reconnect using
the existing network mode. These two local maintenance commands work even when normal USB receiver control
is disabled. They do not change saved preferences or enable the other commands.
In this ESP-IDF build, USB maintenance polls the existing IDF console without
installing another USB driver; Arduino `Serial` still uses UART for normal controls.
The IDF 5.3 basic VFS reads the USB FIFO without waiting; its `O_NONBLOCK`
path only sees the interrupt driver ring buffer, so the maintenance reader selects
flags according to whether that driver is installed.
An active network stream keeps its Wi-Fi connection; stop it before reconnect tests.

Host lifecycle regression:

```sh
python3 firmware/tests/test_web_lifecycle.py
```

Live HTTP check (reads pages/status and screenshots, never starts audio):

```sh
python3 firmware/tools/check-web-recovery.py --host DEVICE_IP --rounds 30
python3 firmware/tools/check-web-recovery.py --host DEVICE_IP --rounds 30 \
  --serial SERIAL_PORT --reconnect-cycles 5
```

The second command deliberately interrupts the device's network connection.
It exercises the same network stop/init path used around wake, but does not
physically enter CPU light-sleep or operate the encoder. Measurements are saved
under the ignored `firmware/build/hardware-validation/` directory by default.
The tool holds one serial connection, verifies diagnostics over USB before testing,
and captures a USB snapshot if HTTP fails. On POSIX hosts it clears `HUPCL` to
avoid hanging up the control lines when the port closes; opening USB may still
reset the board, so the initial baseline is taken after boot.

## Hardware validation, 2027-01-01

On the connected ESP32-S3, the version before the address-reuse fix reproduced a
failure on its third reconnect: Wi-Fi was connected and internal free heap was
39,659 bytes, but `webListening` was false. With the fix, all five reconnects
restored HTTP (observed completion times 7.8, 5.8, 10.0, 22.1 and 6.0 seconds),
`routeRegistrations` remained 1 and `webStartFailures` remained 0. The final HTTP
sample nevertheless timed out; USB still reported a live listener, connected
Wi-Fi and 39,647 free internal bytes. The entire test is therefore marked failed.

Continuous page/status/screenshot load also reproduced a 3-second response
timeout after 50 completed rounds. Free internal heap at the ten-round samples
remained 38,447 bytes and the largest free block remained 13,312 bytes. These
measurements support bounded route allocation, but do not establish that all
availability failures are fixed or rule out other long-term leaks. Experiments
reducing the receive window or disabling receive aggregation did not eliminate
timeouts and were reverted. No audio streams were fetched for these checks.

Regression coverage: 530 network/console checks (including 100 reconnects with
host substitutes), 119 radio interaction checks and 27 catalog checks passed;
the complete ESP-IDF build passed. Physical encoder wake from CPU light-sleep
has not been verified by this run. Remaining work is to isolate the intermittent
transport failure with another LAN client and packet-level observations.

## Unicast stall diagnosis and HTTP watchdog, 2027-01-01

A recurring failure on `Xiaomi_6E01` (2.4 GHz ch2, HT20) showed the web UI
banner "未连接收音机" while the device itself reported `wifiStatus: 2`,
`webListening: true`, `routeRegistrations: 1`, `webStartFailures: 0`, stable
internal heap (~39 KB free, ~12–13 KB largest block), `psMode: "none"` and
`aid: 13`, with no `[netev]` Wi-Fi/IP events and RSSI around -45 dBm.

`CONFIG_LWIP_STATS=y` plus periodic USB console snapshots (`[netstat]` every
5 s), Wi-Fi/IP event logging (`[netev]`), an HTTP middleware request counter,
and extended `netDiagnosticsJSON()` / `?` fields made the failure layer visible:

- During the outage `http`, `icmp.recv` and `tcp.recv`/`tcp.xmit` freeze
  completely, while `ip.recv` keeps growing (~140 packets / 5 s, mostly
  broadcast/multicast background traffic dropped by `ip.drop`).
- No Wi-Fi event, no power-save transition, no listener failure, no heap loss.
  Unicast frames addressed to the device (ICMP echo and TCP SYN) never reach
  its IP layer; broadcast/multicast frames still do.
- Host-side ICMP keepalive (every 3–15 s) neither breaks nor prevents an
  outage, and DHCP lease (12 h, T1 5.3 h) plus periodic NTP sync were ruled out
  by a 12-minute control run with periodic `ntpSyncAsync()` disabled — the
  outage still occurred and stayed down >11 minutes without self-recovery.
- USB serial `!` (`netReconnectAsync()`) restores HTTP reliably in ~7–8 s,
  including after an 11+ minute stall.

The failure therefore sits between the AP and the ESP32-S3 Wi-Fi unicast RX
path. Distinguishing AP-side unicast scheduling from the ESP32 Wi-Fi driver RX
path still requires an over-the-air capture (`sudo tcpdump -i en0 host <ip>`)
or another AP for cross-checking.

To keep the web UI usable while the root cause is isolated, `netTickTime()`
runs a conservative watchdog: it calls `netReconnectAsync()` only when
`webWanted` is true, an HTTP request reached the server within the last
10 minutes (`httpActiveUntil`), no request has arrived for 30 s, Wi-Fi is
connected, no reconnect/NTP task is running, and `radioActive()` is false.
Retries are rate-limited to once per 45 s and stop once the 10-minute client
activity window expires, so an idle device is never cycled and network-radio
playback is never interrupted. Watchdog triggers are counted in
`wdReconnects` and logged as `[netwd]`.

Captured logs and a pre-diagnostic app0 backup are in
`firmware/build/hardware-validation/` (ignored by git).

The 15-minute watchdog validation (`diag-watchdog-20270101.log`) recorded 706
successful and 194 failed `/api/status` polls across 14 short outages, with a
maximum uninterrupted outage of 52 s (down from ~295 s or >11 minutes without
the watchdog) and 9 `[netwd]` reconnects. The outages recur roughly every 90 s:
after each reconnect the unicast path works for ~30–40 s and then stalls again
with no `[netev]` and `ps=none`.

That pattern points to the AP stopping downlink unicast when there is no
STA→AP unicast activity. A periodic 1-byte STA→AP UDP packet to the gateway
(`WiFi.gatewayIP()`, port 9), sent every 5 s only while the web-client activity
window is open (`httpActiveUntil`, 10 min after the last HTTP request),
confirms it:

| Configuration (1 `/api/status` poll per second) | Successful polls | Worst uninterrupted outage | Watchdog reconnects |
|---|---|---|---|
| Diagnostics only (no mitigation) | ~50% or worse | ~295 s to >11 min | — |
| HTTP watchdog only (30 s no-request trigger) | 706 / 900 (78%) | 52 s | 9 |
| 10 s UDP keepalive + watchdog | 559 / 598 (93.5%) | 6.2 s | 0 |
| 5 s UDP keepalive + watchdog | 577 / 600 (96.2%) | 3.2 s (steady state) | 0 |

With the 5 s keepalive (`kaOk`/`kaFail` in diagnostics, `ka=` in `[netstat]`),
every UDP packet succeeds and the remaining ~3 s hiccup occurs once per 60 s.
That cadence matches the lwIP gratuitous-ARP timer enabled by default in
ESP-IDF (`CONFIG_LWIP_ESP_GRATUITOUS_ARP=y`, `CONFIG_LWIP_GARP_TMR_INTERVAL=60`),
which refreshes the AP's ARP entry for the STA; the next uplink keepalive
packet restores downlink unicast. The residual hiccup is shorter than the web
UI's 5 s `STATUS_TIMEOUT`, so the "未连接收音机" banner rarely appears. The
keepalive sends nothing when the device has had no web client for 10 minutes,
and the watchdog never fires during `radioActive()` network streaming.

`CONFIG_LWIP_STATS=y` (needed by the `[netstat]` diagnostics) and
`CONFIG_LWIP_SO_REUSE=y` (needed by the AsyncTCP listener-restart patch in
`firmware/cmake/`) are committed in `firmware/sdkconfig.defaults` so a clean
checkout builds without local-only `sdkconfig` settings.
