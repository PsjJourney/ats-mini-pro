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
#define NR_GROUP_LIMIT    8
#define NR_GROUP_BASE     5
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

struct NrGroup {
  uint8_t id;
  char name[48];
};

static bool loaded = false, catalogError = false;
static uint32_t revision = 1;
static std::vector<NrEntry> entries;
static std::vector<NrCustom> customs;
static std::vector<NrGroup> groups;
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
  if(selected >= (int)entries.size()) selected = entries.empty() ? 0 : (int)entries.size() - 1;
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
  if(groups.empty()) prefs.remove("Groups");
  else ok &= prefs.putBytes("Groups", groups.data(), groups.size() * sizeof(NrGroup)) ==
             (int)(groups.size() * sizeof(NrGroup));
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
  const size_t groupBytes = prefs.isKey("Groups") ? prefs.getBytesLength("Groups") : 0;
  if(groupBytes && groupBytes % sizeof(NrGroup) == 0 &&
     groupBytes <= NR_GROUP_LIMIT * sizeof(NrGroup)) {
    groups.resize(groupBytes / sizeof(NrGroup));
    prefs.getBytes("Groups", groups.data(), groupBytes);
    for(NrGroup &g : groups) g.name[sizeof(g.name) - 1] = '\0';
  }
  revision = prefs.getUInt("Rev", 1);
  selected = prefs.getUInt("Selected", 0);
  prefs.end();
  rebuildEntries();
}

int findEntry(const char *url)
{
  load();
  for(int i = 0; i < (int)entries.size(); ++i)
    if(!strcmp(entries[i].url, url)) return i;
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

String categoriesJSON()
{
  static const char *special[] = {"最近", "全部", "收藏"};
  static const int specialIds[] = {-3, -2, -1};
  String json = "[";
  int emitted = 0;
  for(int i = 0; i < 3; ++i) {
    if(emitted++) json += ",";
    int count = entries.size();
    if(specialIds[i] == -3) count = std::min(recentIds.size(), entries.size());
    else if(specialIds[i] == -1) {
      count = 0;
      for(const NrEntry &e : entries) if(contains(favorites, hashUrl(e.url))) ++count;
    }
    json += "{\"index\":" + String(specialIds[i]) + ",\"name\":\"" + special[i] +
            "\",\"count\":" + String(count) + ",\"custom\":false}";
  }
  for(int g = 0; g < RADIO_GROUP_COUNT; ++g) {
    if(emitted++) json += ",";
    int count = 0;
    for(const NrEntry &e : entries) if(e.builtin && e.group == g) ++count;
    json += "{\"index\":" + String(g) + ",\"name\":\"" + escapeJson(radioCategoryName(g)) +
            "\",\"count\":" + String(count) + ",\"custom\":false}";
  }
  for(const NrGroup &g : groups) {
    if(emitted++) json += ",";
    int count = 0;
    for(const NrEntry &e : entries) if(!e.builtin && e.group == g.id) ++count;
    json += "{\"index\":" + String(g.id) + ",\"name\":\"" + escapeJson(g.name) +
            "\",\"count\":" + String(count) + ",\"custom\":true}";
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
    if(category == -2) match = true;
    else if(category == -1) match = contains(favorites, id);
    else if(category == -3) match = contains(recentIds, id);
    else match = e.group == category;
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
  json += "\"categoryEditable\":true,";
  json += "\"customCategoryCount\":" + String(groups.size()) + ",";
  json += "\"customCategoryLimit\":" + String(NR_GROUP_LIMIT);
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
  return true;
}

bool handleAdd(AsyncWebServerRequest *request)
{
  const String name = param(request, "name");
  const String url = param(request, "url");
  const String groupParam = param(request, "group");
  const String groupName = param(request, "groupName");
  if(!validName(name, 96) || !validUrl(url))
    return (sendError(request, 400, "名称或直播地址无效"), false);
  if(findEntry(url.c_str()) >= 0)
    return (sendError(request, 409, "该地址已在列表中"), false);
  if((int)customs.size() >= NR_CUSTOM_LIMIT)
    return (sendError(request, 409, "自定义电台已达上限"), false);

  int group = groupParam.toInt();
  if(groupParam == "new") {
    if(!validName(groupName, 48) || (int)groups.size() >= NR_GROUP_LIMIT)
      return (sendError(request, 400, "分类名称无效或分类已满"), false);
    for(const NrGroup &g : groups)
      if(groupName == g.name) return (sendError(request, 409, "分类已存在"), false);
    if(groupName == "全部" || groupName == "收藏" || groupName == "最近")
      return (sendError(request, 400, "分类名称与系统分类冲突"), false);
    int id = NR_GROUP_BASE;
    while(std::any_of(groups.begin(), groups.end(), [id](const NrGroup &g) { return g.id == id; })) ++id;
    groups.push_back({(uint8_t)id, {}});
    strlcpy(groups.back().name, groupName.c_str(), sizeof(groups.back().name));
    group = id;
  } else {
    bool found = group == RADIO_GROUP_CNR;
    for(const NrGroup &g : groups) if((int)g.id == group) found = true;
    if(!found) return (sendError(request, 400, "分类已变化，请刷新后重试"), false);
  }

  NrCustom rec = {};
  rec.id = hashUrl(url.c_str());
  rec.group = (uint8_t)group;
  strlcpy(rec.name, name.c_str(), sizeof(rec.name));
  strlcpy(rec.url, url.c_str(), sizeof(rec.url));
  customs.push_back(rec);
  ++revision;
  if(!savePrefs()) {
    customs.pop_back();
    if(groupParam == "new") groups.pop_back();
    --revision;
    return (sendError(request, 503, "保存电台失败"), false);
  }
  rebuildEntries();
  sendStatus(request, 200);
  return true;
}

bool handleRemove(AsyncWebServerRequest *request)
{
  const String indexStr = param(request, "index");
  const String url = param(request, "url");
  if(!indexStr.length() || !validUrl(url))
    return (sendError(request, 400, "缺少序号或地址无效"), false);
  const int index = indexStr.toInt();
  int position = -1;
  for(int i = 0; i < (int)entries.size(); ++i)
    if(entries[i].index == index && url == entries[i].url) { position = i; break; }
  if(position < 0) return (sendError(request, 409, "列表已变化，请刷新后重试"), false);

  const NrEntry entry = entries[position];
  const uint32_t id = hashUrl(entry.url);
  if(entry.builtin) deletedBuiltins.push_back(id);
  else {
    for(int i = 0; i < (int)customs.size(); ++i)
      if(NR_CUSTOM_INDEX + i == entry.index) { customs.erase(customs.begin() + i); break; }
    groups.erase(std::remove_if(groups.begin(), groups.end(), [&customs](const NrGroup &g) {
      return std::none_of(customs.begin(), customs.end(),
                          [&g](const NrCustom &c) { return c.group == g.id; });
    }), groups.end());
  }
  favorites.erase(std::remove(favorites.begin(), favorites.end(), id), favorites.end());
  recentIds.erase(std::remove(recentIds.begin(), recentIds.end(), id), recentIds.end());
  if(currentStation == entry.index) currentStation = -1;
  if(lastSuccessfulStation == entry.index) lastSuccessfulStation = -1;
  ++revision;
  if(!savePrefs()) return (sendError(request, 503, "删除电台失败"), false);
  rebuildEntries();
  sendStatus(request, 200);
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
  if(index < 0) index = 0;
  if(index >= (int)entries.size()) index = entries.back().index;
  for(const NrEntry &e : entries) if(e.index == index) { selected = index; savePrefs(); return; }
}

int nrSelectedStation() { load(); return selected; }

int nrCurrentStationIndex() { load(); return currentStation; }

int nrCategoryCount()
{
  load();
  // Device menu uses RADIO_GROUP_COUNT slots (-1 favourites, 0 built-in groups);
  // Web categoriesJSON() additionally exposes custom groups.
  return RADIO_GROUP_COUNT;
}

int nrCategoryId(int position)
{
  load();
  if(position < RADIO_GROUP_COUNT) return position;
  const int i = position - RADIO_GROUP_COUNT;
  return (i >= 0 && i < (int)groups.size()) ? groups[i].id : -1;
}

const char *nrCategoryName(int id)
{
  load();
  if(id == -1) return "收藏";
  // Built-in names live here; Radio.cpp delegates to us, so do not call back.
  if(id == RADIO_GROUP_CNR) return "央广";
  if(id >= 0 && id < RADIO_GROUP_COUNT) return "";
  for(const NrGroup &g : groups) if((int)g.id == id) return g.name;
  return "";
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
      else if(pendingAction == NR_EXIT) { restoreAnalog(); networkMode = false; }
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
    if(target >= 0) currentStation = target;
    sendStatus(request, 202);
    return true;
  }
  if(action == "stop" || action == "exit") {
    const RadioPlayState ps = radioPlayState();
    const bool stopped = !radioActive() && (ps == RADIO_STOPPED || ps == RADIO_ERROR);
    if(stopped && (action == "exit" || networkMode)) {
      // Also recovers a pending/exiting state left by an earlier failed stop.
      if(action == "exit") { restoreAnalog(); networkMode = false; }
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
