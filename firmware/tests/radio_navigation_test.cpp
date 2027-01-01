// Host regression tests exercise the production controller and button tracker.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#define COMMON_H
#define MENU_H
#define STORAGE_H
#define UTILS_H
#define CMD_NONE 0
#define CMD_RADIO 1
#define MUTE_FORCE 1
#define MUTE_MAIN 2
#define MUTE_SQUELCH 3
#define SAVE_ALL 7
static uint32_t clockMs = 0;
unsigned long millis() { return clockMs; }
static bool scanning = false;
static int wifiStatus = 2;
bool sweepBusy() { return scanning; }
int getWiFiStatus() { return wifiStatus; }
int currentCmd = CMD_RADIO;
uint8_t volume = 20;
struct Receiver { int restoredVolume = -1; void setVolume(int v) { restoredVolume = v; } } rx;
int saved = 0, muteCalls = 0;
void prefsRequestSave(int) { ++saved; }
bool mainMuted=false, squelchMuted=false, forceMuted=false;
bool muteOn(int reason, int state = 2) {
  bool &target = reason==MUTE_MAIN ? mainMuted : reason==MUTE_SQUELCH ? squelchMuted : forceMuted;
  if(state != 2) { ++muteCalls; target=state!=0; }
  return target;
}
int clamp_range(int n, int delta, int lo, int hi) { return std::max(lo,std::min(hi,n+delta)); }
size_t strlcpy(char *dst,const char *src,size_t size) { if(size) { std::strncpy(dst,src,size-1); dst[size-1]=0; } return std::strlen(src); }
#include "../main/Radio.h"
static RadioStatus fake = {RADIO_PLAYING,false,false,false,0,1,1,"","",""};
static bool fav = false, stopAccepted = true, playLocked = false;
static int playCalls = 0, stopCalls = 0, level = 0;
RadioStatus radioStatus() { return fake; }
RadioPlayState radioPlayState() { return fake.state; }
bool radioActive() { return fake.active || fake.state == RADIO_CONNECTING || fake.state == RADIO_PLAYING || fake.stopping; }
int radioLastSuccessfulStation() { return fake.lastSuccessfulStation; }
int radioCurrentStationIndex() { return fake.currentStation; }
bool radioMuted() { return fake.muted; }
void radioToggleMute() { fake.muted = !fake.muted; }
void radioSetMuted(bool muted) { fake.muted = muted; }
void radioSetVolume(uint8_t v) { level = v; }
bool radioPlayStation(int i) { if(playLocked) return false; ++playCalls; fake.currentStation=i; fake.state=RADIO_CONNECTING; return true; }
bool radioPlay(const char *url) { strlcpy(fake.url,url,sizeof(fake.url)); return radioPlayStation(0); }
bool radioResume() { return radioPlayStation(fake.currentStation); }
bool radioStopRequest(bool exiting) { ++stopCalls; if(!stopAccepted) return false; fake.stopping=true; playLocked |= exiting; return true; }
bool radioStopComplete() { return !fake.active && !fake.stopping && fake.state==RADIO_STOPPED; }
void radioFinishExit() { playLocked=false; }
bool radioStationFavorite(int) { return fav; }
void radioToggleFavorite(int) { fav=!fav; }
static int categoryIds[16]={-3,-1,-2,0,1};
static int categoryCount=5;
int radioCategoryCount() { return categoryCount; }
int radioCategoryAt(int p) { return p>=0&&p<categoryCount?categoryIds[p]:-4; }
int radioCategoryStationCount(int c) { return c==-1?(fav?1:0):c==-3?0:c==-2?3:2; }
int radioCategoryStationAt(int c,int p) { return p>=0 && p<radioCategoryStationCount(c)?(c==-1?1:p):-1; }
bool radioCategoryName(int, char *name, size_t capacity) { strlcpy(name,"分类",capacity); return true; }
bool radioGetStation(int i, RadioStation &station) { station={}; strlcpy(station.url,"http://test/primary",sizeof(station.url)); strlcpy(station.name,i==0?"电台甲":i==1?"电台乙":"电台丙",sizeof(station.name)); return i>=0 && i<3; }
#include "../main/NetRadioMenu.cpp"
#include "../main/Button.cpp"

NetRadioView view() { NetRadioView v; netRadioGetView(v); return v; }
void endOfList() { netRadioRotate(100); }
void testNavigation() {
  netRadioPageEnter(); assert(view().page==RadioPage::Player);
  netRadioRotate(100); assert(volume==63 && level==63);
  netRadioRotate(-100); assert(volume==0);
  netRadioClick(true); assert(view().page==RadioPage::Stations);
  assert(nav.cursor(5)==2 && view().rows[1].selected); // current station, scrolled into view
  netRadioRotate(1); assert(playCalls==0 && fake.currentStation==1);
  endOfList(); netRadioClick(true); assert(view().page==RadioPage::Player && playCalls==0);
  netRadioClick(true); assert(nav.cursor(5)==4); // explicit Back position remembered
  netRadioRotate(-100); netRadioClick(true); assert(view().page==RadioPage::Categories);
  endOfList(); netRadioClick(true); assert(view().page==RadioPage::Stations && nav.category==2 && nav.cursor(5)==0);
  netRadioClick(true); netRadioRotate(-1); netRadioClick(true); // empty favourites
  assert(view().rowCount==2 && view().rows[1].back);
  netRadioRotate(1); netRadioClick(true); assert(view().page==RadioPage::Player);
  netRadioClick(false); assert(view().page==RadioPage::Actions);
  endOfList(); netRadioClick(true); assert(view().page==RadioPage::Player && !fav);
  netRadioClick(false); netRadioClick(true); assert(fav);
  netRadioClick(false); netRadioRotate(1); netRadioClick(true); assert(fake.muted && playCalls==0);
  netRadioRotate(1); assert(!fake.muted);
  // Every list's final Back and long press have identical destinations and no audio effects.
  for(auto page : {RadioPage::Stations,RadioPage::Categories,RadioPage::Actions,RadioPage::ExitConfirm}) {
    nav.page=page; auto original=nav; int plays=playCalls,stops=stopCalls;
    endOfList(); netRadioClick(true); auto destination=nav.page;
    nav=original; netRadioClick(false); assert(nav.page==destination);
    assert(playCalls==plays && stopCalls==stops);
  }
  // Confirming the playing station must not reconnect, unlike retrying an errored station.
  nav.category=2; nav.stationCursors[2]=2; nav.page=RadioPage::Stations;
  netRadioClick(true); assert(playCalls==0 && view().page==RadioPage::Player);
  fake.state=RADIO_ERROR; nav.page=RadioPage::Stations; netRadioClick(true); assert(playCalls==1);
  fake.state=RADIO_PLAYING;
  netRadioClick(false); netRadioRotate(3); netRadioClick(true);
  assert(view().page==RadioPage::ExitConfirm && nav.exitCursor==0);
  netRadioClick(true); assert(view().page==RadioPage::Player && stopCalls==0);
  netRadioClick(false); netRadioRotate(3); netRadioClick(true); netRadioRotate(1); netRadioClick(true);
  assert(view().page==RadioPage::Exiting && playLocked && fake.stopping);
  assert(!netRadioPageTick() && currentCmd==CMD_RADIO && rx.restoredVolume==-1);
  clockMs+=6000; assert(std::strstr(view().detail,"超时"));
  netRadioClick(true); assert(stopCalls==2 && rx.restoredVolume==-1);
  fake.state=RADIO_STOPPED; fake.stopping=false;
  assert(netRadioPageTick() && currentCmd==CMD_NONE && rx.restoredVolume==20 && !playLocked);
}
void testButton() {
  clockMs=10000; ButtonTracker button;
  button.update(true,0,650); clockMs+=649; assert(!button.update(true,0,650).isLongPressed);
  ++clockMs; assert(button.update(true,0,650).isLongPressed);
  clockMs+=3000; assert(!button.update(true,0,650).isLongPressed);
  auto released=button.update(false,0,650); assert(!released.wasClicked && !released.wasShortPressed);
  button.update(true,0,650); clockMs+=150; assert(button.update(false,0,650).wasClicked);
  button.update(true,0); clockMs+=650; assert(!button.update(true,0).isLongPressed);
  clockMs+=1350; assert(button.update(true,0).isLongPressed);
}
void testRemote() {
  mainMuted=true;
  volume=18; fake.state=RADIO_STOPPED; fake.active=false; fake.stopping=false;
  assert(netRadioRequest(NetRadioAction::Play,"http://test/one"));
  assert(netRadioRemoteStatus().network && netRadioRemoteStatus().pending);
  assert(netRadioRequest(NetRadioAction::Play,"http://test/two"));
  int calls=playCalls; assert(netRadioRemoteTick()); assert(playCalls==calls+1 && !strcmp(fake.url,"http://test/two"));
  assert(currentCmd==CMD_RADIO && entered && analogVolume==18);
  assert(netRadioRequest(NetRadioAction::Volume,nullptr,37)); netRadioRemoteTick(); assert(volume==37 && level==37);
  assert(netRadioRequest(NetRadioAction::Mute,nullptr,1)); netRadioRemoteTick(); assert(fake.muted);
  assert(netRadioRequest(NetRadioAction::Volume,nullptr,38)); netRadioRemoteTick(); assert(!fake.muted);
  fake.state=RADIO_PLAYING; calls=playCalls;
  assert(netRadioRequest(NetRadioAction::Play,"http://test/two")); netRadioRemoteTick(); assert(playCalls==calls);
  assert(netRadioRequest(NetRadioAction::Play,"http://test/primary")); netRadioRemoteTick(); assert(playCalls==calls); // active alternate is the same station
  assert(netRadioRequest(NetRadioAction::Stop));netRadioRemoteTick();fake.state=RADIO_STOPPED;fake.stopping=false;
  assert(netRadioRemoteStatus().network && volume==38);
  assert(netRadioRequest(NetRadioAction::Play,"http://test/three"));
  assert(netRadioRequest(NetRadioAction::Exit));assert(!netRadioRequest(NetRadioAction::Play,"http://test/four"));
  netRadioRemoteTick(); assert(playCalls==calls && netRadioRemoteStatus().exiting && volume==38);
  fake.state=RADIO_STOPPED;fake.stopping=false;netRadioPageTick();
  assert(currentCmd==CMD_NONE && volume==18 && !netRadioRemoteStatus().network && !netRadioRemoteStatus().exiting);
  assert(forceMuted && mainMuted); // network volume changes preserve analog mute
  wifiStatus=0;assert(netRadioRequest(NetRadioAction::Resume));netRadioRemoteTick();
  assert(!netRadioRemoteStatus().network && !strcmp(netRadioRemoteStatus().error,"wifi_disconnected"));wifiStatus=2;
  assert(netRadioRequest(NetRadioAction::Exit));netRadioRemoteTick();assert(!netRadioRemoteStatus().exiting);
  scanning=true;assert(netRadioRequest(NetRadioAction::Resume));netRadioRemoteTick();
  assert(!netRadioRemoteStatus().network && !strcmp(netRadioRemoteStatus().error,"scan_busy"));scanning=false;
  assert(netRadioRequest(NetRadioAction::Resume));netRadioRemoteTick();
  assert(netRadioRequest(NetRadioAction::Volume,nullptr,50));
  startExit(); // a physical exit cancels and acknowledges queued Web operations
  assert(!netRadioRemoteStatus().pending && netRadioRemoteStatus().completed==netRadioRemoteStatus().requested);
  assert(volume==18);
  fake.state=RADIO_STOPPED;fake.stopping=false;netRadioPageTick();
}
void testMainLoopTick() {
  // Use the entry point called on every production loop, without the analog RSSI path.
  for(auto state : {RADIO_CONNECTING, RADIO_PLAYING, RADIO_ERROR, RADIO_STOPPED}) {
    volume=18; fake.state=RADIO_STOPPED; fake.active=false; fake.stopping=false;
    assert(netRadioRequest(NetRadioAction::Play,"http://test/local.wav"));
    assert(netRadioPageTick());
    assert(currentCmd==CMD_RADIO && !netRadioRemoteStatus().pending);
    fake.state=state; fake.active=state==RADIO_PLAYING;
    assert(netRadioRequest(NetRadioAction::Volume,nullptr,25));
    assert(netRadioPageTick() && volume==25);
    assert(netRadioRequest(NetRadioAction::Mute,nullptr,1));
    assert(netRadioPageTick() && fake.muted);
    assert(netRadioRequest(NetRadioAction::Exit));
    assert(netRadioPageTick());
    assert(!netRadioRemoteStatus().pending && fake.stopping && currentCmd==CMD_RADIO);
    assert(netRadioRemoteStatus().completed==netRadioRemoteStatus().requested);
    assert(!netRadioPageTick()); // wait for the audio task's stop acknowledgement
    fake.active=false; fake.stopping=false; fake.state=RADIO_STOPPED;
    assert(netRadioPageTick() && currentCmd==CMD_NONE && volume==18);
    assert(!netRadioRemoteStatus().network && !netRadioRemoteStatus().exiting);
  }
}
void testCategoryChanges() {
  syncCategories(); nav.category=4;nav.stationCursors[4]=2;nav.page=RadioPage::Stations;
  categoryIds[5]=5;categoryIds[6]=6;categoryCount=7;syncCategories();
  assert(nav.category==4 && nav.stationCursors[4]==2);
  nav.category=6;nav.stationCursors[6]=1;
  categoryIds[5]=6;categoryCount=6;syncCategories();
  assert(nav.category==5 && nav.stationCursors[5]==1); // earlier category removed
  categoryCount=5;syncCategories();assert(nav.category==2); // selected category removed
  categoryIds[5]=7;categoryCount=6;nav.page=RadioPage::Categories;nav.categoryCursor=5;
  syncCategories();assert(nav.categoryCursor==6); // Back stays the last row
  endOfList();netRadioClick(true);assert(nav.page==RadioPage::Stations);
}
int main() { testNavigation(); testButton(); testRemote(); testMainLoopTick(); testCategoryChanges(); std::puts("PASS: navigation, dynamic categories, button timing, remote command ordering, main-loop dispatch, mode restoration and failures"); }
