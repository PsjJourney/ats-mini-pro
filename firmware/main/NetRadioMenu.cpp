#include "Common.h"
#include "Menu.h"
#include "Radio.h"
#include "Utils.h"
#include "Storage.h"
#include "NetRadioMenu.h"
#include <freertos/FreeRTOS.h>

namespace {
RadioNavigation nav;
// Reconcile remembered positions when Web edits add/remove custom categories.
// Match both ID and name so a reused category slot cannot inherit another cursor.
struct CategorySnapshot { int id; char name[RADIO_GROUP_NAME_BYTES]; };
CategorySnapshot priorCategories[RadioNavigation::MaxCategories] = {};
int priorCategoryCount = 0;
static_assert(RADIO_CUSTOM_GROUP_LIMIT + 8 <= RadioNavigation::MaxCategories, "category cursor capacity");
void syncCategories() {
  CategorySnapshot next[RadioNavigation::MaxCategories] = {};
  int count = radioCategoryCount();
  if(count > RadioNavigation::MaxCategories) count = RadioNavigation::MaxCategories;
  bool changed = count != priorCategoryCount;
  for(int i = 0; i < count; ++i) {
    next[i].id = radioCategoryAt(i);
    radioCategoryName(next[i].id, next[i].name, sizeof(next[i].name));
    changed |= next[i].id != priorCategories[i].id || strcmp(next[i].name, priorCategories[i].name);
  }
  if(!changed) return;
  int cursors[RadioNavigation::MaxCategories];
  for(int &cursor : cursors) cursor = -1;
  int selected = 2, highlighted = 2;
  for(int i = 0; i < count; ++i) for(int j = 0; j < priorCategoryCount; ++j)
    if(next[i].id == priorCategories[j].id && !strcmp(next[i].name, priorCategories[j].name)) {
      cursors[i] = nav.stationCursors[j];
      if(j == nav.category) selected = i;
      if(j == nav.categoryCursor) highlighted = i;
    }
  if(nav.categoryCursor == priorCategoryCount && priorCategoryCount) highlighted = count; // Back
  memcpy(nav.stationCursors, cursors, sizeof(cursors));
  nav.category = selected; nav.categoryCursor = highlighted;
  memcpy(priorCategories, next, sizeof(next)); priorCategoryCount = count;
}
bool entered = false;
uint8_t analogVolume = 0;
uint32_t exitStarted = 0, noticeUntil = 0;
const char *notice = "";
struct RemoteCommand { NetRadioAction action; char url[256]; int value; uint32_t serial; };
RemoteCommand remoteQueue[8];
int remoteCount = 0;
bool remoteRunning = false, remoteEntering = false;
NetRadioRemoteStatus remoteStatus = {false, false, false, 0, 0, ""};
portMUX_TYPE remoteMux = portMUX_INITIALIZER_UNLOCKED;
struct RemoteLock {
  RemoteLock() { portENTER_CRITICAL(&remoteMux); }
  ~RemoteLock() { portEXIT_CRITICAL(&remoteMux); }
};

int category() { return radioCategoryAt(nav.category); }
int stationCount() { return radioCategoryStationCount(category()); }
int rowCount() {
  switch(nav.page) {
    case RadioPage::Stations: return stationCount() + 2; // category, stations, Back
    case RadioPage::Categories: return radioCategoryCount() + 1;
    case RadioPage::Actions: return 5;
    case RadioPage::ExitConfirm: return 3;
    default: return 0;
  }
}
void feedback(const char *text) { notice = text; noticeUntil = millis() + 2500; }
void openStations() {
  int initial = stationCount() ? 1 : 0;
  const int current = radioCurrentStationIndex();
  for(int i = 0; i < stationCount(); ++i)
    if(radioCategoryStationAt(category(), i) == current) { initial = i + 1; break; }
  nav.openStations(initial);
}
void startExit() {
  { RemoteLock lock;
    remoteStatus.exiting = true; remoteCount = 0;
    remoteStatus.completed = remoteStatus.requested; // queued actions are cancelled by exit
  }
  if(!radioStopRequest(true)) {
    if(radioStopComplete()) { netRadioPageLeave(); return; }
    { RemoteLock lock; remoteStatus.error = "stop_failed"; }
    feedback("停止失败，请重试"); return;
  }
  exitStarted = millis(); nav.page = RadioPage::Exiting;
}
const char *actionName(int index, const RadioStatus &s) {
  switch(index) {
    case 0: return radioStationFavorite(s.currentStation) ? "取消收藏当前电台" : "收藏当前电台";
    case 1: return s.muted ? "取消静音" : "静音";
    case 2: return s.stopping ? "正在停止" : s.state == RADIO_CONNECTING ? "取消连接" :
                   s.state == RADIO_PLAYING ? "停止播放" : s.state == RADIO_ERROR ? "重试连接" : "继续播放";
    case 3: return "退出网络电台";
    default: return "返回";
  }
}
} // namespace

void netRadioPageEnter() {
  syncCategories();
  { RemoteLock lock; remoteStatus.network = true; }
  if(!entered) {
    analogVolume = volume; entered = true;
    // Do not mute the shared amplifier when joining playback started over HTTP.
    if(!radioActive()) muteOn(MUTE_FORCE, true);
  }
  nav.page = RadioPage::Player;
  if(radioPlayState() == RADIO_STOPPED && radioLastSuccessfulStation() < 0) openStations();
}
void netRadioPageLeave() {
  if(!radioStopComplete()) { startExit(); return; }
  if(entered) {
    volume = analogVolume; rx.setVolume(volume);
    muteOn(MUTE_FORCE, muteOn(MUTE_MAIN) || muteOn(MUTE_SQUELCH));
    entered = false;
    prefsRequestSave(SAVE_ALL);
  }
  nav.page = RadioPage::Player;
  currentCmd = CMD_NONE;
  radioFinishExit();
  { RemoteLock lock; remoteStatus.network = false; remoteStatus.exiting = false; remoteStatus.error = ""; }
}
NetRadioRemoteStatus netRadioRemoteStatus() {
  RemoteLock lock;
  NetRadioRemoteStatus copy = remoteStatus;
  copy.pending = remoteCount || remoteRunning;
  if(remoteRunning && remoteEntering) copy.network = true;
  // Reserve analog controls as soon as a play command is accepted.
  for(int i = 0; i < remoteCount; ++i)
    if(remoteQueue[i].action == NetRadioAction::Play || remoteQueue[i].action == NetRadioAction::Resume) copy.network = true;
  return copy;
}
bool netRadioRequest(NetRadioAction action, const char *url, int value) {
  if(action == NetRadioAction::Play && (!url || strlen(url) >= 256 ||
      (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)))) return false;
  RemoteCommand command = {}; command.action = action; command.value = value;
  if(url) strlcpy(command.url, url, sizeof(command.url));
  RemoteLock lock;
  if(remoteStatus.exiting && action != NetRadioAction::Exit) return false;
  if(action == NetRadioAction::Exit) {
    remoteCount = 0; remoteStatus.exiting = true;
  } else {
    // Replace unsent transport commands; stop must never sit behind stale plays.
    for(int i = remoteCount - 1; i >= 0; --i) {
      const auto prior = remoteQueue[i].action;
      const bool transport = action == NetRadioAction::Play || action == NetRadioAction::Resume || action == NetRadioAction::Stop;
      const bool priorTransport = prior == NetRadioAction::Play || prior == NetRadioAction::Resume || prior == NetRadioAction::Stop;
      if((transport && priorTransport) || action == prior) {
        for(int j = i; j + 1 < remoteCount; ++j) remoteQueue[j] = remoteQueue[j+1];
        --remoteCount;
      }
    }
  }
  if(remoteCount == 8) return false;
  command.serial = ++remoteStatus.requested; remoteStatus.error = "";
  remoteQueue[remoteCount++] = command;
  return true;
}
bool netRadioRemoteTick() {
  RemoteCommand command;
  { RemoteLock lock;
    if(!remoteCount) return false;
    command = remoteQueue[0];
    for(int i = 0; i + 1 < remoteCount; ++i) remoteQueue[i] = remoteQueue[i+1];
    --remoteCount; remoteRunning = true;
    remoteEntering = command.action == NetRadioAction::Play || command.action == NetRadioAction::Resume;
  }
  const char *error = "";
  const bool play = command.action == NetRadioAction::Play || command.action == NetRadioAction::Resume;
  if(play && (sweepBusy() || getWiFiStatus() != 2)) error = sweepBusy() ? "scan_busy" : "wifi_disconnected";
  else if(play) {
    if(!entered) { currentCmd = CMD_RADIO; netRadioPageEnter(); }
    const RadioStatus s = radioStatus();
    RadioStation entry;
    const bool catalogMatch = radioGetStation(s.currentStation, entry) && !strcmp(entry.url, command.url);
    const bool same = s.state == RADIO_PLAYING && !s.stopping &&
      (command.action == NetRadioAction::Resume || !strcmp(s.url, command.url) || catalogMatch);
    if(!same && !(command.action == NetRadioAction::Resume ? radioResume() : radioPlay(command.url))) error = "play_rejected";
  } else if(command.action == NetRadioAction::Exit) {
    if(!entered && radioStopComplete()) netRadioPageLeave();
    else startExit();
  } else if(command.action == NetRadioAction::Stop) {
    if(!radioStopComplete() && !radioStopRequest()) error = "stop_failed";
  } else if(!entered) error = "not_network_mode";
  else if(command.action == NetRadioAction::Volume) {
    volume = RadioNavigation::bounded(command.value, 64);
    radioSetMuted(false); radioSetVolume(volume);
  } else if(command.action == NetRadioAction::Mute) radioSetMuted(command.value != 0);
  { RemoteLock lock;
    remoteRunning = false;
    if((int32_t)(command.serial - remoteStatus.completed) > 0) remoteStatus.completed = command.serial;
    if(*error) remoteStatus.error = error;
  }
  return true;
}
bool netRadioPageTick() {
  const bool changed = netRadioRemoteTick();
  if(currentCmd != CMD_RADIO || nav.page != RadioPage::Exiting) return changed;
  if(radioStopComplete()) { netRadioPageLeave(); return true; }
  if(millis() - exitStarted >= 5000) { RemoteLock lock; remoteStatus.error = "stop_timeout"; }
  return changed;
}
void netRadioRotate(int delta) {
  syncCategories();
  if(nav.page == RadioPage::Player) {
    volume = RadioNavigation::bounded((int)volume + delta, 64);
    if(radioMuted()) radioToggleMute();
    radioSetVolume(volume);
  } else nav.rotate(delta, rowCount());
}
void netRadioClick(bool shortPress) {
  syncCategories();
  if(nav.page == RadioPage::Exiting) {
    if(shortPress && millis() - exitStarted >= 5000) startExit();
    return;
  }
  if(!shortPress) {
    if(nav.page == RadioPage::Player) nav.openActions(); else nav.back();
    return;
  }
  const int count = rowCount(), cursor = nav.cursor(count);
  if(nav.page != RadioPage::Player && cursor == count - 1) { nav.back(); return; }
  switch(nav.page) {
    case RadioPage::Player: openStations(); break;
    case RadioPage::Stations:
      if(cursor == 0) nav.openCategories();
      else {
        const int index = radioCategoryStationAt(category(), cursor - 1);
        const RadioStatus s = radioStatus();
        if(index < 0) return;
        if(!(s.currentStation == index && s.state == RADIO_PLAYING && !s.stopping) && !radioPlayStation(index)) {
          feedback("操作失败，请重试"); return;
        }
        nav.page = RadioPage::Player;
      }
      break;
    case RadioPage::Categories: nav.category = cursor; openStations(); break;
    case RadioPage::Actions: {
      const RadioStatus s = radioStatus();
      if(cursor == 3) {
        if(s.state == RADIO_STOPPED && !s.active && !s.stopping) startExit();
        else nav.confirmExit();
        return;
      }
      if(cursor == 0) {
        if(s.currentStation < 0) feedback("请先选择目录中的电台");
        else {
          radioToggleFavorite(s.currentStation);
          feedback(radioStationFavorite(s.currentStation) ? "已加入收藏" : "已取消收藏");
        }
      } else if(cursor == 1) {
        radioToggleMute(); feedback(radioMuted() ? "已静音，直播连接保留" : "已取消静音");
      } else if(cursor == 2) {
        if(s.stopping) return;
        bool ok = (s.state == RADIO_PLAYING || s.state == RADIO_CONNECTING) ? radioStopRequest() : radioResume();
        if(!ok) feedback("操作失败，请重试");
      }
      nav.page = RadioPage::Player;
      break;
    }
    case RadioPage::ExitConfirm:
      if(cursor == 0) nav.page = RadioPage::Player;
      else startExit();
      break;
    default: break;
  }
}
const char *netRadioNotice() { return (int32_t)(noticeUntil - millis()) > 0 ? notice : ""; }
void netRadioGetView(NetRadioView &view) {
  syncCategories();
  view = {}; view.page = nav.page;
  const RadioStatus s = radioStatus();
  const int count = rowCount(), cursor = nav.cursor(count);
  const char *name = s.station[0] ? s.station : "网络电台";
  char categoryName[RADIO_GROUP_NAME_BYTES];
  radioCategoryName(category(), categoryName, sizeof(categoryName));
  switch(nav.page) {
    case RadioPage::Stations:
      snprintf(view.title, sizeof(view.title), "%s  %s", categoryName, cursor == 0 ? "分类" : cursor == count - 1 ? "返回" : "");
      if(cursor > 0 && cursor < count - 1)
        snprintf(view.title, sizeof(view.title), "%s  %d/%d", categoryName, cursor, count - 2);
      if(count == 2) strlcpy(view.detail, category() == RADIO_CATEGORY_FAVORITES ? "暂无收藏" : "暂无收听记录", sizeof(view.detail));
      else snprintf(view.detail, sizeof(view.detail), "%s%s", s.state == RADIO_PLAYING ? "正在听：" : "当前台：", name);
      break;
    case RadioPage::Categories: strlcpy(view.title, "切换分类", sizeof(view.title)); break;
    case RadioPage::Actions: strlcpy(view.title, "播放操作", sizeof(view.title)); break;
    case RadioPage::ExitConfirm:
      strlcpy(view.title, "停止网络播放？", sizeof(view.title));
      strlcpy(view.detail, "退出将恢复普通收音", sizeof(view.detail)); break;
    case RadioPage::Exiting:
      strlcpy(view.title, "正在退出", sizeof(view.title));
      strlcpy(view.detail, millis() - exitStarted >= 5000 ? "停止超时，短按重试" : "正在停止网络播放", sizeof(view.detail)); break;
    default: break;
  }
  view.rowCount = count < 4 ? count : 4;
  const int start = RadioNavigation::bounded(cursor - 1, count - view.rowCount + 1);
  for(int i = 0; i < view.rowCount; ++i) {
    const int position = start + i;
    NetRadioRow &row = view.rows[i]; row.selected = position == cursor; row.back = position == count - 1;
    if(row.back) strlcpy(row.text, "返回", sizeof(row.text));
    else if(nav.page == RadioPage::Stations) {
      if(position == 0) strlcpy(row.text, "切换分类", sizeof(row.text));
      else {
        int index = radioCategoryStationAt(category(), position - 1);
        RadioStation station;
        if(!radioGetStation(index, station)) continue;
        strlcpy(row.text, station.name, sizeof(row.text));
        row.playing = index == s.currentStation && s.state == RADIO_PLAYING && !s.stopping;
        row.favorite = radioStationFavorite(index);
      }
    } else if(nav.page == RadioPage::Categories) {
      const int cat = radioCategoryAt(position);
      radioCategoryName(cat, categoryName, sizeof(categoryName));
      snprintf(row.text, sizeof(row.text), "%s (%d)", categoryName, radioCategoryStationCount(cat));
    } else if(nav.page == RadioPage::Actions) strlcpy(row.text, actionName(position, s), sizeof(row.text));
    else strlcpy(row.text, position == 0 ? "继续收听" : "退出，返回收音", sizeof(row.text));
  }
}
