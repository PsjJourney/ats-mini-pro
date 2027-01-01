#!/usr/bin/env python3
"""Run radio interaction regressions without an ESP32 or network connection.

Extract the production event handlers and state machines, compile them with
hardware/RTOS doubles, and exercise user-visible behavior. No audio is fetched.
Run: python3 firmware/tests/test_radio_interactions.py
Requires a C++17 compiler (CXX, c++, or clang++).
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


MAIN = Path(__file__).resolve().parents[1] / "main"


def read(name):
    return (MAIN / name).read_text()


def block(source, marker):
    start = source.index(marker)
    opening = source.index("{", start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


STUBS = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
unsigned long now_ms = 0;
unsigned long millis() { return now_ms; }
void delay(unsigned long ms) { now_ms += ms; }
int currentCmd, menuIdx, settingsIdx, memoryIdx, wifiModeIdx;
long elapsedSleep, elapsedCommand, currentTime;
bool needRedraw, ampEnabled = true, sleepEnabled = false;
bool pushAndRotate = false, buttonDown = false, currentSleep = false;
int sleepModeIdx = 0;
enum { SLEEP_LOCKED, SLEEP_UNLOCKED, SAVE_CUR_BAND, SAVE_ALL, ENCODER_PUSH_BUTTON };
int cpuMHz = 80, sleepCalls = 0, playCalls = 0, stopCalls = 0;
int selectedStation = 0, currentStation = -1, favoriteCalls = 0;
bool stopAccepted = true;
std::vector<int> favorites;
uint8_t volume = 20, currentMode = 0;
bool seekStop = false;
enum { MUTE_FORCE, MUTE_MAIN, MUTE_SQUELCH, MUTE_TEMP };
enum { PIN_AMP_EN, AUDIO_MUTE, LOW, HIGH, OUTPUT, WL_CONNECTED, FM = 0 };
int digitalRead(int) { return buttonDown ? LOW : HIGH; }
void doSelectDigit(int) {} void prefsRequestSave(int) {}
bool doTune(int) { return true; } bool doDigit(int) { return true; }
bool doSeek(int,int) { return true; } bool doSideBar(int,int,int) { return true; }
struct Receiver {
  uint16_t frequency = 9600;
  int tunes = 0;
  void setAudioMute(bool) {}
  void setMaxDelaySetFrequency(int) {}
  uint16_t getFrequency() { return frequency; }
  void setFrequency(uint16_t f) { frequency = f; ++tunes; }
  void getStatus(int,int) {}
  bool getTuneCompleteTriggered() { return true; }
  void getCurrentReceivedSignalQuality() {}
  int getCurrentRSSI() { return 40; }
  int getCurrentSNR() { return 20; }
} rx;
void digitalWrite(int pin, int value) { if(pin == PIN_AMP_EN) ampEnabled = value == HIGH; }
void pinMode(int,int) {}
void setCpuFrequencyMhz(int mhz) { cpuMHz = mhz; }
int getCpuFrequencyMhz() { return cpuMHz; }
enum { NET_OFF, NET_SYNC, NET_CONNECT };
struct Wifi {
  bool powerSave = true;
  int status() { return WL_CONNECTED; }
  void setSleep(bool value) { powerSave = value; }
} WiFi;
void audio_eof_stream(const char *);
struct Audio {
  bool running = false, connectOK = true, failOnLoop = false, eofOnLoop = false;
  void setPinout(int,int,int) {}
  void setVolume(int) {}
  void stopSong() { running = false; }
  bool connecttohost(const char *) { running = connectOK; return running; }
  void loop() {
    if(failOnLoop) running = false;
    if(eofOnLoop) audio_eof_stream("test");
  }
  bool isRunning() { return running; }
  unsigned inBufferFilled() { return running ? 10000 : 0; }
  unsigned inBufferFree() { return 0; }
  unsigned getInBufferSize() { return 10000; }
  uint32_t getTotalPlayingTime() { return 0; }
};
using QueueHandle_t = void *;
using TaskHandle_t = void *;
using portMUX_TYPE = int;
#define portMUX_INITIALIZER_UNLOCKED 0
void portENTER_CRITICAL(portMUX_TYPE *) {}
void portEXIT_CRITICAL(portMUX_TYPE *) {}
constexpr int pdTRUE = 1;
int pdMS_TO_TICKS(int n) { return n; }
void esp_rom_printf(const char *, ...) {}
enum { MALLOC_CAP_INTERNAL = 4, MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2 };
size_t heap_caps_get_free_size(int) { return 40000; }
size_t heap_caps_get_largest_free_block(int) { return 20000; }
bool muteOn(uint8_t, int = 2);
bool sleepOn(int state = 2) {
  if(state != 2) { sleepEnabled = state; ++sleepCalls; }
  return sleepEnabled;
}
void clickMenu(int,bool) {} void clickSettings(int,bool) {} void clickMemory(int,bool) {}
void clickWiFiMode(int,bool) {} void clickVolume(bool) {} void clickSquelch(bool) {}
void clickSeek(bool) {} void clickScan(bool) {} bool clickFreq(bool) { return true; }
int radioCategoryCount() { return 3; }
static int radioCategoryFilter(int category) {
  // Mirrors Radio.cpp: device rows pass -1, 0, 1 -> all, favourites, recent.
  if(category == 0) return -1;
  if(category == 1 || category == -3) return -3;
  return -2;
}
const char *radioCategoryName(int category) {
  const int filter = radioCategoryFilter(category);
  return filter == -1 ? "收藏" : filter == -3 ? "最近" : "全部";
}
const char *radioStationName(int index) {
  static char name[32];
  std::snprintf(name, sizeof(name), "Station%d", index);
  return name;
}
bool radioStationFavorite(int index) { return std::find(favorites.begin(), favorites.end(), index) != favorites.end(); }
#define LV_SYMBOL_PLAY ">"
#define LV_SYMBOL_LEFT "<"
#define LV_SYMBOL_POWER "!"
int radioCategoryStationCount(int category) {
  const int filter = radioCategoryFilter(category);
  if(filter == -1) return (int)favorites.size();
  if(filter == -3) return 1;
  return 3;
}
int radioCategoryStationAt(int category, int position) {
  if(position < 0 || position >= radioCategoryStationCount(category)) return -1;
  const int filter = radioCategoryFilter(category);
  if(filter == -1) return favorites[position];
  if(filter == -3) return 0;
  return position;
}
int radioCurrentStationIndex() { return currentStation; }
int radioSelectedStation() { return selectedStation; }
void radioSelectStation(int n) { selectedStation = n; }
bool radioPlayStation(int n) { selectedStation = n; ++playCalls; return true; }
bool radioStopRequest() { ++stopCalls; return stopAccepted; }
void netRadioV2NotifyAnalog() {}
void radioToggleFavorite(int index) {
  ++favoriteCalls;
  auto it = std::find(favorites.begin(), favorites.end(), index);
  if(it == favorites.end()) favorites.push_back(index); else favorites.erase(it);
}
bool cancelDuringSweep = false;
void sweepStop();
bool checkStopSeeking() {
  if(cancelDuringSweep) { cancelDuringSweep = false; sweepStop(); }
  return false;
}
void uiScanBusy() {} void uiScanDone() {} void consumeEncoderCounts() {}
struct String {
  std::string value;
  String() = default;
  String(const char *s) : value(s) {}
  String(std::string s) : value(s) {}
  String(int n) : value(std::to_string(n)) {}
  size_t length() const { return value.size(); }
  long toInt() const { return std::strtol(value.c_str(), nullptr, 10); }
  bool operator==(const char *s) const { return value == s; }
  String operator+(const String &s) const { return value + s.value; }
  String &operator+=(const String &s) { value += s.value; return *this; }
  String &operator+=(char c) { value += c; return *this; }
};
String operator+(const char *s, const String &v) { return String(s) + v; }
struct AsyncWebServerRequest {
  std::map<std::string, String> params;
  int status = 0;
  std::string body;
  void send(int code, const char *, String data) { status = code; body = data.value; }
};
String webParam(AsyncWebServerRequest *r, const char *name) { return r->params[name]; }
struct Band { int minimumFreq = 6400, maximumFreq = 10800; } band;
const Band *getCurrentBand() { return &band; }
'''


QUEUE = r'''
struct EndTask {};
int taskIterations = 0;
int xQueueReceive(QueueHandle_t, RadioCommand *, int) {
  if(taskIterations++ > 0) throw EndTask{};
  return 0;
}
void copyText(char *dst, size_t size, const char *src) { std::snprintf(dst, size, "%s", src); }
'''


TESTS = r'''
int failures = 0, checks = 0;
void check(bool condition, const char *name) {
  ++checks;
  if(!condition) { ++failures; std::printf("FAIL: %s\n", name); }
}
void pressFor(unsigned duration, bool rotateWhileHeld = false) {
  for(unsigned t = 0; t <= duration; t += 5) {
    auto pb1st = sampleButton(true);
    dispatchInput(pb1st, rotateWhileHeld && t % 100 == 0 ? 1 : 0);
    now_ms += 5;
  }
  sampleButton(false);
  now_ms += 60;
  auto released = sampleButton(false);
  dispatchInput(released);
  check(!released.wasClicked && !released.wasShortPressed, "long press release is not a click");
}
void playbackTick() {
  taskIterations = 0;
  try { radioTask(nullptr); } catch(const EndTask &) {}
}
void resetScan() {
  sweepState = SWEEP_IDLE;
  sweepDone = 0;
  sweepStopAsked = false;
  active = false;
  rx.tunes = 0;
}
int main() {
  // Home -> categories -> exit requires two distinct holds, without sleeping.
  currentCmd = CMD_RADIO;
  netRadioPageEnter();
  check(!ampEnabled, "entering idle radio page silences analog audio");
  pressFor(2300);
  check(netRadioCategoryMode() && currentCmd == CMD_RADIO, "one hold opens categories only");
  pressFor(2300);
  check(currentCmd == CMD_NONE && !netRadioListMode(), "second hold exits radio page");
  check(ampEnabled && sleepCalls == 0, "exit restores analog audio without triggering sleep");

  currentCmd = CMD_RADIO;
  netRadioPageEnter();
  int playsBefore = playCalls, stopsBefore = stopCalls;
  pressFor(2300, true);
  check(netRadioCategoryMode() && currentCmd == CMD_RADIO && !pushAndRotate,
        "holding beyond two seconds with encoder movement still opens categories once");
  netRadioShowList(false);
  pressFor(650, true);
  check(netRadioCategoryMode() && currentCmd == CMD_RADIO && !pushAndRotate,
        "0.5 second radio hold opens categories despite encoder movement");
  check(categoryDisplayCursor() == 1, "hold rotation does not move category selection");
  check(playCalls == playsBefore && stopCalls == stopsBefore,
        "releasing radio hold never starts or stops playback");
  pressFor(650, true);
  check(currentCmd == CMD_NONE && !netRadioListMode() && sleepCalls == 0,
        "second short hold exits once without sleep or click on release");

  currentCmd = CMD_RADIO;
  netRadioPageEnter();
  dispatchInput(sampleButton(true));
  now_ms += 60;
  dispatchInput(sampleButton(true));
  now_ms += 100;
  dispatchInput(sampleButton(false));
  now_ms += 60;
  dispatchInput(sampleButton(false));
  check(playCalls == playsBefore + 1 && !netRadioListMode(),
        "ordinary radio tap still starts playback through full dispatch");

  currentCmd = CMD_RADIO;
  netRadioShowList(true);
  check(categoryDisplayCursor() == 1, "all filter is highlighted below Back on filter entry");
  check(renderRadioRow(true, 0) == "< 返回播放页" && renderRadioRow(false, 0) == "< 返回筛选",
        "both list views render Back as the first row");
  check(renderRadioRow(true, 1) == "全部  (3)", "first filter row after Back displays all stations");
  for(int category = 0; category < 3; ++category) {
    check(categoryDisplayCursor() == category + 1, "filter highlight follows encoder");
    clickRadio(true);
    check(netRadioSelectedCategory() == category - 1, "short press opens highlighted filter");
    if(category == 0) {
      check(renderRadioRow(false, 1) == "  Station0", "all filter lists stations from the start");
      check(renderRadioRow(false, 3) == "  Station2", "all filter lists every station");
    } else if(category == 1) {
      check(radioCategoryStationCount(0) == 0, "favourites filter is empty without favourites");
    } else {
      check(renderRadioRow(false, 1) == "  Station0", "recent filter lists the recently played station");
    }
    netRadioCategoryVisible = true;
    doRadioSelection(1);
  }
  check(categoryDisplayCursor() == 4, "filter selection reaches visible Exit row");
  check(renderRadioRow(true, 4) == "! 退出网络电台", "last filter row displays Exit");
  doRadioSelection(1);
  check(categoryDisplayCursor() == 0, "Exit wraps forward to Back");
  doRadioSelection(1);
  check(categoryDisplayCursor() == 1, "Back wraps forward to the all filter");

  // Return from a populated list while stopped and while playing. Neither
  // return step may start/stop a stream, change the station, or alter favourites.
  for(bool playing : {false, true}) {
    active = playing;
    netRadioShowList(true);
    doRadioSelection(2);
    clickRadio(true);
    const int oldSelection = selectedStation, oldCurrent = currentStation;
    const auto oldFavorites = favorites;
    const int oldPlayCalls = playCalls, oldStopCalls = stopCalls;
    doRadioSelection(-1);
    check(netRadioCategoryCursor() == -1 && netRadioCategorySelection() == -1,
          "turning back from first station selects Back");
    pressFor(650);
    check(!netRadioCategoryMode() && favorites == oldFavorites,
          "holding station Back does not toggle a favorite or navigate");
    ButtonTracker::State tap = {};
    tap.wasClicked = true;
    dispatchInput(tap);
    check(netRadioCategoryMode() && netRadioSelectedCategory() == 1,
          "Back returns to the same category through input dispatch");
    doRadioSelection(-3);
    check(categoryDisplayCursor() == 0, "category Back has the first visible row");
    dispatchInput(tap);
    check(!netRadioListMode() && currentCmd == CMD_RADIO,
          "category Back returns to radio home");
    check(active == playing && selectedStation == oldSelection && currentStation == oldCurrent &&
          playCalls == oldPlayCalls && stopCalls == oldStopCalls && favorites == oldFavorites,
          "return navigation leaves playback and favorites unchanged");
  }
  active = false;
  favorites.clear();
  netRadioShowList(true);
  doRadioSelection(1); // 收藏 filter
  clickRadio(true);
  check(netRadioCategoryCursor() == -1, "empty favourites select the only row, Back");
  doRadioSelection(10);
  check(netRadioCategoryCursor() == -1, "rotation in empty favourites stays on Back");
  clickRadio(true);
  check(netRadioCategoryMode(), "empty favourites can return without playing");

  doRadioSelection(-1); // 全部 filter with three stations
  clickRadio(true);
  doRadioSelection(-1);
  doRadioSelection(-1);
  check(netRadioCategoryCursor() == 2, "Back wraps backward to last station");
  doRadioSelection(1);
  check(netRadioCategoryCursor() == -1, "last station wraps forward to Back");
  netRadioShowList(true);

  clickRadio(true); // 全部 filter
  favoriteCalls = 0;
  pressFor(2300);
  check(favoriteCalls == 1 && favorites.size() == 1, "one hold adds one favorite");
  pressFor(2300);
  check(favoriteCalls == 2 && favorites.empty(), "next hold removes favorite once");
  favorites = {0, 1};
  netRadioShowList(true);
  doRadioSelection(1); // 收藏 filter
  clickRadio(true);
  categoryCursor = 1;
  pressFor(2300);
  check(favorites == std::vector<int>{0}, "removing favorite preserves other entries");
  check(netRadioCategoryCursor() == 0 && netRadioCategorySelection() == 0,
        "removing final row keeps a valid cursor");
  pressFor(650);
  check(favorites.empty() && netRadioCategoryCursor() == -1,
        "removing the only favorite selects Back");
  clickRadio(true);
  check(netRadioCategoryMode(), "Back still works after removing the only favorite");

  active = true;
  ampEnabled = true;
  netRadioAnalogMuted = false;
  netRadioPageEnter();
  check(ampEnabled, "HTTP playback remains audible on page entry");
  netRadioPageLeave();
  check(ampEnabled && active, "leaving page preserves network playback");

  currentCmd = CMD_NONE;
  active = true;
  dacPowered = true;
  audio.running = true;
  playState = RADIO_CONNECTING;
  wifiModeIdx = NET_CONNECT;
  audio.failOnLoop = true; // Audio stopped after an HTTP/header/decoder error.
  playbackTick();
  check(playState == RADIO_ERROR && !active && !dacPowered,
        "asynchronous playback failure releases audio path and reports error");
  check(cpuMHz == 80 && ampEnabled, "failure outside radio page restores analog path");
  check(!WiFi.powerSave, "stopping network playback keeps HTTP modem sleep disabled");

  currentCmd = CMD_RADIO;
  active = true;
  dacPowered = true;
  audio.running = true;
  audio.failOnLoop = false;
  audio.eofOnLoop = true;
  playState = RADIO_PLAYING;
  playbackTick();
  check(playState == RADIO_ERROR && !active && !ampEnabled,
        "EOF releases playback but keeps analog silent inside radio page");

  currentStation = 0;
  playCalls = stopCalls = 0;
  netRadioShowList(false);
  clickRadio(true);
  check(playCalls == 1 && stopCalls == 0, "home short press retries after failure");
  netRadioShowList(true);
  clickRadio(true);
  clickRadio(true);
  check(playCalls == 2 && !netRadioListMode(), "selecting failed station retries from list");

  audio.eofOnLoop = false;
  active = true;
  audio.running = true;
  playState = RADIO_CONNECTING;
  playbackTick();
  check(active && playState == RADIO_PLAYING, "healthy buffered playback remains active");

  resetScan();
  active = true;
  AsyncWebServerRequest start;
  start.params = {{"from", "9600"}, {"step", "10"}, {"count", "3"}};
  webApiScan(&start);
  check(start.status == 409 && !sweepBusy(), "HTTP rejects scans during network playback");
  check(!sweepRequest(9600, 10, 3), "scan state machine also rejects active playback");

  resetScan();
  webApiScan(&start);
  check(start.status == 200 && sweepBusy(), "idle radio accepts a valid scan");
  active = true; // Simulate playback taking over before the main loop runs.
  AsyncWebServerRequest stop;
  stop.params = {{"stop", "1"}};
  webApiScan(&stop);
  check(stop.status == 200 && stop.body.find("stopped") != std::string::npos && !sweepBusy(),
        "HTTP cancellation immediately ends a pending scan during playback");
  check(!sweepTickTime() && rx.tunes == 0, "cancelled pending scan never touches receiver");

  resetScan();
  sweepRequest(9600, 10, 3);
  active = true;
  sweepTickTime();
  check(!sweepBusy() && sweepState == SWEEP_STOPPED && rx.tunes == 0,
        "playback takeover terminates pending scan instead of hanging");

  resetScan();
  sweepRequest(9600, 10, 3);
  auto before = rx.frequency;
  check(sweepTickTime() && sweepState == SWEEP_DONE && sweepDone == 3,
        "normal scan collects all points");
  check(rx.frequency == before, "normal scan restores tuned frequency");
  sweepRequest(9700, 10, 3);
  cancelDuringSweep = true;
  sweepTickTime();
  check(sweepState == SWEEP_STOPPED && !sweepBusy() && rx.frequency == before,
        "running scan cancellation restores receiver and releases scanner");

  // Explicit Exit and the existing category hold have the same audio semantics.
  for(auto state : {RADIO_STOPPED, RADIO_CONNECTING, RADIO_PLAYING, RADIO_ERROR}) {
    currentCmd = CMD_RADIO;
    playState = state;
    active = state == RADIO_PLAYING;
    netRadioPageEnter();
    netRadioShowList(true);
    doRadioSelection(radioCategoryCount());
    check(categoryDisplayCursor() == 4, "Exit can be selected with the encoder");
    const int oldStop = stopCalls, oldPlay = playCalls;
    ButtonTracker::State tap = {};
    tap.wasClicked = true;
    dispatchInput(tap);
    check(currentCmd == CMD_NONE && !netRadioListMode() && stopCalls == oldStop + 1 &&
          playCalls == oldPlay, "Exit queues stop even before a pending stream starts");
  }
  currentCmd = CMD_RADIO;
  active = true;
  netRadioPageEnter();
  netRadioShowList(true);
  doRadioSelection(radioCategoryCount());
  stopAccepted = false;
  clickRadio(true);
  check(currentCmd == CMD_RADIO && netRadioCategoryMode(), "failed stop enqueue keeps Exit available for retry");
  stopAccepted = true;
  clickRadio(true);
  check(currentCmd == CMD_NONE, "Exit retries successfully");
  currentCmd = CMD_RADIO;
  netRadioPageEnter();
  netRadioShowList(true);
  const int oldStop = stopCalls;
  pressFor(650);
  check(currentCmd == CMD_NONE && stopCalls == oldStop + 1, "category hold exits and stops once");

  // Feedback uses the debounced hold clock, and disappears on release/consumption.
  ButtonTracker feedback;
  auto initial = feedback.update(true, 0, 500);
  check(initial.holdProgress == 0, "hold starts at zero");
  now_ms += 250;
  auto halfway = feedback.update(true, 0, 500);
  check(halfway.holdProgress == 50 && !halfway.wasLongPressed, "half hold produces 50 percent feedback");
  currentCmd = CMD_RADIO;
  netRadioShowList(false);
  dispatchInput(halfway);
  check(netRadioHoldProgress() == 50, "home displays hold progress through real dispatch");
  auto release = feedback.update(false, 0, 500);
  dispatchInput(release);
  check(netRadioHoldProgress() == 0, "early release clears progress");
  feedback.update(true, 0, 500);
  now_ms += 500;
  auto consumed = feedback.update(true, 0, 500);
  dispatchInput(consumed);
  check(consumed.wasLongPressed && netRadioCategoryMode() && netRadioHoldProgress() == 0,
        "hold opens categories and clears feedback at the threshold");
  now_ms += 500;
  auto held = feedback.update(true, 0, 500);
  check(held.holdProgress == 0 && !held.wasLongPressed, "continued hold never restarts progress");
  favorites.clear();
  doRadioSelection(1); // 收藏 filter is empty, so Back is the only row
  clickRadio(true);
  netRadioUpdateHoldProgress(50);
  check(netRadioHoldProgress() == 0, "station Back has no misleading hold progress");
  currentCmd = CMD_NONE;
  netRadioUpdateHoldProgress(50);
  check(netRadioHoldProgress() == 0, "progress hidden outside network radio");

  // Preserve level-triggered long-press semantics used by light-sleep wakeup.
  ButtonTracker button;
  button.update(true, 0);
  now_ms += 2100;
  check(button.update(true, 0).isLongPressed, "long press level remains available");
  check(button.update(true, 0).isLongPressed, "long press level persists while held");
  button.update(false, 0);
  button.update(true, 0);
  now_ms += 100;
  check(button.update(false, 0).wasClicked, "ordinary clicks still work");
  button.update(true, 0);
  now_ms += 700;
  check(button.update(false, 0).wasShortPressed, "ordinary short presses still work");
  button.update(true, 0, SHORT_PRESS_INTERVAL);
  now_ms += 600;
  auto delayedRelease = button.update(false, 0, SHORT_PRESS_INTERVAL);
  check(delayedRelease.wasLongPressed && !delayedRelease.wasClicked && !delayedRelease.wasShortPressed,
        "radio hold is delivered even if the loop misses the threshold before release");
  check(!button.update(false, 0, SHORT_PRESS_INTERVAL).wasLongPressed,
        "delayed release event is delivered only once");
  button.update(true, 0, SHORT_PRESS_INTERVAL);
  now_ms += 600;
  check(button.update(true, 0, SHORT_PRESS_INTERVAL).wasLongPressed, "radio hold triggers while pressed");
  auto changedThreshold = button.update(false, 0, LONG_PRESS_INTERVAL);
  check(!changedThreshold.wasClicked && !changedThreshold.wasShortPressed && !changedThreshold.wasLongPressed,
        "leaving radio during hold cannot generate a release click with the new threshold");
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
'''


V2_STUBS = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
unsigned long now_ms = 0;
unsigned long millis() { return now_ms; }
enum RadioPlayState { RADIO_STOPPED = 0, RADIO_CONNECTING, RADIO_PLAYING, RADIO_ERROR };
enum NrAction : uint8_t { NR_PLAY, NR_STOP, NR_EXIT };
#define NR_EXIT_TIMEOUT 5000
#define NR_CMD_ACK_MS 120
#define NR_URL_MAX 256
#define NR_RECENT_LIMIT 16
struct String {
  std::string v;
  String() = default;
  String(const char *s) : v(s ? s : "") {}
  String &operator=(const char *s) { v = s ? s : ""; return *this; }
  bool operator==(const char *s) const { return v == (s ? s : ""); }
  const char *c_str() const { return v.c_str(); }
  size_t length() const { return v.size(); }
  char operator[](int i) const { return v[(size_t)i]; }
  bool startsWith(const char *s) const { return v.rfind(s ? s : "", 0) == 0; }
  int indexOf(char c) const { const auto p = v.find(c); return p == std::string::npos ? -1 : (int)p; }
};
struct AsyncWebServerRequest { int status = 0; };
void sendStatus(AsyncWebServerRequest *r, int code = 200) { r->status = code; }
void sendError(AsyncWebServerRequest *r, int code, const char *) { r->status = code; }
static uint32_t revision = 1;
struct NrEntry { int index; char url[256]; };
static std::vector<NrEntry> entries;
static std::vector<uint32_t> recentIds;
static int currentStation = -1, lastSuccessfulStation = -1, selected = 0;
static bool networkMode = false, stopping = false, exiting = false, pending = false;
static uint32_t requested = 0, completed = 0, actionStart = 0;
static String commandError;
static NrAction pendingAction = NR_STOP;
static uint8_t savedAnalogVolume = 0;
static bool savedAnalogMuted = false, analogSaved = false;
static uint32_t lastPlayingId = 0;
static bool pageExitRequested = false;
static bool pageEnterRequested = false;
bool radioPlayAccepted = true;
bool radioPlay(const char *) { return radioPlayAccepted; }
uint8_t volume = 20;
bool mutedFlag = false, radioActiveFlag = false, stopSent = false;
RadioPlayState playState = RADIO_STOPPED;
int stopCalls = 0;
void load() {}
void savePrefs() {}
int nrSelectedStation() { return selected; }
void pushUnique(std::vector<uint32_t> &list, uint32_t id, size_t limit) {
  list.erase(std::remove(list.begin(), list.end(), id), list.end());
  list.insert(list.begin(), id);
  if(list.size() > limit) list.resize(limit);
}
uint32_t hashUrl(const char *) { return 0; }
bool radioActive() { return radioActiveFlag; }
RadioPlayState radioPlayState() { return playState; }
const char *radioLastUrl() { return ""; }
bool radioMuted() { return mutedFlag; }
void radioSetMute(bool value) { mutedFlag = value; }
void radioSetVolume(uint8_t) {}
bool radioStopRequest() { ++stopCalls; stopSent = true; return true; }
'''


V2_TESTS = r'''
int v2Failures = 0, v2Checks = 0;
void v2Check(bool condition, const char *name) {
  ++v2Checks;
  if(!condition) { ++v2Failures; std::printf("FAIL: %s\n", name); }
}
void v2Reset() {
  networkMode = false; stopping = false; exiting = false; pending = false;
  requested = 0; completed = 0; actionStart = now_ms; commandError = "";
  pendingAction = NR_STOP; analogSaved = false; savedAnalogMuted = false;
  radioActiveFlag = false; playState = RADIO_STOPPED; stopSent = false; stopCalls = 0;
  pageExitRequested = false; pageEnterRequested = false; radioPlayAccepted = true;
}
int main() {
  int failures = 0, checks = 0;

  // Failed stream leaves RADIO_ERROR with audio released; exit must still complete.
  v2Reset();
  now_ms = 1000; networkMode = true; analogSaved = true; mutedFlag = true;
  pending = true; stopping = true; exiting = true; pendingAction = NR_EXIT;
  requested = 10; completed = 7; commandError = "stop_timeout"; actionStart = now_ms;
  playState = RADIO_ERROR; pageEnterRequested = true;
  now_ms += NR_CMD_ACK_MS; netRadioV2Tick();
  v2Check(!pending && !stopping && !exiting && !networkMode, "exit completes after stream error");
  v2Check(completed == requested && commandError == "", "exit after stream error clears stale error");
  v2Check(!analogSaved && !mutedFlag, "exit restores analog volume and mute");
  v2Check(netRadioTakePageExit(), "exit requests the device page to return to analog radio");
  v2Check(!netRadioTakePageExit(), "page exit request is consumed once");
  v2Check(!netRadioTakePageEnter(), "exit completion cancels a pending page enter request");

  // Stop must acknowledge a failed stream while keeping network mode.
  v2Reset();
  now_ms = 2000; networkMode = true; pending = true; stopping = true;
  pendingAction = NR_STOP; requested = 4; completed = 2; actionStart = now_ms;
  playState = RADIO_ERROR;
  now_ms += NR_CMD_ACK_MS; netRadioV2Tick();
  v2Check(!pending && !stopping && networkMode, "stop after stream error keeps network mode");
  v2Check(completed == requested && commandError == "", "stop acknowledgement advances completed");
  v2Check(!netRadioTakePageExit(), "stop keeps the device on the network radio page");

  // A stop that never arrives must not latch pending/exiting forever.
  v2Reset();
  now_ms = 3000; networkMode = true; pending = true; stopping = true; exiting = true;
  pendingAction = NR_EXIT; requested = 6; completed = 3; actionStart = now_ms;
  radioActiveFlag = true; playState = RADIO_CONNECTING;
  now_ms += NR_CMD_ACK_MS; netRadioV2Tick();
  v2Check(pending && exiting, "exit waits for stop acknowledgement");
  now_ms += NR_EXIT_TIMEOUT + 1; netRadioV2Tick();
  v2Check(!pending && !stopping && !exiting, "exit timeout unblocks controls");
  v2Check(commandError == "stop_timeout" && completed == requested, "exit timeout reports error and completes");
  v2Check(!netRadioTakePageExit(), "exit timeout with active audio stays on the network page");
  v2Check(stopSent && stopCalls == 1, "exit timeout re-queues stop");

  v2Reset();
  now_ms = 4000; networkMode = true; pending = true; stopping = true;
  pendingAction = NR_STOP; requested = 8; completed = 5; actionStart = now_ms;
  radioActiveFlag = true; playState = RADIO_PLAYING;
  now_ms += NR_EXIT_TIMEOUT + 1; netRadioV2Tick();
  v2Check(!pending && !stopping && commandError == "stop_failed" && completed == requested,
          "stop timeout unblocks controls");

  // A repeated exit request recovers a pending state immediately once audio is gone.
  v2Reset();
  now_ms = 5000; networkMode = true; pending = true; stopping = true; exiting = true;
  requested = 12; completed = 7; commandError = "stop_timeout"; playState = RADIO_ERROR;
  AsyncWebServerRequest req;
  v2Check(v2HandleStopExit(&req, "exit") && req.status == 200, "retry exit returns 200 when stopped");
  v2Check(!pending && !stopping && !exiting && !networkMode && commandError == "",
          "retry exit clears latched state");
  v2Check(requested == 13 && completed == 13, "retry exit keeps counters monotonic");
  v2Check(stopCalls == 0, "retry exit does not queue another stop when already stopped");
  v2Check(netRadioTakePageExit(), "retry exit also requests the device page to return");

  // A Web switch to network radio opens the device's Net Radio playback page.
  v2Reset();
  now_ms = 6000;
  v2Check(startPlayback("https://example.invalid/station"), "web play starts playback");
  v2Check(netRadioTakePageEnter(), "web play requests the device to open the Net Radio page");
  v2Check(!netRadioTakePageEnter(), "page enter request is consumed once");

  v2Reset();
  radioPlayAccepted = false;
  v2Check(!startPlayback("https://example.invalid/station"), "rejected web play fails");
  v2Check(!netRadioTakePageEnter(), "rejected web play does not open the Net Radio page");
  radioPlayAccepted = true;

  // Exiting immediately after a Web play cancels the pending page enter request.
  v2Reset();
  startPlayback("https://example.invalid/station");
  radioActiveFlag = false; playState = RADIO_ERROR;
  AsyncWebServerRequest reqExit;
  v2Check(v2HandleStopExit(&reqExit, "exit") && reqExit.status == 200,
          "exit right after web play returns 200 when stopped");
  v2Check(netRadioTakePageExit(), "exit right after web play requests leaving the page");
  v2Check(!netRadioTakePageEnter(), "exit right after web play cancels the page enter request");

  // Custom stations use indices 100+; lookup and selection must use the stable
  // station index rather than the vector position.
  entries.clear();
  entries.push_back({0, "https://example.invalid/builtin"});
  entries.push_back({100, "https://example.invalid/custom"});
  v2Check(findEntry("https://example.invalid/custom") == 100,
          "URL lookup returns the stable station index");
  v2Check(findEntry("https://example.invalid/missing") == -1, "unknown URL has no station index");
  v2Check(nrStationIndexAt(1) == 100 && nrStationIndexAt(2) == -1,
          "position lookup maps to station index");
  nrSelectStation(100);
  v2Check(nrSelectedStation() == 100, "custom station index can be selected");
  nrSelectStation(999);
  v2Check(nrSelectedStation() == 100, "out-of-range selection clamps to the last station index");
  nrSelectStation(-5);
  v2Check(nrSelectedStation() == 0, "negative selection clamps to the first station index");

  // Bulk import line parsing: "name,url", "name|url", "name<TAB>url" or a bare URL.
  char impName[96], impUrl[256];
  v2Check(nrParseImportLine("中国之声,https://a.example/live.m3u8", impName, sizeof(impName), impUrl, sizeof(impUrl)) &&
          String(impName) == "中国之声" && String(impUrl) == "https://a.example/live.m3u8",
          "import line splits name and url");
  v2Check(nrParseImportLine("  名称 | https://b.example/x  ", impName, sizeof(impName), impUrl, sizeof(impUrl)) &&
          String(impName) == "名称" && String(impUrl) == "https://b.example/x",
          "import line trims around separators");
  v2Check(nrParseImportLine("\thttps://c.example/stream\n", impName, sizeof(impName), impUrl, sizeof(impUrl)) &&
          String(impName) == "c.example" && String(impUrl) == "https://c.example/stream",
          "bare url derives the host name");
  v2Check(nrParseImportLine("https://www.example.org/live", impName, sizeof(impName), impUrl, sizeof(impUrl)) &&
          String(impName) == "example.org", "www prefix is dropped from derived names");
  v2Check(importPrepareStation("  空格名  ", " https://d.example/x ", impName, sizeof(impName), impUrl, sizeof(impUrl)) &&
          String(impName) == "空格名" && String(impUrl) == "https://d.example/x",
          "explicit names are trimmed and kept");
  v2Check(!nrParseImportLine("没有地址", impName, sizeof(impName), impUrl, sizeof(impUrl)),
          "text without an url is rejected");
  v2Check(!nrParseImportLine("名称,https://a.example/x@user", impName, sizeof(impName), impUrl, sizeof(impUrl)),
          "urls with credentials are rejected");
  v2Check(!nrParseImportLine("名称,ftp://a.example/x", impName, sizeof(impName), impUrl, sizeof(impUrl)),
          "non-http urls are rejected");
  const std::string name96(96, 'a');
  const std::string longLine = name96 + ",https://e.example/x";
  v2Check(!nrParseImportLine(longLine.c_str(), impName, sizeof(impName), impUrl, sizeof(impUrl)),
          "names of 96 bytes or more are rejected");
  const std::string name95(95, 'a');
  const std::string okLine = name95 + ",https://e.example/x";
  v2Check(nrParseImportLine(okLine.c_str(), impName, sizeof(impName), impUrl, sizeof(impUrl)) &&
          String(impName) == name95.c_str(), "95-byte names are accepted");

  failures = v2Failures; checks = v2Checks;
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
'''


def v2_source():
    api = read("NetRadioApi.cpp")
    return "\n".join([
        V2_STUBS,
        block(api, "void rememberAnalog()"),
        block(api, "void restoreAnalog()"),
        block(api, "void setPending("),
        block(api, "int findEntry("),
        block(api, "void nrSelectStation("),
        block(api, "bool netRadioTakePageExit("),
        block(api, "bool netRadioTakePageEnter("),
        block(api, "bool startPlayback("),
        block(api, "bool validUrl("),
        block(api, "bool validName("),
        block(api, "bool importSpace("),
        block(api, "void importNameFromUrl("),
        block(api, "bool importPrepareStation("),
        block(api, "bool nrParseImportLine("),
        block(api, "int nrStationIndexAt("),
        block(api, "void netRadioV2Tick()"),
        "bool v2HandleStopExit(AsyncWebServerRequest *request, const String &action) {\n"
        + block(api, '  if(action == "stop" || action == "exit")') + "\n  return false;\n}",
        V2_TESTS,
    ])


def source():
    menu, main, radio, scan = map(read, ("Menu.cpp", "ats-mini.cpp", "Radio.cpp", "Scan.cpp"))
    handler = block(menu, "bool clickHandler(")
    dispatch = main[main.index("  // Block encoder rotation"):main.index("  // Service the network stream")]
    commands = sorted(set(re.findall(r"CMD_[A-Z_]+", handler + dispatch)) | {"CMD_NONE"})
    sample = re.search(r"ButtonTracker::State pb1st = pb1.update\(.*?;", main, re.S).group(0)
    cursor = re.search(r"const int cursor = categories \?.*?;", read("Ui.cpp")).group(0)
    ui = read("Ui.cpp")
    row = ui[ui.index("char row[112];"):ui.index("lv_label_set_text(s_radioRow[i], row);")]
    definitions = "\n".join(re.findall(r"^#define (?:SWEEP_|TUNE_DELAY_|SCAN_POLL_TIME|RADIO_).*",
                                     read("Common.h") + scan + radio, re.M))
    return "\n".join([
        STUBS, "enum { " + ",".join(commands) + " };", definitions,
        read("Radio.h"), read("Button.h"),
        re.sub(r"^#include.*\n", "", read("Button.cpp"), flags=re.M),
        radio[radio.index("enum RadioCommandType"):radio.index("static const RadioCatalogEntry")],
        QUEUE, block(radio, "bool radioActive()"), block(radio, "RadioPlayState radioPlayState()"),
        block(read("Utils.cpp"), "bool muteOn("),
        scan[scan.index("static uint8_t  sweepRSSI"):],
        block(radio, "void enterNetworkAudio("), block(radio, "void leaveNetworkAudio("),
        block(radio, "void executeCommand("), block(radio, "void radioTask("),
        block(radio, "void audio_eof_stream("),
        menu[menu.index("static bool netRadioAnalogMuted"):menu.index("static void clickMenu")],
        menu[menu.index("static void doRadioSelection"):menu.index("static void doSettings")],
        handler,
        "ButtonTracker pb1;",
        "ButtonTracker::State sampleButton(bool down) { buttonDown = down; " + sample + " return pb1st; }",
        "void dispatchInput(ButtonTracker::State pb1st, int16_t encCount = 0) { "
        "int16_t encCountAccel = encCount; " + dispatch + " }",
        "int categoryDisplayCursor() { bool categories = true; " + cursor + " return cursor; }",
        "std::string renderRadioRow(bool categories, int position) { int current = currentStation; "
        + row + " return row; }",
        block(read("Network.cpp"), "static void webApiScan(AsyncWebServerRequest *request)\n{"),
        TESTS,
    ])


if __name__ == "__main__":
    compiler = os.environ.get("CXX") or shutil.which("c++") or shutil.which("clang++")
    if not compiler:
        raise SystemExit("A C++17 compiler is required (set CXX).")
    with tempfile.TemporaryDirectory(prefix="ats-radio-test-") as temporary:
        for name, text in (("radio", source()), ("v2", v2_source())):
            cpp, exe = Path(temporary) / (name + ".cpp"), Path(temporary) / name
            cpp.write_text(text)
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", str(cpp), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
