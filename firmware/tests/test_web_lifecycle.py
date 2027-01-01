#!/usr/bin/env python3
"""Exercise production network lifecycle and route registration with host doubles."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

MAIN = Path(__file__).resolve().parents[1] / 'main'

def block(source, marker):
    start = source.index(marker)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

STUBS = r'''
#include <atomic>
#include <functional>
#include <mutex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <deque>
using String = std::string;
using wifi_mode_t = int;
enum { WIFI_MODE_NULL, WIFI_STA, WIFI_AP, WIFI_AP_STA, WL_CONNECTED = 9 };
enum { NET_OFF, NET_AP_ONLY, NET_AP_CONNECT, NET_CONNECT, NET_SYNC };
enum { HTTP_GET, HTTP_ANY, LISTEN = 10, pdPASS = 1,
       MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4 };
using esp_event_base_t = int;
using esp_event_handler_instance_t = void *;
using esp_err_t = int;
enum { ESP_OK = 0, ESP_EVENT_ANY_ID = -1, WIFI_EVENT = 1, IP_EVENT = 2,
       WIFI_EVENT_STA_CONNECTED = 1, WIFI_EVENT_STA_DISCONNECTED = 2,
       WIFI_EVENT_STA_BEACON_TIMEOUT = 3, IP_EVENT_STA_GOT_IP = 4 };
struct wifi_event_sta_disconnected_t { int reason = 0; };
int eventHandlerRegs = 0;
esp_err_t esp_event_handler_instance_register(esp_event_base_t, int32_t,
    void (*)(void *, esp_event_base_t, int32_t, void *), void *,
    esp_event_handler_instance_t *) { ++eventHandlerRegs; return ESP_OK; }
extern unsigned long now;
int64_t esp_timer_get_time() { return (int64_t)now * 1000; }
using wifi_ps_type_t = int;
enum { WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM };
struct wifi_ap_record_t { int primary = 2, bandwidth = 1, phy_11ax = 0; };
wifi_ps_type_t psMode = WIFI_PS_NONE;
int esp_wifi_get_ps(wifi_ps_type_t *out) { *out = psMode; return ESP_OK; }
int esp_wifi_sta_get_aid(uint16_t *out) { *out = 13; return ESP_OK; }
int esp_wifi_sta_get_ap_info(wifi_ap_record_t *out) { *out = wifi_ap_record_t{}; return ESP_OK; }
struct LwipCounters {
  unsigned recv = 0, drop = 0, xmit = 0, err = 0, memerr = 0, accept = 0;
};
struct { LwipCounters link, ip, icmp, tcp; struct { unsigned err = 0; } mem; } lwip_stats;
unsigned long now = 0;
unsigned long millis() { return now; }
int delayCalls = 0, ntpCalls = 0, clockResets = 0;
void delay(int ms) { ++delayCalls; now += ms; }
void clockReset() { ++clockResets; }
void esp_rom_printf(const char *, ...) {}
size_t heap_caps_get_free_size(int) { return 100000; }
size_t heap_caps_get_minimum_free_size(int) { return 50000; }
size_t heap_caps_get_largest_free_block(int) { return 60000; }
bool active = false, connectOK = true;
bool radioActive() { return active; }
int wifiModeIdx = NET_CONNECT;
struct IPAddress {
  unsigned ip = 0;
  operator bool() const { return ip != 0; }
};
struct Wifi {
  int current = WIFI_MODE_NULL, connected = 0;
  bool powerSave = true, cachedPowerSave = true;
  // Model the pinned Arduino 3.3.5 behavior, including its stale-value bug.
  void setSleep(bool value) {
    if(current == WIFI_STA || current == WIFI_AP_STA) powerSave = cachedPowerSave;
    cachedPowerSave = value;
  }
  int getMode() { return current; }
  void mode(int m) { current = m; powerSave = cachedPowerSave; }
  void disconnect(bool) { connected = 0; }
  void softAPdisconnect(bool) {}
  int status() { return connected; }
  IPAddress gatewayIP() { return {1}; }
  int RSSI() { return -48; }
} WiFi;
struct Mdns { void end() {} void begin(const char *) {} void addService(const char *,const char *,int) {} } MDNS;
struct Ntp { void setUpdateInterval(int) {} } ntpClient;
struct WiFiUdp {
  int beginPacket(IPAddress, int) { return 1; }
  size_t write(uint8_t) { return 1; }
  int endPacket() { return 1; }
} ntpUDP;
int LittleFS = 0;
String loginUsername, loginPassword;
struct AsyncWebServerRequest {
  template<class... T> void send(T...) {}
  bool authenticate(const char *,const char *) { return true; }
  void requestAuthentication() {}
};
using ArMiddlewareNext = std::function<void()>;
struct Server {
  int handlers = 0, listening = 0;
  int beginFailures = 0, beginCalls = 0;
  std::vector<std::string> paths;
  std::function<void(AsyncWebServerRequest *)> middleware;
  template<class F> void on(const char *path,int,F) { ++handlers; paths.push_back(path); }
  Server &serveStatic(const char *path,int,const char *) { ++handlers; paths.push_back(path); return *this; }
  void setDefaultFile(const char *) {}
  template<class F> void onNotFound(F) {}
  template<class F> void addMiddleware(F f) {
    middleware = [f](AsyncWebServerRequest *req) { f(req, []() {}); };
  }
  void begin() { ++beginCalls; if(beginFailures) --beginFailures; else listening = LISTEN; }
  void end() { if(!handlers) { fprintf(stderr,"end called before TCP/IP init\n"); exit(1); } listening = 0; }
  int state() { return listening; }
} server;
String webMemoryPage() { return ""; }
String webConfigPage() { return ""; }
String netDiagnosticsJSON() { return "{}"; }
// USB console maintenance uses IDF's VFS; normal commands retain Arduino Serial.
#define CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG 1
#define ARDUINO_USB_CDC_ON_BOOT 0
enum { USB_OFF, USB_ON, STDIN_FILENO = 0, F_GETFL = 1, F_SETFL = 2, O_NONBLOCK = 4 };
struct Stream {};
struct RemoteState {};
std::deque<char> consoleInput, uartInput;
bool consoleNonblocking = false;
bool usb_serial_jtag_is_driver_installed() { return false; }
int fcntl(int, int op, int flags = 0) {
  if(op == F_SETFL) consoleNonblocking = flags & O_NONBLOCK;
  return 0;
}
int read(int, char *out, int) {
  // The basic IDF USB VFS is nonblocking without the O_NONBLOCK flag.
  if(consoleNonblocking) return -1;
  if(consoleInput.empty()) return -1;
  *out = consoleInput.front(); consoleInput.pop_front(); return 1;
}
struct SerialInput {
  bool available() { return !uartInput.empty(); }
  char read() { char c = uartInput.front(); uartInput.pop_front(); return c; }
} Serial;
std::vector<char> remoteCommands;
int remoteDoCommand(Stream *, RemoteState *, char key) { remoteCommands.push_back(key); return 42; }
template<void (*handler)(AsyncWebServerRequest *)> void webIdle(AsyncWebServerRequest *r) { handler(r); }
struct Task { void (*fn)(void *); void *arg; };
std::vector<Task> tasks;
bool taskFail = false;
int creates = 0;
int xTaskCreatePinnedToCore(void (*fn)(void *),const char *,int,void *arg,int,void *,int) {
  ++creates;
  if(taskFail) return 0;
  tasks.push_back({fn,arg}); return pdPASS;
}
void vTaskDelete(void *) {}
void runTasks() {
  while(!tasks.empty()) { auto t = tasks.front(); tasks.erase(tasks.begin()); t.fn(t.arg); }
}
static bool wifiInitAP() { return true; }
static bool wifiConnect() { WiFi.connected = connectOK ? WL_CONNECTED : 0; return connectOK; }
bool ntpSyncTime() { ++ntpCalls; delay(1000); return false; }
void netInit(uint8_t, bool = true);
void netStop();
void netReconnectAsync();
void ntpSyncAsync();
static void webInit();
'''

TESTS = r'''
int checks = 0;
void check(bool value, const char *why) { ++checks; if(!value) { fprintf(stderr,"FAIL: %s\n",why); exit(1); } }
int main() {
  netInit(NET_CONNECT, false);
  check(server.state() == LISTEN && ntpCalls == 0 && delayCalls == 0,
        "HTTP starts without waiting for NTP, even if time server is down");
  check(server.handlers == 20 && routeRegistrations == 1, "exactly one set of all routes");
  check(!WiFi.powerSave, "HTTP serving disables modem sleep");
  runTasks();
  check(ntpCalls == 1 && server.state() == LISTEN, "failed background sync leaves HTTP online");
  for(int i = 0; i < 100; ++i) {
    netStop();
    check(server.state() != LISTEN && WiFi.getMode() == WIFI_MODE_NULL, "stop closes listener and WiFi");
    const int before = creates;
    for(int j = 0; j < 20; ++j) netReconnectAsync();
    check(creates == before + 1, "duplicate wake reconnects create only one task");
    runTasks();
    check(server.handlers == 20 && routeRegistrations == 1 && server.state() == LISTEN,
          "reconnect keeps route allocation bounded and restores HTTP");
    check(!WiFi.powerSave, "reconnect applies modem sleep policy to the driver");
    check(!reconnecting && !s_ntpSyncing, "task flags clear after completion");
  }
  netReconnectAsync();
  netStop();
  runTasks();
  check(WiFi.getMode() == WIFI_MODE_NULL && server.state() != LISTEN, "stop cancels queued reconnect");
  netReconnectAsync();
  netStop();
  netReconnectAsync();
  runTasks();
  check(server.state() == LISTEN, "new wake refreshes an older canceled queued reconnect");
  taskFail = true;
  netReconnectAsync();
  check(!reconnecting && itIsTimeToWiFi && reconnectFailures == 1, "task creation failure schedules retry");
  taskFail = false;
  now += 3001;
  netTickTime();
  check(reconnecting, "deferred retry starts asynchronously");
  runTasks();
  check(server.state() == LISTEN, "deferred reconnect recovers service");
  taskFail = true;
  ntpSyncAsync();
  check(!s_ntpSyncing, "failed NTP task creation releases guard");
  taskFail = false;
  const int beforeNtp = creates;
  ntpSyncAsync(); ntpSyncAsync();
  check(creates == beforeNtp + 1, "NTP task is single-flight");
  runTasks();
  active = true;
  netStop();
  check(server.state() == LISTEN, "network audio prevents tearing down WiFi");
  active = false;
  connectOK = false;
  netInit(NET_AP_CONNECT, false);
  check(server.state() == LISTEN && WiFi.getMode() == WIFI_AP_STA, "AP service survives failed station connection");
  netInit(NET_AP_ONLY, false);
  check(server.state() == LISTEN && WiFi.getMode() == WIFI_AP, "AP-only serves HTTP without NTP");
  connectOK = true;
  netInit(NET_SYNC, false);
  check(server.state() != LISTEN && WiFi.getMode() == WIFI_MODE_NULL, "sync-only retains disconnect behavior");
  netInit(NET_CONNECT, false); runTasks();
  netReconnectAsync();
  netInit(NET_OFF, false); runTasks();
  check(server.state() != LISTEN && WiFi.getMode() == WIFI_MODE_NULL, "explicit off invalidates pending reconnect");
  check(server.handlers == 20 && routeRegistrations == 1, "mode changes never duplicate handlers");
  server.beginFailures = 2;
  netInit(NET_CONNECT, false); runTasks();
  check(server.state() != LISTEN && webStartFailures == 1, "failed listener start is observable");
  const int beginCalls = server.beginCalls;
  netTickTime();
  check(server.beginCalls == beginCalls, "listener retries are rate limited");
  now += 3001; netTickTime();
  check(server.state() != LISTEN && webStartFailures == 2, "failed listener retry remains scheduled");
  now += 3001; netTickTime();
  check(server.state() == LISTEN && routeRegistrations == 1 && server.handlers == 20,
        "listener retry recovers without allocating more routes");
  netStop(); now += 3001; netTickTime();
  check(server.state() != LISTEN, "network stop cancels listener retries");
  Stream stream; RemoteState remote;
  check(serialDoCommand(&stream, &remote, USB_OFF) == 0 && !consoleNonblocking,
        "empty console is polled without blocking the main loop");
  uartInput.push_back('R');
  check(serialDoCommand(&stream, &remote, USB_OFF) == 0 && remoteCommands.empty(),
        "disabled UART receiver commands remain disabled");
  for(char key : {'?', '!'}) {
    uartInput.push_back(key);
    check(serialDoCommand(&stream, &remote, USB_OFF) == 42 && remoteCommands.back() == key,
          "UART maintenance remains available with USB control disabled");
  }
  uartInput.push_back('R');
  check(serialDoCommand(&stream, &remote, USB_ON) == 42 && remoteCommands.back() == 'R',
        "enabled UART receiver controls retain their dispatch");
  const auto remoteCount = remoteCommands.size();
  const int tasksBeforeConsole = creates;
  consoleInput.push_back('R');
  serialDoCommand(&stream, &remote, USB_OFF);
  check(remoteCommands.size() == remoteCount && creates == tasksBeforeConsole,
        "USB console does not enable receiver controls");
  consoleInput.push_back('?');
  serialDoCommand(&stream, &remote, USB_OFF);
  check(creates == tasksBeforeConsole, "USB diagnostics do not reconnect networking");
  consoleInput.push_back('!');
  serialDoCommand(&stream, &remote, USB_OFF);
  check(creates == tasksBeforeConsole + 1 && reconnecting,
        "USB console reconnect works independently of Arduino UART and USB mode");
  runTasks();
  // Simulate web-client polling and verify uplink keepalive + HTTP watchdog.
  now += 1000;
  const unsigned reqBefore = httpRequestCount.load();
  server.middleware(nullptr);
  check(httpRequestCount == reqBefore + 1 && httpLastMs == now &&
        httpActiveUntil == now + 600000,
        "HTTP middleware records an active web client");
  const unsigned kaBefore = kaOk.load(), wdBefore = wdReconnects.load();
  const int createsBeforeKa = creates;
  now += 5000; netTickTime();
  check(kaOk == kaBefore + 1 && kaFail == 0 && wdReconnects == wdBefore &&
        creates == createsBeforeKa,
        "active web client sends 5s uplink UDP keepalive without reconnecting");
  now += 30001; netTickTime();
  check(wdReconnects == wdBefore + 1 && reconnecting && creates == createsBeforeKa + 1,
        "30s HTTP silence while web client active triggers watchdog reconnect");
  runTasks();
  const unsigned wdAfter = wdReconnects.load();
  now += 1000; netTickTime();
  check(wdReconnects == wdAfter, "watchdog reconnect is rate limited to 45s");
  const unsigned kaIdle = kaOk.load();
  httpActiveUntil = 0;
  now += 60000; netTickTime();
  check(kaOk == kaIdle && wdReconnects == wdAfter,
        "idle device sends no keepalive and triggers no watchdog");
  printf("%d checks, 0 failures\n", checks);
}
'''

def main():
    s = (MAIN / 'Network.cpp').read_text()
    handlers = sorted(set(re.findall(r'static void (webApi\w+|webSetConfig)\(AsyncWebServerRequest', s)))
    state = s[s.index('static std::atomic<bool> itIsTimeToWiFi'):s.index('// Settings')]
    declarations = '\n'.join('static void '+h+'(AsyncWebServerRequest *) {}' for h in handlers)
    functions = '\n'.join(block(s, marker) for marker in (
        'static const char *netPsName(', 'static void netDiagTick()',
        'void netRequestConnect()', 'void netTickTime()', 'static void netReconnectTask(',
        'void netReconnectAsync()', 'static void ntpSyncTask(', 'void ntpSyncAsync()',
        'void netStop()', 'void netInit(', 'static void webStart()', 'static void webInit()\n{'))
    serial_function = block((MAIN / 'Remote.cpp').read_text(), 'int serialDoCommand(')
    code = STUBS + '\n#define CONNECT_TIME 3000\n' + state + declarations + functions + serial_function + TESTS
    with tempfile.TemporaryDirectory(prefix='ats-web-test-') as tmp:
        source, binary = Path(tmp)/'web.cpp', Path(tmp)/'web-test'
        source.write_text(code)
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-pthread', str(source), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)

if __name__ == '__main__':
    main()
