#include "Common.h"
#include "Storage.h"
#include "Themes.h"
#include "Utils.h"
#include "Menu.h"
#include "Draw.h"
#include "Ui.h"
#include "Radio.h"
#include "RadioCatalog.h"
#include "NetRadioApi.h"

#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiUdp.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <NTPClient.h>
#include <ESPmDNS.h>
#include <memory>
#include <atomic>
#include <mutex>
#include "esp_heap_caps.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include <lwip/stats.h>

#define CONNECT_TIME  3000  // Time of inactivity to start connecting WiFi

WiFiMulti wifiMulti;

//
// Access Point (AP) mode settings
//
static const char *apSSID    = RECEIVER_NAME;
static const char *apPWD     = 0;       // No password
static const int   apChannel = 10;      // WiFi channel number (1..13)
static const bool  apHideMe  = false;   // TRUE: disable SSID broadcast
static const int   apClients = 3;       // Maximum simultaneous connected clients

static uint16_t ajaxInterval = 2500;

static std::atomic<bool> itIsTimeToWiFi{false}; // TRUE: Need to connect to WiFi
static std::atomic<uint32_t> connectTime{0};

// Serialize lifecycle changes and NTP socket access across loop/wake tasks.
static std::recursive_mutex networkMutex;
static std::atomic<bool> reconnecting{false}, s_ntpSyncing{false};
static std::atomic<uint32_t> networkGeneration{0}, networkInitCount{0};
static std::atomic<uint32_t> reconnectGeneration{0};
static std::atomic<uint32_t> reconnectFailures{0}, webStarts{0}, routeRegistrations{0};
static std::atomic<bool> webWanted{false};
static std::atomic<uint32_t> webRetryTime{0}, webStartFailures{0};

// Low-overhead USB console diagnostics: HTTP may be unreachable while Wi-Fi and the
// listener are still alive, so these counters never depend on network I/O.
static std::atomic<uint32_t> netTickCount{0}, httpRequestCount{0}, wifiEventCount{0};
static uint32_t netStatTime = 0;
static bool netEventsRegistered = false;

// Recover a stalled Wi-Fi unicast path only while a web client is actively using the device.
static std::atomic<uint32_t> httpLastMs{0}, httpActiveUntil{0}, wdLastTryMs{0}, wdReconnects{0};
// Experimental STA->AP unicast keepalive while a web client is active.
static uint32_t netKeepaliveMs = 0;
static std::atomic<uint32_t> kaOk{0}, kaFail{0};

static void netWifiEventHandler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
  (void)arg;
  ++wifiEventCount;
  const unsigned t = (unsigned)(esp_timer_get_time() / 1000);
  if(base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)data;
    esp_rom_printf("[netev] t=%u STA_DISCONNECTED reason=%d\n", t, ev ? (int)ev->reason : -1);
  } else if(base == WIFI_EVENT && id == WIFI_EVENT_STA_BEACON_TIMEOUT) {
    esp_rom_printf("[netev] t=%u STA_BEACON_TIMEOUT\n", t);
  } else if(base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
    esp_rom_printf("[netev] t=%u STA_CONNECTED\n", t);
  } else if(base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    esp_rom_printf("[netev] t=%u STA_GOT_IP\n", t);
  } else {
    esp_rom_printf("[netev] t=%u event=%d\n", t, (int)id);
  }
}

// Settings
String loginUsername = "";
String loginPassword = "";

// AsyncWebServer object on port 80
AsyncWebServer server(80);

static const char *netPsName(wifi_ps_type_t ps)
{
  switch(ps) {
    case WIFI_PS_NONE: return "none";
    case WIFI_PS_MIN_MODEM: return "min";
    case WIFI_PS_MAX_MODEM: return "max";
    default: return "?";
  }
}

static void netDiagTick()
{
  const uint32_t now = millis();
  if(now - netStatTime < 5000) return;
  netStatTime = now;
  wifi_ps_type_t ps = WIFI_PS_NONE;
  esp_wifi_get_ps(&ps);
  uint16_t aid = 0;
  esp_wifi_sta_get_aid(&aid);
  wifi_ap_record_t ap;
  const bool apOk = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  esp_rom_printf("[netstat] t=%u ticks=%u http=%u ev=%u wifi=%d rssi=%d listen=%d init=%u "
    "link(r=%u,d=%u) ip(r=%u,d=%u) icmp(r=%u,d=%u) tcp(r=%u,x=%u,e=%u,me=%u) heap=%u/%u "
    "ps=%s aid=%u ch=%u bw=%u ax=%d ka=%u/%u wd=%u\n",
    (unsigned)now, (unsigned)netTickCount.load(), (unsigned)httpRequestCount.load(),
    (unsigned)wifiEventCount.load(), WiFi.status() == WL_CONNECTED ? 2 : -1,
    (int)WiFi.RSSI(), server.state() == LISTEN ? 1 : 0, (unsigned)networkInitCount.load(),
    (unsigned)lwip_stats.link.recv, (unsigned)lwip_stats.link.drop,
    (unsigned)lwip_stats.ip.recv, (unsigned)lwip_stats.ip.drop,
    (unsigned)lwip_stats.icmp.recv, (unsigned)lwip_stats.icmp.drop,
    (unsigned)lwip_stats.tcp.recv, (unsigned)lwip_stats.tcp.xmit,
    (unsigned)lwip_stats.tcp.err, (unsigned)lwip_stats.tcp.memerr,
    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
    netPsName(ps), (unsigned)aid, apOk ? (unsigned)ap.primary : 0,
    apOk ? (unsigned)ap.bandwidth : 0, apOk ? (int)ap.phy_11ax : -1,
    (unsigned)kaOk.load(), (unsigned)kaFail.load(), (unsigned)wdReconnects.load());
}

// NTP Client to get time
WiFiUDP ntpUDP;
NTPClient ntpClient(ntpUDP, "pool.ntp.org");

static bool wifiInitAP();
static bool wifiConnect();
static void webInit();

static void webSetConfig(AsyncWebServerRequest *request);

static const String webInputField(const String &name, const String &value, bool pass = false);
static const String webStyleSheet();
static const String webPage(const String &body);
static const String webUtcOffsetSelector();
static const String webThemeSelector();
static const String webRadioPage();
static const String webMemoryPage();
static const String webConfigPage();
static String webGetStatusJSON();
static void webApiStatus(AsyncWebServerRequest *request);
static void webApiRadio(AsyncWebServerRequest *request);
static void webApiSeek(AsyncWebServerRequest *request);
static void webApiScan(AsyncWebServerRequest *request);
static void webApiScreenshot(AsyncWebServerRequest *request);

// Controls are refused while a spectrum sweep owns the chip
template<void (*handler)(AsyncWebServerRequest *)>
static void webIdle(AsyncWebServerRequest *request)
{
  if(sweepBusy()) request->send(409, "application/json", "{\"error\":\"收音机正在扫描\"}");
  else if(radioActive()) request->send(409, "application/json", "{\"error\":\"网络电台正在播放\"}");
  else handler(request);
}
static void webApiTune(AsyncWebServerRequest *request);
static void webApiMode(AsyncWebServerRequest *request);
static void webApiBand(AsyncWebServerRequest *request);
static void webApiVolume(AsyncWebServerRequest *request);
static void webApiBandwidth(AsyncWebServerRequest *request);
static void webApiMemory(AsyncWebServerRequest *request);
static void webApiSet(AsyncWebServerRequest *request);
static void webApiAutoscan(AsyncWebServerRequest *request);

//
// Delayed WiFi connection
//
void netRequestConnect()
{
  connectTime = millis();
  itIsTimeToWiFi = true;
}

void netTickTime()
{
  ++netTickCount;
  netDiagTick();
  // A stalled AP<->STA unicast path can freeze all HTTP requests while Wi-Fi stays
  // "connected" and the listener stays alive. Reconnect only when a web client was
  // recently active, no request has arrived for 30s, and audio streaming is idle.
  const uint32_t now = millis();
  if(webWanted && httpLastMs.load() && now < httpActiveUntil.load() &&
     (now - httpLastMs.load()) > 30000 && (now - wdLastTryMs.load()) > 45000 &&
     WiFi.status() == WL_CONNECTED && !reconnecting && !radioActive())
  {
    wdLastTryMs = now;
    ++wdReconnects;
    esp_rom_printf("[netwd] t=%u noHttp=%u activeLeft=%u count=%u reconnect\n",
      (unsigned)now, (unsigned)(now - httpLastMs.load()),
      (unsigned)(httpActiveUntil.load() - now), (unsigned)wdReconnects.load());
    netReconnectAsync();
  }
  // Experimental STA->AP unicast keepalive: test whether the AP stops
  // delivering downlink unicast after a period without uplink unicast traffic.
  if(webWanted && WiFi.status() == WL_CONNECTED && now < httpActiveUntil.load() &&
     (now - netKeepaliveMs) >= 5000)
  {
    netKeepaliveMs = now;
    IPAddress gw = WiFi.gatewayIP();
    if(gw) {
      std::unique_lock<std::recursive_mutex> lock(networkMutex, std::try_to_lock);
      if(lock.owns_lock()) {
        if(ntpUDP.beginPacket(gw, 9)) {
          ntpUDP.write(0);
          if(ntpUDP.endPacket() == 1) ++kaOk;
          else ++kaFail;
        } else ++kaFail;
      }
    }
  }
  // Connect to WiFi if requested
  if(itIsTimeToWiFi && ((millis() - connectTime) > CONNECT_TIME))
  {
    netReconnectAsync();
  }
  if(webWanted && millis() - webRetryTime.load() > CONNECT_TIME) {
    std::unique_lock<std::recursive_mutex> lock(networkMutex, std::try_to_lock);
    if(lock.owns_lock() && webWanted) {
      webRetryTime = millis();
      if(server.state() != LISTEN)
        webInit(); // Retry a transient bind/allocation failure without cycling Wi-Fi.
    }
  }
}

// Reconnect WiFi in a one-shot background task so the blocking netInit() (which waits for the
// association) does NOT stall the main loop — used on wake from light-sleep, where a loop-side
// netInit made the encoder freeze for a couple of seconds while WiFi came up.
static void netReconnectTask(void *arg)
{
  {
    std::lock_guard<std::recursive_mutex> lock(networkMutex);
    // A later stop or explicit mode change cancels a queued wake reconnect.
    if(networkGeneration.load() == reconnectGeneration.load())
      netInit(wifiModeIdx, false);
    reconnecting = false;
  }
  vTaskDelete(NULL);
}

void netReconnectAsync()
{
  itIsTimeToWiFi = false;   // don't also let netTickTime() fire a loop-side netInit
  reconnectGeneration = networkGeneration.load();
  if(reconnecting.exchange(true)) return;
  if(xTaskCreatePinnedToCore(netReconnectTask, "netReconn", 8192, NULL, 1, NULL, 0) != pdPASS) {
    reconnecting = false;
    ++reconnectFailures;
    netRequestConnect(); // Retry later rather than silently losing wake connectivity.
  }
}

// Periodic NTP sync, offloaded so the UDP round-trip doesn't briefly stall the loop.
static void ntpSyncTask(void *arg)
{
  ntpSyncTime();
  s_ntpSyncing = false;
  vTaskDelete(NULL);
}

void ntpSyncAsync()
{
  if(s_ntpSyncing.exchange(true)) return;
  if(xTaskCreatePinnedToCore(ntpSyncTask, "ntpSync", 4096, NULL, 1, NULL, 0) != pdPASS)
    s_ntpSyncing = false;
}

//
// Get current connection status
// (-1 - not connected, 0 - disabled, 1 - connected, 2 - connected to network)
//
int8_t getWiFiStatus()
{
  wifi_mode_t mode = WiFi.getMode();

  switch(mode)
  {
    case WIFI_MODE_NULL:
      return(0);
    case WIFI_AP:
      return(WiFi.softAPgetStationNum()? 1 : -1);
    case WIFI_STA:
      return(WiFi.status()==WL_CONNECTED? 2 : -1);
    case WIFI_AP_STA:
      return((WiFi.status()==WL_CONNECTED)? 2 : WiFi.softAPgetStationNum()? 1 : -1);
    default:
      return(-1);
  }
}

char *getWiFiIPAddress()
{
  static char ip[16];
  return strcpy(ip, WiFi.status()==WL_CONNECTED ? WiFi.localIP().toString().c_str() : "");
}

//
// Stop WiFi hardware
//
void netStop()
{
  std::lock_guard<std::recursive_mutex> lock(networkMutex);
  ++networkGeneration;
  itIsTimeToWiFi = false;
  // Do not tear down WiFi underneath an active stream. Light-sleep stops radio first.
  if(radioActive()) return;
  webWanted = false;
  wifi_mode_t mode = WiFi.getMode();

  // AsyncTCP end() needs the TCP/IP task even if there is no listener yet.
  // The initial netInit calls here before WiFi has ever initialized that task.
  if(routeRegistrations.load()) server.end();
  MDNS.end();

  // If network connection up, shut it down
  if((mode==WIFI_STA) || (mode==WIFI_AP_STA))
    WiFi.disconnect(true);

  // If access point up, shut it down
  if((mode==WIFI_AP) || (mode==WIFI_AP_STA))
    WiFi.softAPdisconnect(true);

  WiFi.mode(WIFI_MODE_NULL);
}

//
// Initialize WiFi network and services
//
void netInit(uint8_t netMode, bool showStatus)
{
  std::lock_guard<std::recursive_mutex> lock(networkMutex);
  ++networkInitCount;
  if(!netEventsRegistered) {
    esp_event_handler_instance_t wifiInst = NULL, ipInst = NULL;
    esp_err_t err1 = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
      netWifiEventHandler, NULL, &wifiInst);
    esp_err_t err2 = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
      netWifiEventHandler, NULL, &ipInst);
    netEventsRegistered = (err1 == ESP_OK && err2 == ESP_OK);
    esp_rom_printf("[netev] handlers=%d err=%d/%d\n", (int)netEventsRegistered, (int)err1, (int)err2);
  }
  if(radioActive()) return;
  // Always disable WiFi first
  netStop();
  // Configure before starting STA: Arduino 3.3.5 setSleep() applies the previous
  // cached value when STA is already running. STA startup applies this new value.
  WiFi.setSleep(netMode == NET_OFF || netMode == NET_SYNC);

  switch(netMode)
  {
    case NET_OFF:
      // Do not initialize WiFi if disabled
      return;
    case NET_AP_ONLY:
      // Start WiFi access point if requested
      WiFi.mode(WIFI_AP);
      // Let user see connection status if successful
      if(wifiInitAP() && showStatus) delay(2000);
      break;
    case NET_AP_CONNECT:
      // Start WiFi access point if requested
      WiFi.mode(WIFI_AP_STA);
      // Let user see connection status if successful
      if(wifiInitAP() && showStatus) delay(2000);
      break;
    default:
      // No access point
      WiFi.mode(WIFI_STA);
      break;
  }

  const bool connected = netMode > NET_AP_ONLY && wifiConnect();
  ntpClient.setUpdateInterval(5*60*1000);

  // Sync-only deliberately has no Web service and disconnects after synchronizing.
  if(netMode == NET_SYNC) {
    if(connected) {
      for(int j = 0; j < 10; ++j) {
        if(ntpSyncTime()) break;
        delay(500);
      }
    }
    netStop();
    return;
  }

  // Bring HTTP online before any NTP/DNS wait. Failed time sync must not gate HTTP.
  webWanted = true;
  webInit();
  MDNS.begin("atsmini");
  MDNS.addService("http", "tcp", 80);
  if(connected) ntpSyncAsync();
  esp_rom_printf("[web] init=%u routes=%u starts=%u listening=%d heap=%u largest=%u\n",
    (unsigned)networkInitCount.load(), (unsigned)routeRegistrations.load(),
    (unsigned)webStarts.load(), server.state() == LISTEN,
    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

//
// Returns TRUE if NTP time is available
//
bool ntpIsAvailable()
{
  return(ntpClient.isTimeSet());
}

//
// Update NTP time and synchronize clock with NTP time
//
bool ntpSyncTime()
{
  std::lock_guard<std::recursive_mutex> lock(networkMutex);
  if(WiFi.status()==WL_CONNECTED)
  {
    ntpClient.update();

    if(ntpClient.isTimeSet())
      return(clockSet(
        ntpClient.getHours(),
        ntpClient.getMinutes(),
        ntpClient.getSeconds()
      ));
  }
  return(false);
}

//
// Initialize WiFi access point (AP)
//
static bool wifiInitAP()
{
  // These are our own access point (AP) addresses
  IPAddress ip(10, 1, 1, 1);
  IPAddress gateway(10, 1, 1, 1);
  IPAddress subnet(255, 255, 255, 0);

  // Start as access point (AP)
  WiFi.softAP(apSSID, apPWD, apChannel, apHideMe, apClients);
  WiFi.softAPConfig(ip, gateway, subnet);

  drawScreen(
    ("使用热点 " + String(apSSID)).c_str(),
    ("IP： " + WiFi.softAPIP().toString() + " or atsmini.local").c_str()
  );

  ajaxInterval = 2500;
  return(true);
}

//
// Connect to a WiFi network
//
static bool wifiConnect()
{
  Preferences networkPrefs;
  String status = "正在连接 WiFi...";

  // Clean credentials
  wifiMulti.APlistClean();

  // Get the preferences
  networkPrefs.begin("network", true, STORAGE_PARTITION);
  loginUsername = networkPrefs.getString("loginusername", "");
  loginPassword = networkPrefs.getString("loginpassword", "");

  // Try connecting to known WiFi networks
  for(int j=0 ; (j<3) ; j++)
  {
    char nameSSID[16], namePASS[16];
    sprintf(nameSSID, "wifissid%d", j+1);
    sprintf(namePASS, "wifipass%d", j+1);

    String ssid = networkPrefs.getString(nameSSID, "");
    String password = networkPrefs.getString(namePASS, "");

    if(ssid != "")
      wifiMulti.addAP(ssid.c_str(), password.c_str());
  }

  // Done with preferences
  networkPrefs.end();

  drawScreen(status.c_str());

  // If failed connecting to WiFi network...
  if (wifiMulti.run() != WL_CONNECTED)
  {
    // WiFi connection failed
    drawScreen(status.c_str(), "WiFi 未连接");
    // Done
    return(false);
  }
  else
  {
    // WiFi connection succeeded
    drawScreen(
      ("已连接 WiFi（" + WiFi.SSID() + "）").c_str(),
      ("IP： " + WiFi.localIP().toString() + " or atsmini.local").c_str()
    );
    // Done
    ajaxInterval = 1000;
    return(true);
  }
}

//
// Initialize internal web server
//
static void webStart()
{
  server.begin();
  webRetryTime = millis();
  if(server.state() == LISTEN) ++webStarts;
  else ++webStartFailures;
}

static void webInit()
{
  // Handler ownership lasts for the server lifetime, across end()/begin().
  // Never append another set on Wi-Fi mode changes or sleep/wake.
  static bool registered = false;
  if(registered) {
    webStart();
    return;
  }
  // Count every HTTP request that actually reaches the server and keep the
  // web-client active window fresh for the stalled-unicast watchdog.
  server.addMiddleware([](AsyncWebServerRequest *request, ArMiddlewareNext next) {
    const uint32_t now = millis();
    ++httpRequestCount;
    httpLastMs = now;
    httpActiveUntil = now + 600000;
    next();
  });
  server.on("/memory", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    request->send(200, "text/html", webMemoryPage());
  });

  server.on("/config", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    if(loginUsername != "" && loginPassword != "")
      if(!request->authenticate(loginUsername.c_str(), loginPassword.c_str()))
        return request->requestAuthentication();
    request->send(200, "text/html", webConfigPage());
  });

  // API endpoint: GET /api/status
  server.on("/api/status", HTTP_GET, webApiStatus);
  server.on("/api/diagnostics", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "application/json", netDiagnosticsJSON());
  });
  server.on("/api/radio", HTTP_ANY, webApiRadio);

  // API endpoint: GET/POST /api/seek
  server.on("/api/seek", HTTP_ANY, webIdle<webApiSeek>);
  server.on("/api/scan", HTTP_ANY, webApiScan);
  server.on("/api/screenshot", HTTP_GET, webApiScreenshot);

  // Control API (ats-mini-pro)
  server.on("/api/tune",      HTTP_ANY, webIdle<webApiTune>);
  server.on("/api/mode",      HTTP_ANY, webIdle<webApiMode>);
  server.on("/api/band",      HTTP_ANY, webIdle<webApiBand>);
  server.on("/api/volume",    HTTP_ANY, webApiVolume);
  server.on("/api/bandwidth", HTTP_ANY, webIdle<webApiBandwidth>);
  server.on("/api/memory",    HTTP_ANY, webApiMemory);
  server.on("/api/set",       HTTP_ANY, webIdle<webApiSet>);
  server.on("/api/autoscan",  HTTP_ANY, webIdle<webApiAutoscan>);

  // Agent / MCP helper page + the skill file (both live in LittleFS).
  server.on("/mcp", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    request->send(LittleFS, "/mcp.html", "text/html");
  });
  server.on("/SKILL.md", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    request->send(LittleFS, "/SKILL.md", "text/plain; charset=utf-8");
  });

  // Serve the LVGL-era web UI from LittleFS (index.html / style.css / app.js). Registered
  // after the /api and /config routes so those specific handlers win; this catches "/" and
  // the static assets. Replaces the old built-in webRadioPage().
  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

  server.onNotFound([] (AsyncWebServerRequest *request) {
    request->send(404, "text/plain", "未找到");
  });

  // This method saves configuration form contents
  server.on("/setconfig", HTTP_ANY, webSetConfig);

  registered = true;
  ++routeRegistrations;
  // Start web server; begin can be retried without rebuilding the handler table.
  webStart();
}

void webSetConfig(AsyncWebServerRequest *request)
{
  Preferences networkPrefs;
  uint32_t prefsSave = 0;

  // Start modifying preferences
  networkPrefs.begin("network", false, STORAGE_PARTITION);

  // Save user name and password
  if(request->hasParam("username", true) && request->hasParam("password", true))
  {
    loginUsername = request->getParam("username", true)->value();
    loginPassword = request->getParam("password", true)->value();

    networkPrefs.putString("loginusername", loginUsername);
    networkPrefs.putString("loginpassword", loginPassword);
  }

  // Save SSIDs and their passwords
  bool haveSSID = false;
  for(int j=0 ; j<3 ; j++)
  {
    char nameSSID[16], namePASS[16];

    sprintf(nameSSID, "wifissid%d", j+1);
    sprintf(namePASS, "wifipass%d", j+1);

    if(request->hasParam(nameSSID, true) && request->hasParam(namePASS, true))
    {
      String ssid = request->getParam(nameSSID, true)->value();
      String pass = request->getParam(namePASS, true)->value();
      networkPrefs.putString(nameSSID, ssid);
      networkPrefs.putString(namePASS, pass);
      haveSSID |= ssid != "" && pass != "";
    }
  }

  // Save time zone
  if(request->hasParam("utcoffset", true))
  {
    String utcOffset = request->getParam("utcoffset", true)->value();
    utcOffsetIdx = utcOffset.toInt();
    clockRefreshTime();
    prefsSave |= SAVE_SETTINGS;
  }

  // Save theme
  if(request->hasParam("theme", true))
  {
    String theme = request->getParam("theme", true)->value();
    themeIdx = theme.toInt();
    prefsSave |= SAVE_SETTINGS;
  }

  // Save scroll direction and menu zoom
  scrollDirection = request->hasParam("scroll", true)? -1 : 1;
  zoomMenu        = request->hasParam("zoom", true);
  prefsSave |= SAVE_SETTINGS;

  // Done with the preferences
  networkPrefs.end();

  // Save preferences immediately
  prefsRequestSave(prefsSave, true);

  // Show config page again
  request->redirect("/config");

  // If we are currently in AP mode, and infrastructure mode requested,
  // and there is at least one SSID / PASS pair, request network connection
  if(haveSSID && (wifiModeIdx>NET_AP_ONLY) && (WiFi.status()!=WL_CONNECTED))
    netRequestConnect();
}

static const String webInputField(const String &name, const String &value, bool pass)
{
  String newValue(value);

  newValue.replace("\"", "&quot;");
  newValue.replace("'", "&apos;");

  return(
    "<INPUT TYPE='" + String(pass? "PASSWORD":"TEXT") + "' NAME='" +
    name + "' VALUE='" + newValue + "'>"
  );
}

static const String webStyleSheet()
{
  // Dark theme matching the LittleFS-served main UI (/style.css palette).
  return
"BODY{margin:0;padding:26px 12px;background:#070b12;color:#eaf2ff;"
  "font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;}"
"H1{text-align:center;color:#2fe0ff;font-weight:600;letter-spacing:1px;}"
"A{color:#2fe0ff;text-decoration:none;}"
"A:hover{text-decoration:underline;}"
"TABLE{width:100%;max-width:560px;border:0;margin:16px auto;"
  "border-collapse:separate;border-spacing:0 6px;}"
"TH,TD{padding:0.55em 0.7em;}"
"TH.HEADING{background:#1b2736;color:#2fe0ff;text-align:center;"
  "border-radius:8px;letter-spacing:1px;font-size:0.95em;}"
"TD.LABEL{text-align:right;color:#b8c8db;width:40%;}"
"INPUT[type=text],INPUT[type=password],SELECT{width:95%;padding:0.5em;"
  "background:#10202e;color:#eaf2ff;border:1px solid rgba(255,255,255,0.15);"
  "border-radius:6px;box-sizing:border-box;}"
"INPUT[type=submit]{width:60%;padding:0.6em 0;background:#2fe0ff;color:#061018;"
  "border:none;border-radius:8px;font-weight:600;letter-spacing:1px;cursor:pointer;}"
"INPUT[type=submit]:hover{background:#66ecff;}"
"INPUT[type=checkbox]{width:18px;height:18px;accent-color:#2fe0ff;}"
".CENTER{text-align:center;}"
;
}

static const String webPage(const String &body)
{
  return
"<!DOCTYPE HTML>"
"<HTML>"
"<HEAD>"
  "<META CHARSET='UTF-8'>"
  "<META NAME='viewport' CONTENT='width=device-width, initial-scale=1.0'>"
  "<TITLE>ATS-Mini 配置</TITLE>"
  "<STYLE>" + webStyleSheet() + "</STYLE>"
"</HEAD>"
"<BODY STYLE='font-family: sans-serif;'>" + body + "</BODY>"
"</HTML>"
;
}

static const String webUtcOffsetSelector()
{
  String result = "";

  for(int i=0 ; i<getTotalUTCOffsets(); i++)
  {
    char text[64];

    sprintf(text,
      "<OPTION VALUE='%d'%s>%s</OPTION>",
      i, utcOffsetIdx==i? " SELECTED":"",
      utcOffsets[i].desc
    );

    result += text;
  }

  return(result);
}

static const String webThemeSelector()
{
  String result = "";

  for(int i=0 ; i<getTotalThemes(); i++)
  {
    char text[64];

    sprintf(text,
      "<OPTION VALUE='%d'%s>%s</OPTION>",
       i, themeIdx==i? " SELECTED":"", theme[i].name
    );

    result += text;
  }

  return(result);
}

static const String webRadioPage()
{
  String ip = "";
  String ssid = "";
  String freq = currentMode == FM?
    String(currentFrequency / 100.0) + "MHz "
  : String(currentFrequency + currentBFO / 1000.0) + "kHz ";

  if(WiFi.status()==WL_CONNECTED)
  {
    ip = WiFi.localIP().toString();
    ssid = WiFi.SSID();
  }
  else
  {
    ip = WiFi.softAPIP().toString();
    ssid = String(apSSID);
  }

  return webPage(
"<H1>ATS-Mini 便携收音机</H1>"
"<P ALIGN='CENTER'>"
  "<A HREF='/memory'>存储</A>&nbsp;|&nbsp;<A HREF='/config'>配置</A>"
"</P>"
"<TABLE COLUMNS=2>"
"<TR>"
  "<TD CLASS='LABEL'>IP 地址</TD>"
  "<TD><A HREF='http://" + ip + "'>" + ip + "</A> (" + ssid + ")</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>MAC 地址</TD>"
  "<TD>" + String(getMACAddress()) + "</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>固件版本</TD>"
  "<TD>" + String(getVersion(true)) + "</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>波段</TD>"
  "<TD>" + String(getCurrentBand()->bandName) + "</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>频率</TD>"
  "<TD>" + freq + String(bandModeDesc[currentMode]) + "</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>信号强度</TD>"
  "<TD>" + String(rssi) + "dBuV</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>信噪比</TD>"
  "<TD>" + String(snr) + "dB</TD>"
"</TR>"
"<TR>"
  "<TD CLASS='LABEL'>电池电压</TD>"
  "<TD>" + String(batteryMonitor()) + "V</TD>"
"</TR>"
"</TABLE>"
);
}

static const String webMemoryPage()
{
  String items = "";

  for(int j=0 ; j<MEMORY_COUNT ; j++)
  {
    char text[64];
    sprintf(text, "<TR><TD CLASS='LABEL' WIDTH='10%%'>%02d</TD><TD>", j+1);
    items += text;

    if(!memories[j].freq)
      items += "&nbsp;---&nbsp;</TD></TR>";
    else
    {
      String freq = memories[j].mode == FM?
        String(memories[j].freq / 1000000.0) + "MHz "
      : String(memories[j].freq / 1000.0) + "kHz ";
      items += freq + bandModeDesc[memories[j].mode] + "</TD></TR>";
    }
  }

  return webPage(
"<H1>ATS-Mini 存储列表</H1>"
"<P ALIGN='CENTER'>"
  "<A HREF='/'>状态</A>&nbsp;|&nbsp;<A HREF='/config'>配置</A>"
"</P>"
"<TABLE COLUMNS=2>" + items + "</TABLE>"
);
}

const String webConfigPage()
{
  Preferences networkPrefs;
  networkPrefs.begin("network", true, STORAGE_PARTITION);
  String ssid1 = networkPrefs.getString("wifissid1", "");
  String pass1 = networkPrefs.getString("wifipass1", "");
  String ssid2 = networkPrefs.getString("wifissid2", "");
  String pass2 = networkPrefs.getString("wifipass2", "");
  String ssid3 = networkPrefs.getString("wifissid3", "");
  String pass3 = networkPrefs.getString("wifipass3", "");
  networkPrefs.end();

  return webPage(
"<H1>ATS-Mini 配置</H1>"
"<P ALIGN='CENTER'>"
  "<A HREF='/'>状态</A>"
  "&nbsp;|&nbsp;<A HREF='/memory'>存储</A>"
"</P>"
"<FORM ACTION='/setconfig' METHOD='POST'>"
  "<TABLE COLUMNS=2>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>WiFi 网络 1</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>SSID</TD>"
    "<TD>" + webInputField("wifissid1", ssid1) + "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>密码</TD>"
    "<TD>" + webInputField("wifipass1", pass1, true) + "</TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>WiFi 网络 2</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>SSID</TD>"
    "<TD>" + webInputField("wifissid2", ssid2) + "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>密码</TD>"
    "<TD>" + webInputField("wifipass2", pass2, true) + "</TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>WiFi 网络 3</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>SSID</TD>"
    "<TD>" + webInputField("wifissid3", ssid3) + "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>密码</TD>"
    "<TD>" + webInputField("wifipass3", pass3, true) + "</TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>网页登录凭据</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>用户名</TD>"
    "<TD>" + webInputField("username", loginUsername) + "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>密码</TD>"
    "<TD>" + webInputField("password", loginPassword, true) + "</TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>设置</TH></TR>"
  "<TR>"
    "<TD CLASS='LABEL'>时区</TD>"
    "<TD>"
      "<SELECT NAME='utcoffset'>" + webUtcOffsetSelector() + "</SELECT>"
    "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>主题</TD>"
    "<TD>"
      "<SELECT NAME='theme'>" + webThemeSelector() + "</SELECT>"
    "</TD>"
  "</TR>"
  "<TR>"
    "<TD CLASS='LABEL'>反向滚动</TD>"
    "<TD><INPUT TYPE='CHECKBOX' NAME='scroll' VALUE='on'" +
    (scrollDirection<0? " CHECKED ":"") + "></TD>"
  "</TR>"
   "<TR>"
    "<TD CLASS='LABEL'>放大菜单</TD>"
    "<TD><INPUT TYPE='CHECKBOX' NAME='zoom' VALUE='on'" +
    (zoomMenu? " CHECKED ":"") + "></TD>"
  "</TR>"
  "<TR><TH COLSPAN=2 CLASS='HEADING'>"
    "<INPUT TYPE='SUBMIT' VALUE='保存'>"
  "</TH></TR>"
  "</TABLE>"
"</FORM>"
);
}

//
// Helper function to escape JSON string
//
static String jsonEscape(const String &str)
{
  String result = str;
  result.replace("\\", "\\\\");
  result.replace("\"", "\\\"");
  result.replace("\n", "\\n");
  result.replace("\r", "\\r");
  result.replace("\t", "\\t");
  return result;
}

String netDiagnosticsJSON()
{
  const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  wifi_ps_type_t ps = WIFI_PS_NONE;
  esp_wifi_get_ps(&ps);
  uint16_t aid = 0;
  esp_wifi_sta_get_aid(&aid);
  wifi_ap_record_t ap;
  const bool apOk = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  char data[1024];
  snprintf(data, sizeof(data),
    "{\"uptimeMs\":%lu,\"internalFree\":%u,\"internalMin\":%u,\"internalLargest\":%u,"
    "\"psramFree\":%u,\"psramLargest\":%u,\"networkInits\":%u,\"reconnectTaskFailures\":%u,"
    "\"routeRegistrations\":%u,\"webStarts\":%u,\"webStartFailures\":%u,\"webListening\":%s,\"reconnecting\":%s,"
    "\"ntpSyncing\":%s,\"wifiStatus\":%d,\"ip\":\"%s\",\"sleeping\":%s,\"sleepMode\":%u,"
    "\"httpRequests\":%u,\"wifiEvents\":%u,\"netTicks\":%u,\"linkRecv\":%u,\"linkDrop\":%u,"
    "\"ipRecv\":%u,\"ipDrop\":%u,\"icmpRecv\":%u,\"icmpDrop\":%u,\"tcpRecv\":%u,"
    "\"tcpXmit\":%u,\"tcpErr\":%u,\"tcpMemerr\":%u,\"psMode\":\"%s\",\"aid\":%u,"
    "\"apChannel\":%u,\"apBw\":%u,\"ap11ax\":%d,\"wdReconnects\":%u,"
    "\"kaOk\":%u,\"kaFail\":%u}",
    (unsigned long)millis(), (unsigned)heap_caps_get_free_size(caps),
    (unsigned)heap_caps_get_minimum_free_size(caps),
    (unsigned)heap_caps_get_largest_free_block(caps),
    (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
    (unsigned)networkInitCount.load(), (unsigned)reconnectFailures.load(),
    (unsigned)routeRegistrations.load(), (unsigned)webStarts.load(),
    (unsigned)webStartFailures.load(),
    server.state() == LISTEN ? "true" : "false", reconnecting ? "true" : "false",
    s_ntpSyncing ? "true" : "false", (int)getWiFiStatus(),
    WiFi.localIP().toString().c_str(), sleepOn() ? "true" : "false", (unsigned)sleepModeIdx,
    (unsigned)httpRequestCount.load(), (unsigned)wifiEventCount.load(),
    (unsigned)netTickCount.load(), (unsigned)lwip_stats.link.recv, (unsigned)lwip_stats.link.drop,
    (unsigned)lwip_stats.ip.recv, (unsigned)lwip_stats.ip.drop,
    (unsigned)lwip_stats.icmp.recv, (unsigned)lwip_stats.icmp.drop,
    (unsigned)lwip_stats.tcp.recv, (unsigned)lwip_stats.tcp.xmit,
    (unsigned)lwip_stats.tcp.err, (unsigned)lwip_stats.tcp.memerr,
    netPsName(ps), (unsigned)aid, apOk ? (unsigned)ap.primary : 0,
    apOk ? (unsigned)ap.bandwidth : 0, apOk ? (int)ap.phy_11ax : -1,
    (unsigned)wdReconnects.load(), (unsigned)kaOk.load(), (unsigned)kaFail.load());
  return String(data);
}

//
// API: GET /api/status - Returns full receiver status in JSON format
//
static String webGetStatusJSON()
{
  String ip = "";
  String ssid = "";
  
  if(WiFi.status()==WL_CONNECTED)
  {
    ip = WiFi.localIP().toString();
    ssid = WiFi.SSID();
  }
  else
  {
    ip = WiFi.softAPIP().toString();
    ssid = String(apSSID);
  }

  // Get current frequency display
  String freq = currentMode == FM?
    String(currentFrequency / 100.0) + " MHz"
  : String(currentFrequency + currentBFO / 1000.0) + " kHz";

  // Get mode string
  const char *modeStr = bandModeDesc[currentMode];

  // Get band name
  const Band *band = getCurrentBand();
  String bandName = String(band->bandName);

  // Get station name if available
  const char *stationName = getStationName();
  String stationNameStr = stationName && *stationName ? String(stationName) : "";

  // Build JSON response
  String json = "{";
  json += "\"ip\":\"" + jsonEscape(ip) + "\",";
  json += "\"ssid\":\"" + jsonEscape(ssid) + "\",";
  json += "\"mac\":\"" + String(getMACAddress()) + "\",";
  json += "\"firmware\":\"" + String(getVersion(true)) + "\",";
  json += "\"band\":\"" + jsonEscape(bandName) + "\",";
  json += "\"frequency\":" + String(currentFrequency) + ",";
  json += "\"frequencyDisplay\":\"" + jsonEscape(freq) + "\",";
  json += "\"mode\":\"" + String(modeStr) + "\",";
  json += "\"modeIndex\":" + String(currentMode) + ",";
  json += "\"bfo\":" + String(currentBFO) + ",";
  json += "\"rssi\":" + String(rssi) + ",";
  json += "\"snr\":" + String(snr) + ",";
  json += "\"battery\":" + String(batteryMonitor()) + ",";
  json += "\"volume\":" + String(volume) + ",";
  // Current settings (for the web control panel)
  const Step *curStep = getCurrentStep();
  const Bandwidth *curBw = getCurrentBandwidth();
  // Keep the API value stable even when the device's display label is translated.
  const char *bandwidthValue = !curBw ? "" :
    (currentMode == FM && curBw->idx == 0 ? "Auto" : curBw->desc);
  json += "\"step\":\"" + jsonEscape(String(curStep ? curStep->desc : "")) + "\",";
  json += "\"bandwidth\":\"" + jsonEscape(String(bandwidthValue)) + "\",";
  json += "\"squelch\":" + String(currentSquelch) + ",";
  json += "\"brightness\":" + String(currentBrt) + ",";
  json += "\"agc\":" + String(agcNdx) + ",";
  json += "\"theme\":\"" + jsonEscape(String(theme[themeIdx].name)) + "\",";
  json += "\"bandMin\":" + String(band->minimumFreq) + ",";
  json += "\"bandMax\":" + String(band->maximumFreq) + ",";
  json += "\"stationName\":\"" + jsonEscape(stationNameStr) + "\",";
  json += "\"radioActive\":" + String(radioActive() ? "true" : "false") + ",";
  json += "\"radioMuted\":" + String(radioMuted() ? "true" : "false") + ",";
  json += "\"radioStation\":\"" + jsonEscape(String(radioStationName())) + "\",";
  json += "\"radioTitle\":\"" + jsonEscape(String(radioStreamTitle())) + "\",";
  json += "\"radioUrl\":\"" + jsonEscape(String(radioLastUrl())) + "\",";
  json += "\"wifiStatus\":" + String(getWiFiStatus());
  json += ",\"radio\":" + netRadioV2StatusJSON();
  json += "}";

  return json;
}

static void webApiStatus(AsyncWebServerRequest *request)
{
  request->send(200, "application/json", webGetStatusJSON());
}

//
// API: GET/POST /api/seek?dir=next|prev - Seek to next/previous station
//
static void webApiSeek(AsyncWebServerRequest *request)
{
  // Get direction parameter (can be in GET or POST)
  String dirParam = "";
  if(request->hasParam("dir"))
    dirParam = request->getParam("dir")->value();
  else if(request->hasParam("dir", true))
    dirParam = request->getParam("dir", true)->value();

  // Validate direction parameter
  dirParam.toLowerCase();
  if(dirParam != "next" && dirParam != "prev")
  {
    request->send(400, "application/json", "{\"error\":\"方向参数无效，应为 next 或 prev\"}");
    return;
  }

  // Check if seek is supported (not SSB mode)
  if(isSSB())
  {
    request->send(400, "application/json", "{\"error\":\"SSB 模式不支持搜索\"}");
    return;
  }

  // Get current band information
  const Band *band = getCurrentBand();
  uint16_t freqBeforeSeek = currentFrequency;

  // Determine seek direction: next = +1 (forward), prev = -1 (backward)
  int16_t enc = (dirParam == "next") ? 1 : -1;
  int16_t enca = enc; // Use same direction for accelerated seek

  // Perform seek operation
  // Note: doSeek may block for up to SEEK_TIMEOUT milliseconds
  // In a production scenario, you might want to make this asynchronous
  doSeek(enc, enca);

  // Check if we reached a band boundary and wrap around if needed
  // currentFrequency is updated by doSeek through updateFrequency()
  uint16_t freqAfterSeek = currentFrequency;
  
  // Tolerance for checking if we're at boundary (in kHz for AM/SWB, in 10kHz for FM)
  uint16_t tolerance = (currentMode == FM) ? 5 : 1;
  
  // If seeking forward and reached maximum frequency (or very close to it)
  if(dirParam == "next" && freqAfterSeek >= (band->maximumFreq - tolerance))
  {
    // Wrap around: move to beginning of band and seek from there
    updateFrequency(band->minimumFreq, true);
    doSeek(enc, enca);
  }
  // If seeking backward and reached minimum frequency (or very close to it)
  else if(dirParam == "prev" && freqAfterSeek <= (band->minimumFreq + tolerance))
  {
    // Wrap around: move to end of band and seek from there
    updateFrequency(band->maximumFreq, true);
    doSeek(enc, enca);
  }
  // If frequency didn't change (seek stopped at boundary without finding station)
  else if(freqAfterSeek == freqBeforeSeek)
  {
    // Wrap around and try seeking from opposite side
    if(dirParam == "next")
    {
      updateFrequency(band->minimumFreq, true);
      doSeek(enc, enca);
    }
    else
    {
      updateFrequency(band->maximumFreq, true);
      doSeek(enc, enca);
    }
  }

  // Return updated status after seek
  request->send(200, "application/json", webGetStatusJSON());
}

//
// ---- Control API (ats-mini-pro): tune / mode / band / volume / bandwidth ----
// Reuses the radio action functions (Menu.h). Handlers run in the AsyncTCP task, like
// webApiSeek above. Each returns the full status JSON so the caller sees the result.
//

// Read a parameter from the query string or the POST body.
static String webParam(AsyncWebServerRequest *request, const char *name)
{
  if(request->hasParam(name))       return request->getParam(name)->value();
  if(request->hasParam(name, true)) return request->getParam(name, true)->value();
  return String();
}

// Map dir=up|down|next|prev|+|- to +1 / -1 (0 = missing/invalid).
static int webDir(AsyncWebServerRequest *request)
{
  String d = webParam(request, "dir"); d.toLowerCase();
  if(d == "up" || d == "next" || d == "+") return 1;
  if(d == "down" || d == "prev" || d == "-") return -1;
  return 0;
}

// GET/POST /api/radio?action=play&url=http://...  — start a network stream
// GET/POST /api/radio?action=stop                  — return to analog radio
// GET      /api/radio                               — network-radio status
static void webApiRadio(AsyncWebServerRequest *request)
{
  String action = webParam(request, "action");
  action.toLowerCase();
  if(action.length() && netRadioV2Handle(request, action)) return;

  if(action == "play") {
    if(sweepBusy()) {
      request->send(409, "application/json", "{\"error\":\"收音机正在扫描\"}");
      return;
    }
    if(getWiFiStatus() != 2) {
      request->send(409, "application/json", "{\"error\":\"WiFi 未连接\"}");
      return;
    }
    String index = webParam(request, "index");
    bool accepted = false;
    if(index.length() > 0) accepted = radioPlayStation(index.toInt());
    else {
      String url = webParam(request, "url");
      accepted = radioPlay(url.c_str());
    }
    if(!accepted) {
      request->send(400, "application/json", "{\"error\":\"电台序号或 http(s) 地址无效\"}");
      return;
    }
    request->send(202, "application/json", webGetStatusJSON());
    return;
  }

  if(action == "stop") {
    radioStopRequest();
    request->send(202, "application/json", webGetStatusJSON());
    return;
  }

  if(action == "next" || action == "prev") {
    if(getWiFiStatus() != 2) {
      request->send(409, "application/json", "{\"error\":\"WiFi 未连接\"}");
      return;
    }
    radioCycleStation(action == "next" ? 1 : -1);
    request->send(202, "application/json", webGetStatusJSON());
    return;
  }

  if(action == "favorite") {
    String index = webParam(request, "index");
    if(index.length() == 0) {
      request->send(400, "application/json", "{\"error\":\"缺少电台序号\"}");
      return;
    }
    radioToggleFavorite(index.toInt());
    request->send(200, "application/json", webGetStatusJSON());
    return;
  }

  if(action == "categories") {
    String json = "[";
    for(int c = -1; c < RADIO_GROUP_COUNT; ++c) {
      if(c != -1) json += ",";
      json += "{\"index\":" + String(c) +
              ",\"name\":\"" + jsonEscape(String(radioCategoryName(c))) + "\"" +
              ",\"count\":" + String(radioCategoryStationCount(c)) + "}";
    }
    json += "]";
    request->send(200, "application/json", json);
    return;
  }

  if(action == "list") {
    String category = webParam(request, "category");
    String json = "[";
    int emitted = 0;
    // Walk the unified catalogue by position so custom stations (index 100+)
    // never index radioCatalog[] out of bounds.
    const int count = radioStationCount();
    for(int pos = 0; pos < count; pos++) {
      const int i = nrStationIndexAt(pos);
      if(i < 0) continue;
      if(category.length()) {
        const int c = category.toInt();
        if(c < -1 || c >= RADIO_GROUP_COUNT ||
           (c == -1 ? !radioStationFavorite(i) : radioStationGroup(i) != c)) continue;
      }
      if(emitted++) json += ",";
      json += "{\"index\":" + String(i) +
              ",\"name\":\"" + jsonEscape(String(radioStationName(i))) + "\"" +
              ",\"url\":\"" + jsonEscape(String(radioStationUrl(i))) + "\"" +
              ",\"group\":" + String(radioStationGroup(i)) +
              ",\"favorite\":" + (radioStationFavorite(i) ? "true" : "false") +
              ",\"selected\":" + (radioSelectedStation() == i ? "true" : "false") +
              ",\"playing\":" + (radioActive() && radioCurrentStationIndex() == i ? "true" : "false") + "}";
    }
    json += "]";
    request->send(200, "application/json", json);
    return;
  }

  if(action.length() != 0) {
    request->send(400, "application/json", "{\"error\":\"操作必须是 play|stop|next|prev|favorite|list|categories\"}");
    return;
  }

  String json = String("{\"radioActive\":") + (radioActive() ? "true" : "false") +
                ",\"radioMuted\":" + (radioMuted() ? "true" : "false") +
                ",\"radioStation\":\"" + jsonEscape(String(radioStationName())) + "\"" +
                ",\"radioTitle\":\"" + jsonEscape(String(radioStreamTitle())) + "\"" +
                ",\"radioUrl\":\"" + jsonEscape(String(radioLastUrl())) + "\"" +
                ",\"selectedStation\":" + String(radioSelectedStation()) +
                ",\"stationCount\":" + String(radioStationCount()) +
                ",\"volume\":" + String(volume) +
                ",\"playState\":" + String((int)radioPlayState()) +
                ",\"radio\":" + netRadioV2StatusJSON() + "}";
  request->send(200, "application/json", json);
}

// GET/POST /api/tune?freq=N  — absolute frequency (band units: 10kHz FM, kHz AM/SSB)
static void webApiTune(AsyncWebServerRequest *request)
{
  String f = webParam(request, "freq");
  if(f.length() == 0) { request->send(400, "application/json", "{\"error\":\"缺少频率参数\"}"); return; }
  long freq = f.toInt();
  const Band *band = getCurrentBand();
  if(freq < band->minimumFreq || freq > band->maximumFreq) {
    request->send(400, "application/json", "{\"error\":\"频率超出当前波段范围\"}");
    return;
  }
  updateFrequency((int)freq, true);
  prefsRequestSave(SAVE_CUR_BAND);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/mode?dir=up|down
static void webApiMode(AsyncWebServerRequest *request)
{
  int d = webDir(request);
  if(!d) { request->send(400, "application/json", "{\"error\":\"方向必须是 up 或 down\"}"); return; }
  doMode(d);
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/band?dir=up|down  or  ?index=N
static void webApiBand(AsyncWebServerRequest *request)
{
  String idx = webParam(request, "index");
  if(idx.length() > 0) {
    int n = idx.toInt();
    if(n < 0 || n >= getTotalBands()) {
      request->send(400, "application/json", "{\"error\":\"序号超出范围\"}");
      return;
    }
    selectBand((uint8_t)n);
  } else {
    int d = webDir(request);
    if(!d) { request->send(400, "application/json", "{\"error\":\"方向必须是 up/down 或提供 index=N\"}"); return; }
    doBand(d);
  }
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/volume?dir=up|down  or  ?level=N (0..63)
static void webApiVolume(AsyncWebServerRequest *request)
{
  String lvl = webParam(request, "level");
  if(lvl.length() > 0) {
    int target = lvl.toInt();
    if(target < 0) target = 0; else if(target > 63) target = 63;
    // Network playback accepts one absolute command; stepping would flood its queue.
    volume = (uint8_t)target;
    if(radioActive()) radioSetVolume(volume);
    else if(!muteOn(MUTE_MAIN)) rx.setVolume(volume);
  } else {
    int d = webDir(request);
    if(!d) { request->send(400, "application/json", "{\"error\":\"方向必须是 up/down 或提供 level=N\"}"); return; }
    doVolume(d);
  }
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/bandwidth?dir=up|down
static void webApiBandwidth(AsyncWebServerRequest *request)
{
  int d = webDir(request);
  if(!d) { request->send(400, "application/json", "{\"error\":\"方向必须是 up 或 down\"}"); return; }
  doBandwidth(d);
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET  /api/memory                                  — list non-empty slots
// POST /api/memory?slot=N&action=recall|save|clear  — recall/store/erase a slot
//      (save accepts an optional &name=... , max 9 chars)
static void webApiMemory(AsyncWebServerRequest *request)
{
  String slotStr = webParam(request, "slot");
  if(slotStr.length() == 0) {
    String json = "[";
    bool first = true;
    for(int i = 0; i < MEMORY_COUNT; i++) {
      if(!memories[i].freq) continue;
      char nm[11]; strncpy(nm, memories[i].name, 10); nm[10] = 0;
      json += (first ? "" : ",");
      first = false;
      json += "{\"slot\":" + String(i) +
              ",\"freq\":" + String(memories[i].freq) +
              ",\"band\":" + String(memories[i].band) +
              ",\"mode\":" + String(memories[i].mode) +
              ",\"name\":\"" + jsonEscape(String(nm)) + "\"}";
    }
    json += "]";
    request->send(200, "application/json", json);
    return;
  }

  int slot = slotStr.toInt();
  if(slot < 0 || slot >= MEMORY_COUNT) {
    request->send(400, "application/json", "{\"error\":\"存储位置超出范围 0..98\"}");
    return;
  }

  String action = webParam(request, "action"); action.toLowerCase();
  if(sweepBusy()) {
    request->send(409, "application/json", "{\"error\":\"收音机正在扫描\"}");
    return;
  }
  if(action == "recall") {
    if(!tuneToMemory(&memories[slot])) {
      request->send(400, "application/json", "{\"error\":\"存储位置为空或无效\"}");
      return;
    }
    prefsRequestSave(SAVE_CUR_BAND);
  } else if(action == "save") {
    memories[slot].freq = freqToHz(currentFrequency, currentMode) + currentBFO;
    memories[slot].band = bandIdx;
    memories[slot].mode = currentMode;
    String nm = webParam(request, "name");
    memset(memories[slot].name, 0, sizeof(memories[slot].name));
    strncpy(memories[slot].name, nm.c_str(), sizeof(memories[slot].name) - 1);
    prefsSaveMemory(slot);
  } else if(action == "clear") {
    memories[slot].freq = 0;
    prefsSaveMemory(slot);
  } else {
    request->send(400, "application/json", "{\"error\":\"操作必须是 recall|save|clear\"}");
    return;
  }
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/set?name=<setting>&dir=up|down — adjust any named setting by +1/-1.
// Names: step squelch agc avc softmute brightness calibration rds utc fmregion theme ui
//        sleep sleepmode zoom scroll bandwidth volume mode band
static void webApiSet(AsyncWebServerRequest *request)
{
  String name = webParam(request, "name");
  if(name.length() == 0) { request->send(400, "application/json", "{\"error\":\"缺少名称参数\"}"); return; }
  int d = webDir(request);
  if(!d) { request->send(400, "application/json", "{\"error\":\"方向必须是 up 或 down\"}"); return; }
  name.toLowerCase();
  if(!settingApply(name.c_str(), d)) {
    request->send(400, "application/json", "{\"error\":\"未知的设置名称\"}");
    return;
  }
  prefsRequestSave(SAVE_ALL);
  request->send(200, "application/json", webGetStatusJSON());
}

// GET/POST /api/autoscan?clear=0|1  — sweep the current band with the chip's seek and store
// every station found into free memory slots. clear=1 empties all slots first. Returns
// {"found":N}. Blocking (like /api/seek); not available in SSB.
static void webApiAutoscan(AsyncWebServerRequest *request)
{
  if(isSSB()) { request->send(400, "application/json", "{\"error\":\"SSB 模式下不可用\"}"); return; }

  if(webParam(request, "clear") == "1")
    for(int i = 0; i < MEMORY_COUNT; i++) memories[i].freq = 0;

  const Band *band = getCurrentBand();
  updateFrequency(band->minimumFreq, true);

  int found = 0;
  uint16_t firstFreq = 0, prevFreq = currentFrequency;
  for(int it = 0; it < 60 && found < 40; it++)
  {
    doSeek(1, 1);                          // hardware seek up to the next station
    uint16_t f = currentFrequency;
    // Stop once the seek wraps back down (past band top) or repeats the first hit.
    if(found > 0 && (f <= prevFreq || f == firstFreq)) break;
    if(found == 0) firstFreq = f;
    prevFreq = f;

    int slot = 0;
    while(slot < MEMORY_COUNT && memories[slot].freq) slot++;
    if(slot >= MEMORY_COUNT) break;
    memories[slot].freq = freqToHz(f, currentMode);
    memories[slot].band = bandIdx;
    memories[slot].mode = currentMode;
    memset(memories[slot].name, 0, sizeof(memories[slot].name));
    prefsSaveMemory(slot);
    found++;
  }

  prefsRequestSave(SAVE_CUR_BAND);
  request->send(200, "application/json", "{\"found\":" + String(found) + "}");
}

// GET /api/screenshot — the device screen as a BMP picture
static void webApiScreenshot(AsyncWebServerRequest *request)
{
  size_t size = 0;
  std::shared_ptr<uint8_t> bmp(uiScreenshot(&size), free);
  if(!bmp) {
    request->send(503, "application/json", "{\"error\":\"截图失败\"}");
    return;
  }
  // The buffer lives until the response is destroyed
  request->send(request->beginResponse("image/bmp", size,
    [bmp, size](uint8_t *buf, size_t maxLen, size_t index) -> size_t {
      size_t n = size - index;
      if(n > maxLen) n = maxLen;
      memcpy(buf, bmp.get() + index, n);
      return n;
    }));
}

// GET/POST /api/scan?from=F&step=S&count=N — start a spectrum sweep (band units, as /api/tune)
// GET/POST /api/scan?stop=1               — stop it
// GET      /api/scan?since=K              — progress and the points measured from index K on
static void webApiScan(AsyncWebServerRequest *request)
{
  if(webParam(request, "stop") == "1")
    sweepStop();
  else if(webParam(request, "from").length())
  {
    if(radioActive()) {
      request->send(409, "application/json", "{\"error\":\"网络电台正在播放\"}");
      return;
    }
    long from  = webParam(request, "from").toInt();
    long step  = webParam(request, "step").toInt();
    long count = webParam(request, "count").toInt();
    const Band *band = getCurrentBand();
    if(step < 1 || step > 1000 || count < 2 || count > SWEEP_MAX ||
       from < band->minimumFreq || from + step * (count - 1) > band->maximumFreq)
    {
      request->send(400, "application/json", "{\"error\":\"扫描范围无效\"}");
      return;
    }
    if(!sweepRequest(from, step, count))
    {
      request->send(409, "application/json", "{\"error\":\"收音机正在扫描\"}");
      return;
    }
  }

  static const char *states[] = { "idle", "running", "running", "done", "stopped" };
  int done = sweepGetDone();
  long since = webParam(request, "since").toInt();
  if(since < 0 || since > done) since = 0;

  String rssiList, snrList;
  for(int i = since; i < done; i++)
  {
    if(i > since) { rssiList += ','; snrList += ','; }
    rssiList += String(sweepGetRSSI(i));
    snrList  += String(sweepGetSNR(i));
  }

  String json = String("{\"state\":\"") + states[sweepGetState()] + "\"";
  json += ",\"from\":" + String(sweepGetFrom()) + ",\"step\":" + String(sweepGetStep());
  json += ",\"count\":" + String(sweepGetCount()) + ",\"done\":" + String(done);
  json += ",\"since\":" + String(since);
  json += ",\"rssi\":[" + rssiList + "],\"snr\":[" + snrList + "]}";
  request->send(200, "application/json", json);
}
