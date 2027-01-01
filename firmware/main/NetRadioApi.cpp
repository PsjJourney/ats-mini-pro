// Web v2 network-radio API and unified station catalogue.
// HTTP handlers only enqueue bounded state transitions; the main loop completes
// mode changes via netRadioV2Tick() so audio ownership stays in radioTask.
#include "NetRadioApi.h"
#include "Common.h"
#include "Radio.h"
#include "RadioCatalog.h"
#include "Storage.h"
#include "Utils.h"
#include <ESPAsyncWebServer.h>
#include <Preferences.h>
#include <algorithm>
#include <vector>

#define NR_PREFS_NS       "radionet"
#define NR_URL_MAX        256
#define NR_CUSTOM_LIMIT   32
#define NR_CUSTOM_INDEX   100
#define NR_RECENT_LIMIT   16
#define NR_EXIT_TIMEOUT   5000
#define NR_CMD_ACK_MS     120

namespace {

enum NrAction : uint8_t { NR_PLAY, NR_STOP, NR_EXIT };

struct NrEntry {
  int index;
  const char *name;
  const char *url;
  int group;
  bool builtin;
};

struct NrCustom {
  uint32_t id;
  uint8_t group;
  char name[96];
  char url[256];
};

static bool loaded = false, catalogError = false;
static bool pageExitRequested = false; // main loop returns the device UI to analog radio
static bool pageEnterRequested = false; // main loop opens the Net Radio playback page
static uint32_t revision = 1;
static std::vector<NrEntry> entries;
static std::vector<NrCustom> customs;
static std::vector<uint32_t> favorites;
static std::vector<uint32_t> deletedBuiltins;
static std::vector<uint32_t> recentIds;
static int selected = 0;
static int currentStation = -1;
static int lastSuccessfulStation = -1;

static bool networkMode = false, stopping = false, exiting = false, pending = false;
static uint32_t requested = 0, completed = 0, actionStart = 0;
static String commandError;
static NrAction pendingAction = NR_STOP;
static uint8_t savedAnalogVolume = 0;
static bool savedAnalogMuted = false, analogSaved = false;
static uint32_t lastPlayingId = 0;

uint32_t hashUrl(const char *url)
{
  uint32_t hash = 2166136261U;
  if(!url) return hash;
  for(const unsigned char *p = (const unsigned char *)url; *p; ++p) {
    hash ^= *p;
    hash *= 16777619U;
  }
  return hash;
}

bool contains(const std::vector<uint32_t> &list, uint32_t id)
{
  return std::find(list.begin(), list.end(), id) != list.end();
}

void pushUnique(std::vector<uint32_t> &list, uint32_t id, size_t limit)
{
  list.erase(std::remove(list.begin(), list.end(), id), list.end());
  list.insert(list.begin(), id);
  if(list.size() > limit) list.resize(limit);
}

String escapeJson(const char *src)
{
  String out;
  if(!src) return out;
  for(const unsigned char *p = (const unsigned char *)src; *p; ++p) {
    switch(*p) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if(*p < 0x20) { char buf[7]; snprintf(buf, sizeof(buf), "\\u%04x", *p); out += buf; }
        else out += (char)*p;
    }
  }
  return out;
}

void rebuildEntries()
{
  entries.clear();
  for(int i = 0; i < (int)RADIO_CATALOG_COUNT; ++i) {
    const uint32_t id = hashUrl(radioCatalog[i].url);
    if(contains(deletedBuiltins, id)) continue;
    entries.push_back({i, radioCatalog[i].name, radioCatalog[i].url,
                       (int)radioCatalog[i].group, true});
  }
  for(int i = 0; i < (int)customs.size(); ++i)
    entries.push_back({NR_CUSTOM_INDEX + i, customs[i].name, customs[i].url,
                       (int)customs[i].group, false});
  if(std::none_of(entries.begin(), entries.end(),
                  [](const NrEntry &e) { return e.index == selected; }))
    selected = entries.empty() ? 0 : entries.front().index;
}

bool savePrefs()
{
  Preferences prefs;
  if(!prefs.begin(NR_PREFS_NS, false, STORAGE_PARTITION)) { catalogError = true; return false; }
  bool ok = true;
  ok &= prefs.putUChar("Ver", 1) == 1;
  ok &= prefs.putUInt("Rev", revision) == sizeof(uint32_t);
  ok &= prefs.putUInt("Selected", (uint32_t)selected) == sizeof(uint32_t);
  auto putIds = [&](const char *key, const std::vector<uint32_t> &list) {
    if(list.empty()) { prefs.remove(key); return true; }
    return prefs.putBytes(key, list.data(), list.size() * sizeof(uint32_t)) ==
           (int)(list.size() * sizeof(uint32_t));
  };
  ok &= putIds("Fav", favorites);
  ok &= putIds("Del", deletedBuiltins);
  ok &= putIds("Recent", recentIds);
  if(customs.empty()) prefs.remove("Custom");
  else ok &= prefs.putBytes("Custom", customs.data(), customs.size() * sizeof(NrCustom)) ==
             (int)(customs.size() * sizeof(NrCustom));
  prefs.end();
  catalogError = !ok;
  return ok;
}

void load()
{
  if(loaded) return;
  loaded = true;
  rebuildEntries(); // built-in stations are always available, even if prefs fail
  Preferences prefs;
  if(!prefs.begin(NR_PREFS_NS, false, STORAGE_PARTITION)) { catalogError = true; return; }
  if(prefs.getUChar("Ver", 0) != 1) {
    prefs.clear();
    prefs.putUChar("Ver", 1);
    prefs.end();
    savePrefs();
    return;
  }
  auto getIds = [&](const char *key, std::vector<uint32_t> &list) {
    list.clear();
    const size_t bytes = prefs.isKey(key) ? prefs.getBytesLength(key) : 0;
    if(bytes && bytes % sizeof(uint32_t) == 0 && bytes <= 4096) {
      list.resize(bytes / sizeof(uint32_t));
      prefs.getBytes(key, list.data(), bytes);
    }
  };
  getIds("Fav", favorites);
  getIds("Del", deletedBuiltins);
  getIds("Recent", recentIds);
  const size_t customBytes = prefs.isKey("Custom") ? prefs.getBytesLength("Custom") : 0;
  if(customBytes && customBytes % sizeof(NrCustom) == 0 &&
     customBytes <= NR_CUSTOM_LIMIT * sizeof(NrCustom)) {
    customs.resize(customBytes / sizeof(NrCustom));
    prefs.getBytes("Custom", customs.data(), customBytes);
    for(NrCustom &c : customs) {
      c.name[sizeof(c.name) - 1] = '\0';
      c.url[sizeof(c.url) - 1] = '\0';
    }
  }
  prefs.remove("Groups"); // drop legacy custom categories
  revision = prefs.getUInt("Rev", 1);
  selected = prefs.getUInt("Selected", 0);
  prefs.end();
  rebuildEntries();
}

// Returns the stable station index (entries[i].index), not the vector position:
// built-in indices can be sparse after deletion and custom stations start at 100.
int findEntry(const char *url)
{
  load();
  for(const NrEntry &e : entries)
    if(!strcmp(e.url, url)) return e.index;
  return -1;
}

void rememberAnalog()
{
  if(analogSaved) return;
  savedAnalogVolume = volume;
  savedAnalogMuted = radioMuted();
  analogSaved = true;
}

void restoreAnalog()
{
  if(!analogSaved) return;
  volume = savedAnalogVolume;
  radioSetVolume(volume);
  radioSetMute(savedAnalogMuted);
  analogSaved = false;
}

void setPending(NrAction action)
{
  ++requested;
  pending = true;
  stopping = (action == NR_STOP || action == NR_EXIT);
  exiting = (action == NR_EXIT);
  pendingAction = action;
  actionStart = millis();
  commandError = "";
}

void sendStatus(AsyncWebServerRequest *request, int code = 200)
{
  request->send(code, "application/json", netRadioV2StatusJSON());
}

void sendError(AsyncWebServerRequest *request, int code, const char *message)
{
  String json = "{\"error\":\"" + escapeJson(message) + "\"}";
  request->send(code, "application/json", json);
}

String param(AsyncWebServerRequest *request, const char *key)
{
  if(request->hasParam(key, true)) return request->getParam(key, true)->value();
  if(request->hasParam(key)) return request->getParam(key)->value();
  return "";
}

bool validUrl(const String &url)
{
  if(url.length() >= NR_URL_MAX || url.length() < 8) return false;
  if(!(url.startsWith("http://") || url.startsWith("https://"))) return false;
  for(int i = 0; i < url.length(); ++i) {
    const unsigned char c = (unsigned char)url[i];
    if(c <= 0x20 || c == 0x7f || c == '\\') return false;
  }
  return url.indexOf('@') < 0;
}

bool validName(const String &name, int maxBytes)
{
  if(!name.length() || name.length() >= maxBytes) return false;
  for(int i = 0; i < name.length(); ++i) {
    const unsigned char c = (unsigned char)name[i];
    if(c < 0x20 || c == 0x7f) return false;
  }
  return true;
}

bool importSpace(char c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Derives a display name from the URL host (without "www." or port).
void importNameFromUrl(const char *url, char *name, size_t nameSize)
{
  const char *p = strstr(url, "://");
  p = p ? p + 3 : url;
  const char *end = p;
  while(*end && *end != '/' && *end != '?' && *end != '#' && *end != ':') ++end;
  if(end - p > 4 && !strncmp(p, "www.", 4)) p += 4;
  size_t len = (size_t)(end - p);
  if(len >= nameSize) {
    len = nameSize - 1;
    while(len > 0 && (((unsigned char)p[len]) & 0xC0) == 0x80) --len;
  }
  if(!len) {
    const char *fallback = "网络电台";
    len = strlen(fallback);
    if(len >= nameSize) len = nameSize - 1;
    memcpy(name, fallback, len);
    name[len] = '\0';
    return;
  }
  memcpy(name, p, len);
  name[len] = '\0';
}

// Validates an imported (name, URL) pair; an empty name falls back to the URL host.
bool importPrepareStation(const char *rawName, const char *rawUrl,
                          char *name, size_t nameSize, char *url, size_t urlSize)
{
  if(!rawUrl || !name || !url || nameSize < 2 || urlSize < 2) return false;
  while(importSpace(*rawUrl)) ++rawUrl;
  size_t urlLen = strlen(rawUrl);
  while(urlLen && importSpace(rawUrl[urlLen - 1])) --urlLen;
  if(urlLen < 8 || urlLen >= urlSize) return false;
  memcpy(url, rawUrl, urlLen);
  url[urlLen] = '\0';
  if(!validUrl(String(url))) return false;

  if(rawName) {
    while(importSpace(*rawName)) ++rawName;
    size_t nameLen = strlen(rawName);
    while(nameLen && importSpace(rawName[nameLen - 1])) --nameLen;
    if(nameLen) {
      if(nameLen >= nameSize) return false;
      memcpy(name, rawName, nameLen);
      name[nameLen] = '\0';
      if(!validName(String(name), (int)nameSize)) return false;
      return true;
    }
  }
  importNameFromUrl(url, name, nameSize);
  return true;
}

// Splits one import line ("name,url", "name|url", "name<TAB>url" or a bare URL).
bool nrParseImportLine(const char *line, char *name, size_t nameSize,
                       char *url, size_t urlSize)
{
  if(!line || !name || !url) return false;
  while(importSpace(*line)) ++line;
  const char *sep = nullptr;
  for(const char *p = line; *p; ++p)
    if(*p == ',' || *p == '|' || *p == '\t') { sep = p; break; }
  if(!sep) return importPrepareStation(nullptr, line, name, nameSize, url, urlSize);
  const size_t nameLen = (size_t)(sep - line);
  if(nameLen >= nameSize || nameLen >= 128) return false;
  char rawName[128];
  memcpy(rawName, line, nameLen);
  rawName[nameLen] = '\0';
  return importPrepareStation(rawName, sep + 1, name, nameSize, url, urlSize);
}

String categoriesJSON()
{
  // Kept for v2 API compatibility; only flat filters remain (no categories).
  static const char *names[] = {"全部", "收藏", "最近"};
  static const int ids[] = {-2, -1, -3};
  String json = "[";
  for(int i = 0; i < 3; ++i) {
    if(i) json += ",";
    const int n = nrCategoryStationCount(i);
    json += "{\"index\":" + String(ids[i]) + ",\"name\":\"" + names[i] +
            "\",\"count\":" + String(n) + ",\"custom\":false}";
  }
  json += "]";
  return json;
}

String listJSON(int category)
{
  String json = "[";
  int emitted = 0;
  for(const NrEntry &e : entries) {
    const uint32_t id = hashUrl(e.url);
    bool match = false;
    if(category == -1) match = contains(favorites, id);
    else if(category == -3) match = contains(recentIds, id);
    else match = true; // -2 (all) and legacy category ids all show the flat list
    if(!match) continue;
    if(emitted++) json += ",";
    json += "{\"index\":" + String(e.index) +
            ",\"name\":\"" + escapeJson(e.name) +
            "\",\"url\":\"" + escapeJson(e.url) +
            "\",\"group\":" + String(e.group) +
            ",\"favorite\":" + (contains(favorites, id) ? "true" : "false") +
            ",\"selected\":" + (selected == e.index ? "true" : "false") +
            ",\"playing\":" + (radioActive() && currentStation == e.index ? "true" : "false") +
            ",\"builtin\":" + (e.builtin ? "true" : "false") +
            ",\"sourceCount\":1}";
  }
  json += "]";
  return json;
}

String statusJSON()
{
  const RadioPlayState ps = radioPlayState();
  const int psCode = (int)ps;
  const char *station = radioStationName();
  if(!station || !*station) station = currentStation >= 0 ? nrStationName(currentStation) : "";
  const char *url = radioLastUrl();
  if(!url || !*url) url = "";
  String json = "{";
  json += "\"version\":2,";
  json += "\"mode\":\"" + String(networkMode ? "network" : "analog") + "\",";
  json += "\"playState\":" + String(psCode) + ",";
  json += "\"currentStation\":" + String(currentStation) + ",";
  json += "\"lastSuccessfulStation\":" + String(lastSuccessfulStation) + ",";
  json += "\"station\":\"" + escapeJson(station) + "\",";
  json += "\"title\":\"" + escapeJson(radioStreamTitle()) + "\",";
  json += "\"url\":\"" + escapeJson(url) + "\",";
  json += "\"volume\":" + String(volume) + ",";
  json += "\"muted\":" + String(radioMuted() ? "true" : "false") + ",";
  json += "\"favorite\":" + String(currentStation >= 0 && nrStationFavorite(currentStation) ? "true" : "false") + ",";
  json += "\"stopping\":" + String(stopping ? "true" : "false") + ",";
  json += "\"exiting\":" + String(exiting ? "true" : "false") + ",";
  json += "\"pending\":" + String(pending ? "true" : "false") + ",";
  json += "\"retry\":0,";
  json += "\"catalogRevision\":" + String(revision) + ",";
  json += "\"requested\":" + String(requested) + ",";
  json += "\"completed\":" + String(completed) + ",";
  json += "\"commandError\":\"" + escapeJson(commandError.c_str()) + "\",";
  json += "\"errorCode\":\"" + String(ps == RADIO_ERROR ? "stream_failed" : "") + "\",";
  json += "\"uptime\":" + String((uint32_t)(millis() / 1000)) + ",";
  json += "\"catalogEditable\":true,";
  json += "\"catalogError\":\"" + String(catalogError ? "storage_error" : "") + "\",";
  json += "\"customCount\":" + String(customs.size()) + ",";
  json += "\"customLimit\":" + String(NR_CUSTOM_LIMIT) + ",";
  json += "\"categoryEditable\":false,";
  json += "\"customCategoryCount\":0,";
  json += "\"customCategoryLimit\":0";
  json += "}";
  return json;
}

bool startPlayback(const char *url)
{
  if(!url || !*url) return false;
  rememberAnalog();
  networkMode = true;
  analogSaved = true;
  setPending(NR_PLAY);
  if(!radioPlay(url)) {
    pending = false;
    stopping = false;
    exiting = false;
    commandError = "play_rejected";
    ++completed;
    return false;
  }
  // A Web switch to network radio opens the device's Net Radio playback page.
  pageEnterRequested = true;
  pageExitRequested = false;
  return true;
}

bool handleAdd(AsyncWebServerRequest *request)
{
  const String name = param(request, "name");
  const String url = param(request, "url");
  if(!validName(name, 96) || !validUrl(url))
    return (sendError(request, 400, "名称或直播地址无效"), false);
  if(findEntry(url.c_str()) >= 0)
    return (sendError(request, 409, "该地址已在列表中"), false);
  if((int)customs.size() >= NR_CUSTOM_LIMIT)
    return (sendError(request, 409, "自定义电台已达上限"), false);

  NrCustom rec = {};
  rec.id = hashUrl(url.c_str());
  rec.group = RADIO_GROUP_CNR; // flat catalogue; legacy group/groupName params ignored
  strlcpy(rec.name, name.c_str(), sizeof(rec.name));
  strlcpy(rec.url, url.c_str(), sizeof(rec.url));
  customs.push_back(rec);
  ++revision;
  if(!savePrefs()) {
    customs.pop_back();
    --revision;
    return (sendError(request, 503, "保存电台失败"), false);
  }
  rebuildEntries();
  sendStatus(request, 200);
  return true;
}

struct NrTarget {
  int index;
  bool builtin;
  char url[NR_URL_MAX];
};

// Removes catalogue entries and keeps identity references (current/last/selected)
// valid when custom station indexes shift after the catalogue is rebuilt.
bool applyRemovals(const std::vector<NrTarget> &targets)
{
  auto urlOf = [](int index) -> String {
    if(index < 0) return String("");
    for(const NrEntry &e : entries)
      if(e.index == index) return String(e.url);
    return String("");
  };
  const String currentUrl = urlOf(currentStation);
  const String lastUrl = urlOf(lastSuccessfulStation);
  const String selectedUrl = urlOf(selected);
  const int currentBefore = currentStation, lastBefore = lastSuccessfulStation;
  const int selectedBefore = selected;
  const std::vector<NrCustom> customsBefore = customs;
  const std::vector<uint32_t> deletedBefore = deletedBuiltins;
  const std::vector<uint32_t> favoritesBefore = favorites;
  const std::vector<uint32_t> recentBefore = recentIds;
  const uint32_t revisionBefore = revision;

  for(const NrTarget &t : targets) {
    const uint32_t id = hashUrl(t.url);
    if(t.builtin) {
      if(!contains(deletedBuiltins, id)) deletedBuiltins.push_back(id);
    } else {
      for(int i = 0; i < (int)customs.size(); ++i)
        if(!strcmp(customs[i].url, t.url)) { customs.erase(customs.begin() + i); break; }
    }
    favorites.erase(std::remove(favorites.begin(), favorites.end(), id), favorites.end());
    recentIds.erase(std::remove(recentIds.begin(), recentIds.end(), id), recentIds.end());
  }
  ++revision;
  rebuildEntries();
  auto reindex = [](const String &url) -> int {
    return url.length() ? findEntry(url.c_str()) : -1;
  };
  currentStation = reindex(currentUrl);
  lastSuccessfulStation = reindex(lastUrl);
  const int newSelected = reindex(selectedUrl);
  if(newSelected >= 0) selected = newSelected;
  if(!savePrefs()) {
    customs = customsBefore;
    deletedBuiltins = deletedBefore;
    favorites = favoritesBefore;
    recentIds = recentBefore;
    revision = revisionBefore;
    currentStation = currentBefore;
    lastSuccessfulStation = lastBefore;
    selected = selectedBefore;
    rebuildEntries();
    return false;
  }
  return true;
}

bool handleRemoveMany(AsyncWebServerRequest *request, const String &items)
{
  if(items.length() > 16384)
    return (sendError(request, 400, "删除列表过长"), true);
  std::vector<NrTarget> targets;
  int stale = 0, start = 0;
  while(start <= (int)items.length()) {
    const int nl = items.indexOf('\n', start);
    String line = nl < 0 ? items.substring(start) : items.substring(start, nl);
    start = (nl < 0) ? items.length() + 1 : nl + 1;
    line.trim();
    if(!line.length()) continue;
    const int tab = line.indexOf('\t');
    if(tab <= 0) return (sendError(request, 400, "删除参数无效"), true);
    const String indexStr = line.substring(0, tab);
    String url = line.substring(tab + 1);
    url.trim();
    bool numeric = indexStr.length() > 0;
    for(int i = 0; i < (int)indexStr.length(); ++i)
      if(indexStr[i] < '0' || indexStr[i] > '9') { numeric = false; break; }
    const int index = numeric ? indexStr.toInt() : -1;
    int position = -1;
    for(int i = 0; i < (int)entries.size(); ++i)
      if(entries[i].index == index && url == entries[i].url) { position = i; break; }
    if(position < 0) { ++stale; continue; }
    bool duplicate = false;
    for(const NrTarget &t : targets)
      if(t.index == index && !strcmp(t.url, entries[position].url)) { duplicate = true; break; }
    if(duplicate) continue;
    NrTarget target = {};
    target.index = index;
    target.builtin = entries[position].builtin;
    strlcpy(target.url, entries[position].url, sizeof(target.url));
    targets.push_back(target);
  }
  if(targets.empty())
    return (sendError(request, stale ? 409 : 400,
                      stale ? "列表已变化，请刷新后重试" : "缺少要删除的电台"), true);
  if(!applyRemovals(targets)) return (sendError(request, 503, "删除电台失败"), true);
  const String json = "{\"removed\":" + String((int)targets.size()) +
                      ",\"stale\":" + String(stale) + "}";
  request->send(200, "application/json", json);
  return true;
}

bool handleRemove(AsyncWebServerRequest *request)
{
  const String items = param(request, "items");
  if(items.length()) return handleRemoveMany(request, items);

  const String indexStr = param(request, "index");
  const String url = param(request, "url");
  if(!indexStr.length() || !validUrl(url))
    return (sendError(request, 400, "缺少序号或地址无效"), false);
  const int index = indexStr.toInt();
  int position = -1;
  for(int i = 0; i < (int)entries.size(); ++i)
    if(entries[i].index == index && url == entries[i].url) { position = i; break; }
  if(position < 0) return (sendError(request, 409, "列表已变化，请刷新后重试"), false);

  NrTarget target = {};
  target.index = entries[position].index;
  target.builtin = entries[position].builtin;
  strlcpy(target.url, entries[position].url, sizeof(target.url));
  if(!applyRemovals({target})) return (sendError(request, 503, "删除电台失败"), false);
  sendStatus(request, 200);
  return true;
}

bool handleImport(AsyncWebServerRequest *request)
{
  String text = param(request, "lines");
  if(!text.length()) return (sendError(request, 400, "缺少导入内容"), true);
  if(text.length() > 16384) return (sendError(request, 400, "导入内容过长，请分批导入"), true);
  if(text.length() >= 3 && (unsigned char)text[0] == 0xEF &&
     (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
    text = text.substring(3); // strip UTF-8 BOM from text files

  const std::vector<NrCustom> customsBefore = customs;
  const uint32_t revisionBefore = revision;
  std::vector<NrCustom> added;
  int duplicates = 0, invalid = 0, overflow = 0, errorCount = 0;
  char errors[5][48];
  auto addError = [&](int lineNo, const char *message) {
    if(errorCount >= 5) return;
    snprintf(errors[errorCount], sizeof(errors[errorCount]), "第 %d 行：%s", lineNo, message);
    ++errorCount;
  };
  auto existsInCatalog = [&](const char *url) {
    if(findEntry(url) >= 0) return true;
    for(const NrCustom &c : added)
      if(!strcmp(c.url, url)) return true;
    return false;
  };

  String pendingName;
  int lineNo = 0, start = 0;
  while(start <= (int)text.length()) {
    const int nl = text.indexOf('\n', start);
    String line = nl < 0 ? text.substring(start) : text.substring(start, nl);
    start = (nl < 0) ? text.length() + 1 : nl + 1;
    line.trim();
    if(!line.length()) continue;
    ++lineNo;
    if(line.startsWith("#")) {
      if(line.startsWith("#EXTINF")) {
        const int comma = line.lastIndexOf(',');
        pendingName = comma >= 0 ? line.substring(comma + 1) : String("");
        pendingName.trim();
      }
      continue;
    }
    char name[96], url[256];
    const bool ok = pendingName.length()
      ? importPrepareStation(pendingName.c_str(), line.c_str(), name, sizeof(name), url, sizeof(url))
      : nrParseImportLine(line.c_str(), name, sizeof(name), url, sizeof(url));
    pendingName = "";
    if(!ok) { ++invalid; addError(lineNo, "格式或地址无效"); continue; }
    if(existsInCatalog(url)) { ++duplicates; continue; }
    if((int)(customs.size() + added.size()) >= NR_CUSTOM_LIMIT) { ++overflow; continue; }
    NrCustom rec = {};
    rec.id = hashUrl(url);
    rec.group = RADIO_GROUP_CNR;
    strlcpy(rec.name, name, sizeof(rec.name));
    strlcpy(rec.url, url, sizeof(rec.url));
    added.push_back(rec);
  }

  if(!added.empty()) {
    for(const NrCustom &c : added) customs.push_back(c);
    ++revision;
    if(!savePrefs()) {
      customs = customsBefore;
      revision = revisionBefore;
      rebuildEntries();
      return (sendError(request, 503, "保存电台失败"), true);
    }
    rebuildEntries();
  }

  String json = "{\"added\":" + String((int)added.size()) +
                ",\"duplicates\":" + String(duplicates) +
                ",\"invalid\":" + String(invalid) +
                ",\"overflow\":" + String(overflow) +
                ",\"errors\":[";
  for(int i = 0; i < errorCount; ++i) {
    if(i) json += ",";
    json += "\"" + escapeJson(errors[i]) + "\"";
  }
  json += "]}";
  request->send(200, "application/json", json);
  return true;
}

} // namespace

// ---- Unified catalogue used by both Radio.cpp and the Web API ----

uint32_t nrStationId(const char *url) { return hashUrl(url); }

int nrStationCount() { load(); return (int)entries.size(); }

const char *nrStationName(int index)
{
  load();
  for(const NrEntry &e : entries) if(e.index == index) return e.name;
  return "";
}

const char *nrStationUrl(int index)
{
  load();
  for(const NrEntry &e : entries) if(e.index == index) return e.url;
  return "";
}

int nrStationGroup(int index)
{
  load();
  for(const NrEntry &e : entries) if(e.index == index) return e.group;
  return RADIO_GROUP_CNR;
}

bool nrStationBuiltin(int index)
{
  load();
  for(const NrEntry &e : entries) if(e.index == index) return e.builtin;
  return false;
}

bool nrStationFavorite(int index)
{
  load();
  for(const NrEntry &e : entries)
    if(e.index == index) return contains(favorites, hashUrl(e.url));
  return false;
}

void nrSetFavorite(int index, bool value)
{
  load();
  for(const NrEntry &e : entries) {
    if(e.index != index) continue;
    const uint32_t id = hashUrl(e.url);
    if(value) pushUnique(favorites, id, 64);
    else favorites.erase(std::remove(favorites.begin(), favorites.end(), id), favorites.end());
    ++revision;
    savePrefs();
    return;
  }
}

void nrSelectStation(int index)
{
  load();
  if(entries.empty()) return;
  const bool found = std::any_of(entries.begin(), entries.end(),
                                 [index](const NrEntry &e) { return e.index == index; });
  if(!found) index = (index < entries.front().index) ? entries.front().index : entries.back().index;
  for(const NrEntry &e : entries) if(e.index == index) { selected = index; savePrefs(); return; }
}

int nrStationIndexAt(int position)
{
  load();
  return position >= 0 && position < (int)entries.size() ? entries[position].index : -1;
}

int nrSelectedStation() { load(); return selected; }

int nrCurrentStationIndex() { load(); return currentStation; }

int nrCategoryCount()
{
  load();
  return 3; // flat filters: all, favourites, recent
}

int nrCategoryId(int position)
{
  load();
  if(position == 0) return -2;
  if(position == 1) return -1;
  if(position == 2) return -3;
  return -1;
}

const char *nrCategoryName(int id)
{
  load();
  if(id == 0 || id == -2) return "全部";
  if(id == 1 || id == -1) return "收藏";
  if(id == 2 || id == -3) return "最近";
  return "";
}

int nrCategoryStationCount(int filterOrPosition)
{
  load();
  if(filterOrPosition == -1 || filterOrPosition == 1) {
    int count = 0;
    for(const NrEntry &e : entries) if(contains(favorites, hashUrl(e.url))) ++count;
    return count;
  }
  if(filterOrPosition == -3 || filterOrPosition == 2) {
    int count = 0;
    for(const uint32_t id : recentIds)
      if(std::any_of(entries.begin(), entries.end(),
                     [id](const NrEntry &e) { return hashUrl(e.url) == id; })) ++count;
    return count;
  }
  return (int)entries.size(); // all (-2 / 0 / legacy ids)
}

int nrCategoryStationAt(int filterOrPosition, int position)
{
  load();
  if(position < 0 || position >= nrCategoryStationCount(filterOrPosition)) return -1;
  if(filterOrPosition == -2 || filterOrPosition == 0 ||
     (filterOrPosition != -1 && filterOrPosition != 1 &&
      filterOrPosition != -3 && filterOrPosition != 2))
    return entries[position].index;
  if(filterOrPosition == -1 || filterOrPosition == 1) {
    for(const NrEntry &e : entries)
      if(contains(favorites, hashUrl(e.url)) && position-- == 0) return e.index;
  } else {
    for(const uint32_t id : recentIds) {
      for(const NrEntry &e : entries)
        if(hashUrl(e.url) == id && position-- == 0) return e.index;
    }
  }
  return -1;
}

int nrCatalogRevision() { load(); return (int)revision; }

// ---- Web v2 status, commands and main-loop completion ----

String netRadioV2StatusJSON() { load(); return statusJSON(); }

void netRadioV2NotifyAnalog()
{
  load();
  networkMode = false;
  pending = false;
  stopping = false;
  exiting = false;
  commandError = "";
  analogSaved = false;
  pageExitRequested = false; // device UI is already leaving the page itself
  pageEnterRequested = false;
}

bool netRadioTakePageExit()
{
  const bool requested = pageExitRequested;
  pageExitRequested = false;
  return requested;
}

bool netRadioTakePageEnter()
{
  const bool requested = pageEnterRequested;
  pageEnterRequested = false;
  return requested;
}

void netRadioV2Tick()
{
  load();
  const bool active = radioActive();
  const RadioPlayState ps = radioPlayState();
  // A failed stream releases audio (active=false) but leaves playState at
  // RADIO_ERROR. Treat that as stopped so stop/exit can still be acknowledged.
  const bool stopped = !active && (ps == RADIO_STOPPED || ps == RADIO_ERROR);

  if(active && !networkMode) {
    // Device UI may start playback directly; mirror it into the shared mode.
    networkMode = true;
    rememberAnalog();
    analogSaved = true;
  }

  if(pending && (millis() - actionStart) >= NR_CMD_ACK_MS) {
    if(pendingAction == NR_PLAY) {
      if(ps != RADIO_STOPPED) {
        pending = false;
        stopping = false;
        exiting = false;
        commandError = "";
        completed = requested;
        if(active) {
          const char *url = radioLastUrl();
          currentStation = url && *url ? findEntry(url) : -1;
          if(currentStation >= 0) { selected = currentStation; savePrefs(); }
        }
      } else if(millis() - actionStart > NR_EXIT_TIMEOUT) {
        pending = false;
        stopping = false;
        exiting = false;
        commandError = "play_rejected";
        completed = requested;
      }
    } else if(stopped) {
      if(pendingAction == NR_EXIT) {
        restoreAnalog();
        networkMode = false;
        pageExitRequested = true;
        pageEnterRequested = false;
      }
      pending = false;
      stopping = false;
      exiting = false;
      commandError = "";
      completed = requested;
    } else if(millis() - actionStart > NR_EXIT_TIMEOUT) {
      // Never leave pending/exiting latched: the Web view would block all
      // controls permanently, making "retry switch" impossible.
      if(active) radioStopRequest();
      else if(pendingAction == NR_EXIT) {
        restoreAnalog();
        networkMode = false;
        pageExitRequested = true;
        pageEnterRequested = false;
      }
      pending = false;
      stopping = false;
      exiting = false;
      commandError = (pendingAction == NR_EXIT) ? "stop_timeout" : "stop_failed";
      completed = requested;
    }
  }

  if(ps == RADIO_PLAYING && active) {
    const uint32_t id = hashUrl(radioLastUrl());
    if(id != lastPlayingId) {
      lastPlayingId = id;
      const int station = findEntry(radioLastUrl());
      currentStation = station;
      if(station >= 0) {
        lastSuccessfulStation = station;
        pushUnique(recentIds, id, NR_RECENT_LIMIT);
        ++revision;
        savePrefs();
      }
    }
  } else if(!active) {
    lastPlayingId = 0;
  }
}

bool netRadioV2Handle(AsyncWebServerRequest *request, const String &action)
{
  load();
  if(action == "categories") {
    request->send(200, "application/json", categoriesJSON());
    return true;
  }
  if(action == "list") {
    String c = param(request, "category");
    request->send(200, "application/json", listJSON(c.length() ? c.toInt() : -2));
    return true;
  }
  if(action == "add") return handleAdd(request);
  if(action == "remove") return handleRemove(request);

  if(request->method() == HTTP_GET && action != "play" && action != "resume" &&
     action != "stop" && action != "exit" && action != "next" && action != "prev") {
    sendError(request, 405, "此操作需要 POST");
    return true;
  }
  if(action == "import") return handleImport(request);
  if(action == "favorite") {
    const int index = param(request, "index").toInt();
    const String url = param(request, "url");
    int position = -1;
    for(int i = 0; i < (int)entries.size(); ++i)
      if(entries[i].index == index && (!url.length() || url == entries[i].url)) {
        position = i; break;
      }
    if(position < 0) return (sendError(request, 409, "列表已变化，请刷新后重试"), true);
    const bool desired = param(request, "value").length()
      ? param(request, "value") == "1" : !nrStationFavorite(index);
    nrSetFavorite(index, desired);
    sendStatus(request, 200);
    return true;
  }
  if(action == "mute") {
    const bool desired = param(request, "value") == "1";
    if(radioMuted() != desired) radioToggleMute();
    ++requested; completed = requested;
    sendStatus(request, 200);
    return true;
  }
  if(action == "volume") {
    const String v = param(request, "value");
    if(!v.length()) return (sendError(request, 400, "缺少音量值"), true);
    const int level = v.toInt();
    if(level < 0 || level > 63) return (sendError(request, 400, "音量必须在 0–63 之间"), true);
    rememberAnalog();
    volume = level;
    if(radioMuted()) radioSetMute(false);
    radioSetVolume(level);
    ++requested; completed = requested;
    sendStatus(request, 200);
    return true;
  }
  if(action == "play" || action == "resume") {
    if(exiting && !networkMode) return (sendError(request, 409, "设备正在退出网络模式"), true);
    if(sweepBusy()) return (sendError(request, 409, "收音机正在扫描"), true);
    if(getWiFiStatus() != 2) return (sendError(request, 409, "设备 Wi-Fi 未连接"), true);
    String url = param(request, "url");
    const String indexStr = param(request, "index");
    if(action == "play" && indexStr.length()) {
      const int index = indexStr.toInt();
      const char *found = nrStationUrl(index);
      if(!*found || (url.length() && url != found))
        return (sendError(request, 409, "列表已变化，请刷新后重试"), true);
      url = found;
      nrSelectStation(index);
    } else if(!url.length() && action == "resume") {
      url = radioLastUrl();
    }
    if(!validUrl(url)) return (sendError(request, 400, "电台序号或 http(s) 地址无效"), true);
    const int target = findEntry(url.c_str());
    if(!startPlayback(url.c_str())) return (sendError(request, 400, "播放请求未完成"), true);
    if(target >= 0) { currentStation = target; nrSelectStation(target); }
    sendStatus(request, 202);
    return true;
  }
  if(action == "stop" || action == "exit") {
    const RadioPlayState ps = radioPlayState();
    const bool stopped = !radioActive() && (ps == RADIO_STOPPED || ps == RADIO_ERROR);
    if(stopped && (action == "exit" || networkMode)) {
      // Also recovers a pending/exiting state left by an earlier failed stop.
      if(action == "exit") {
        restoreAnalog();
        networkMode = false;
        pageExitRequested = true;
        pageEnterRequested = false;
      }
      pending = false; stopping = false; exiting = false; commandError = "";
      ++requested; completed = requested;
      sendStatus(request, 200);
      return true;
    }
    if(!radioStopRequest()) return (sendError(request, 503, "停止入队失败，请重试"), true);
    setPending(action == "exit" ? NR_EXIT : NR_STOP);
    sendStatus(request, 202);
    return true;
  }
  return false;
}
