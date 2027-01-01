// Deterministic host tests of the production audio command/retry/persistence logic.
// Stubs do not open a socket, decode media or access any device.
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#define COMMON_H
#define MENU_H
#define STORAGE_H
#define UTILS_H
#define STORAGE_PARTITION "settings"
#define CMD_RADIO 1
#define MUTE_FORCE 1
#define MUTE_MAIN 2
#define MUTE_SQUELCH 3
#define OUTPUT 1
#define HIGH 1
#define LOW 0
#define AUDIO_MUTE 3
#define PIN_AMP_EN 10
static uint32_t clockMs=100;
unsigned long millis() { return clockMs; }
void delay(int ms) { clockMs+=ms; }
void pinMode(int,int) {}
void digitalWrite(int,int) {}
void setCpuFrequencyMhz(int) {}
bool sweepBusy() { return false; }
bool muteOn(int,int=2) { return false; }
int currentCmd=CMD_RADIO;
uint8_t volume=22;
struct Receiver { void setAudioMute(bool) {} } rx;
size_t strlcpy(char *dst,const char *src,size_t n) { if(n) { std::strncpy(dst,src,n-1); dst[n-1]=0; } return std::strlen(src); }
#include "../main/Radio.cpp"
void pcm() { bool forward=false; audio_process_i2s(nullptr,64,&forward); assert(forward); serviceRadio(); }
void stop() { assert(radioStopRequest()); assert(!radioStopComplete()); serviceRadio(); assert(radioStopComplete()); }
void restartCatalog() {
  free(catalogEdits); catalogEdits=nullptr; memset(hiddenBuiltins,0,sizeof(hiddenBuiltins));
  catalogLoaded=false;catalogError="";status.currentStation=status.lastSuccessfulStation=-1;status.url[0]=0;
  loadCatalog();
}
// Single-source stations keep the existing retry tests independent of failover.
int S(int position) {
  for(int p=0;p<radioStationCount();++p) {
    int index=radioCategoryStationAt(RADIO_CATEGORY_ALL,p);RadioStation station;
    if(radioGetStation(index,station) && station.sourceCount==1 && position--==0) return index;
  }
  assert(false);return -1;
}
void testGroupedCatalog() {
  assert(radioStationCount()==113);
  unsigned sources=0;
  for(int p=0;p<radioStationCount();++p) {
    RadioStation a;assert(radioGetStation(radioCategoryStationAt(RADIO_CATEGORY_ALL,p),a));sources+=a.sourceCount;
    for(int q=0;q<p;++q) {
      RadioStation b;assert(radioGetStation(radioCategoryStationAt(RADIO_CATEGORY_ALL,q),b));
      assert(a.group!=b.group || !sameStationName(a.name,b.name));
    }
  }
  assert(sources==RADIO_CATALOG_COUNT && stationByUrl(radioCatalog[1].url)==0);
  Preferences prefs;uint32_t ids[]={stationId(radioCatalog[1].url),stationId(radioCatalog[0].url)};
  prefs.putUChar("CatalogV",2);prefs.putBytes("FavIDsV2",ids,sizeof(ids));prefs.putBytes("RecentIDs",ids,sizeof(ids));prefs.putUInt("LastGoodID",ids[0]);
  restartCatalog();assert(radioStationFavorite(0) && radioCategoryStationCount(RADIO_CATEGORY_FAVORITES)==1);
  assert(radioCategoryStationCount(RADIO_CATEGORY_RECENT)==1 && radioLastSuccessfulStation()==0);
  assert(!strcmp(radioAddStation("duplicate source",radioCatalog[1].url,0),"catalog_duplicate"));
  // Initial source failure selects its alternate, and PCM records one logical station.
  audio.connectResult=false;assert(radioPlayStation(0));serviceRadio();
  assert(radioPlayState()==RADIO_CONNECTING && !strcmp(radioStatus().url,radioCatalog[1].url));
  audio.connectResult=true;clockMs+=250;serviceRadio();pcm();
  assert(radioCurrentStationIndex()==0 && radioLastSuccessfulStation()==0);
  assert(radioCategoryStationCount(RADIO_CATEGORY_RECENT)==1);
  // A stall tries the other source once, then retains bounded reconnect attempts.
  audio.running=false;serviceRadio();audio.connectResult=false;clockMs+=250;serviceRadio();
  assert(radioStatus().retry==1);
  for(int wait:{1000,2000,4000}) { clockMs+=wait;serviceRadio(); }
  assert(radioPlayState()==RADIO_ERROR);
  // No-PCM startup timeout also advances to the alternate before reporting failure.
  audio.connectResult=true;radioPlayStation(0);serviceRadio();clockMs+=10001;serviceRadio();
  assert(radioPlayState()==RADIO_CONNECTING && !strcmp(radioStatus().url,radioCatalog[1].url));
  clockMs+=250;serviceRadio();clockMs+=10001;serviceRadio();assert(radioPlayState()==RADIO_ERROR);
  // Stop cancels a pending alternate; it must never start after acknowledgement.
  audio.connectResult=false;radioPlayStation(0);serviceRadio();int connections=audio.connections;
  stop();clockMs+=1000;serviceRadio();assert(audio.connections==connections);
  // Deleting while an alternate plays removes all sources but leaves temporary audio.
  audio.connectResult=true;radioPlay(radioCatalog[1].url);serviceRadio();pcm();
  assert(!*radioRemoveStation(0,radioCatalog[0].url));
  assert(radioPlayState()==RADIO_PLAYING && radioCurrentStationIndex()==-1 && !strcmp(radioStatus().url,radioCatalog[1].url));
  stop();clockMs+=800;serviceRadio();restartCatalog();
  assert(radioStationCount()==112 && stationByUrl(radioCatalog[0].url)==-1 && stationByUrl(radioCatalog[1].url)==-1);
  assert(!radioStationFavorite(0) && radioCategoryStationCount(RADIO_CATEGORY_RECENT)==0);
  // Old versions could delete only the primary: the surviving alternate stays visible.
  Preferences::values.clear();CatalogEdits edits={};edits.version=1;edits.removedCount=1;edits.removed[0]=stationId(radioCatalog[0].url);
  prefs.putBytes("StationsV1",&edits,offsetof(CatalogEdits,custom));restartCatalog();
  assert(radioStationCount()==113 && radioCategoryStationAt(RADIO_CATEGORY_ALL,0)==1);
  RadioStation remaining;assert(radioGetStation(1,remaining) && remaining.sourceCount==1);
  assert(!*radioRemoveStation(1,remaining.url));restartCatalog();assert(radioStationCount()==112);
  Preferences::values.clear();restartCatalog();dirtyVersion=savedVersion=0;
  std::puts("PASS: grouped catalogue, legacy favourites/history, all URLs retained, failover/timeout/cancellation, grouped deletion and restart");
}
void testCatalogEditing() {
  stop();
  const int base=radioStationCount(), customIndex=RADIO_CATALOG_COUNT;
  for(const auto &entry:radioCatalog) assert(radioValidUrl(entry.url));
  const int connects=audio.connections;
  auto revision=radioCatalogRevision();
  assert(!*radioAddStation("我的 <测试> 电台", "https://example.invalid/live", 2));
  assert(radioStationCount()==base+1 && radioCustomStationCount()==1 && radioCatalogRevision()==revision+1);
  RadioStation custom, original;
  assert(radioGetStation(customIndex,custom) && !custom.builtin && custom.group==2);
  assert(!strcmp(custom.name,"我的 <测试> 电台") && radioCategoryStationAt(2,radioCategoryStationCount(2)-1)==customIndex);
  assert(!strcmp(radioAddStation("重复",custom.url,0),"catalog_duplicate"));
  assert(radioGetStation(0,original));
  assert(!strcmp(radioAddStation("重复",original.url,0),"catalog_duplicate"));
  assert(!strcmp(radioAddStation(" ","https://example.invalid/blank",0),"catalog_invalid"));
  assert(!strcmp(radioAddStation("\xc0\xaf","https://example.invalid/invalid-utf8",0),"catalog_invalid"));
  assert(!strcmp(radioAddStation("\xe4\xb8","https://example.invalid/incomplete-utf8",0),"catalog_invalid"));
  assert(!strcmp(radioAddStation("测试","https://example.invalid/",99),"catalog_invalid"));
  for(const char *url:{"file:///x","http:///x","https://?x","https://user:pass@example.invalid/x","http://example.invalid:99999","http://example.invalid:\\x","http://exa mple/x","http://example.invalid:abc"}) assert(!radioValidUrl(url));
  assert(radioValidUrl("https://example.invalid:443/live?q=1") && radioValidUrl("http://[::1]:8000/live"));
  assert(audio.connections==connects); // all catalogue work is silent
  auto persisted=Preferences::values["StationsV1"];
  Preferences::failWrite=true;
  assert(!strcmp(radioAddStation("未保存","https://example.invalid/failure",0),"catalog_storage"));
  assert(!strcmp(radioRemoveStation(0,original.url),"catalog_storage"));
  Preferences::failWrite=false;
  assert(radioStationCount()==base+1 && Preferences::values["StationsV1"]==persisted && radioGetStation(0,original));
  failHeapAllocation=true;assert(!strcmp(radioRemoveStation(0,original.url),"catalog_memory"));failHeapAllocation=false;
  restartCatalog(); assert(radioStationCount()==base+1 && radioGetStation(customIndex,custom));
  assert(radioPlayStation(customIndex));serviceRadio();pcm();
  assert(radioSetFavorite(customIndex,true,custom.url));
  assert(!*radioRemoveStation(customIndex,custom.url));
  assert(radioPlayState()==RADIO_PLAYING && radioStatus().currentStation==-1 && !strcmp(radioStatus().url,custom.url));
  assert(!radioStationFavorite(customIndex) && !radioPlayStation(customIndex));
  for(int p=0;p<radioCategoryStationCount(RADIO_CATEGORY_RECENT);++p) assert(radioCategoryStationAt(RADIO_CATEGORY_RECENT,p)!=customIndex);
  assert(!*radioRemoveStation(0,original.url));
  assert(!radioGetStation(0,original) && radioStationCount()==base-1);
  stop();clockMs+=800;serviceRadio();restartCatalog();
  assert(radioStationCount()==base-1 && !radioGetStation(0,original) && !radioGetStation(customIndex,custom));
  // Slots do not shift on deletion; a stale client cannot remove/favourite a replacement.
  assert(!*radioAddStation("新电台","https://example.invalid/new",0));
  assert(!strcmp(radioRemoveStation(customIndex,"https://example.invalid/live"),"catalog_changed"));
  assert(!radioSetFavorite(customIndex,true,"https://example.invalid/live"));
  for(int i=1;i<RADIO_CUSTOM_LIMIT;++i) {
    char url[80];snprintf(url,sizeof(url),"https://example.invalid/custom/%d",i);
    assert(!*radioAddStation("测试容量",url,i%RADIO_GROUP_COUNT));
  }
  assert(radioCustomStationCount()==RADIO_CUSTOM_LIMIT);
  assert(!strcmp(radioAddStation("已满","https://example.invalid/full",0),"catalog_full"));
  restartCatalog();assert(radioCustomStationCount()==RADIO_CUSTOM_LIMIT);
  // All stations may be removed, including built-ins. Empty navigation cannot divide by zero.
  while(radioStationCount()) {
    int index=radioCategoryStationAt(RADIO_CATEGORY_ALL,0);RadioStation station;
    assert(radioGetStation(index,station));assert(!*radioRemoveStation(index,station.url));
  }
  radioCycleStation(1);radioCycleStation(-1);restartCatalog();
  assert(radioStationCount()==0 && radioCategoryStationAt(RADIO_CATEGORY_ALL,0)==-1 && !radioResume());
  assert(!*radioAddStation("恢复使用","https://example.invalid/restored",0));
  restartCatalog();assert(radioStationCount()==1);
  persisted=Preferences::values["StationsV1"];Preferences::values["StationsV1"]={1,2,3};restartCatalog();
  assert(!strcmp(radioCatalogError(),"catalog_corrupt"));
  assert(!strcmp(radioAddStation("不能覆盖","https://example.invalid/no",0),"catalog_corrupt"));
  assert(Preferences::values["StationsV1"].size()==3);
  Preferences::values["StationsV1"]=persisted;restartCatalog();assert(!*radioCatalogError() && radioStationCount()==1);
  std::puts("PASS: persistent catalogue add/remove, validation, duplicate/cap limits, write failure, restart, active deletion, stable slots and empty catalogue");
}
void testCustomCategories() {
  stop();Preferences::values.clear();restartCatalog();
  Preferences prefs;
  // Read an existing variable-length V1 catalogue, including its custom station.
  CatalogEdits legacy={};legacy.version=1;
  strlcpy(legacy.custom[0].name,"旧电台",sizeof(legacy.custom[0].name));
  strlcpy(legacy.custom[0].url,"https://example.invalid/legacy",sizeof(legacy.custom[0].url));
  legacy.custom[0].group=2;
  prefs.putBytes("StationsV1",&legacy,offsetof(CatalogEdits,custom)+sizeof(CustomStation));restartCatalog();
  RadioStation station;assert(radioGetStation(RADIO_CATALOG_COUNT,station)&&station.group==2);
  const int connections=audio.connections;
  auto persisted=Preferences::values["StationsV1"];
  Preferences::failWrite=true;
  assert(!strcmp(radioAddStation("新电台","https://example.invalid/group/a",-1," 本地电台 "),"catalog_storage"));
  Preferences::failWrite=false;
  assert(radioCustomCategoryCount()==0&&radioCustomStationCount()==1&&Preferences::values["StationsV1"]==persisted);
  assert(!*radioAddStation("新电台","https://example.invalid/group/a",-1," 本地电台 "));
  const int first=RADIO_CATALOG_COUNT+1, group=RADIO_GROUP_COUNT;
  assert(radioCustomCategoryCount()==1&&radioCategoryCount()==RADIO_GROUP_COUNT+4);
  assert(radioGetStation(first,station)&&station.group==group);
  char name[RADIO_GROUP_NAME_BYTES];assert(radioCategoryName(group,name,sizeof(name))&&!strcmp(name,"本地电台"));
  radioStationGroupName(first,name,sizeof(name));assert(!strcmp(name,"本地电台"));
  assert(radioCategoryStationAt(group,0)==first);
  assert(!*radioAddStation("第二台","https://example.invalid/group/b",-1,"本地电台"));
  assert(radioCustomCategoryCount()==1&&radioCategoryStationCount(group)==2);
  assert(!*radioAddStation("第三台","https://example.invalid/group/c",group,"本地电台"));
  assert(!*radioAddStation("央广台","https://example.invalid/group/builtin",-1,"央广"));
  assert(radioCustomCategoryCount()==1);
  for(const char *bad:{"", "   ", "全部电台", "我的收藏", "最近收听", "\xc0\xaf", "坏\n名称"})
    assert(!strcmp(radioAddStation("无效","https://example.invalid/group/invalid",-1,bad),"category_invalid"));
  char longName[49];memset(longName,'x',48);longName[48]=0;
  assert(!strcmp(radioAddStation("超长","https://example.invalid/group/invalid",-1,longName),"category_invalid"));
  restartCatalog();assert(!*radioCatalogError()&&radioCustomCategoryCount()==1&&radioCategoryStationCount(group)==3);
  assert(radioGetStation(RADIO_CATALOG_COUNT,station)&&!strcmp(station.name,"旧电台"));
  persisted=Preferences::values["StationsV1"];
  Preferences::values["StationsV1"].resize(offsetof(CatalogEdits,groups));restartCatalog();
  assert(!strcmp(radioCatalogError(),"catalog_corrupt")); // truncated V2 is never reinterpreted as V1
  Preferences::values["StationsV1"]=persisted;restartCatalog();
  for(int i=1;i<RADIO_CUSTOM_GROUP_LIMIT;++i) {
    char category[32],url[80];snprintf(category,sizeof(category),"自定义%d",i);snprintf(url,sizeof(url),"https://example.invalid/group/%d",i);
    assert(!*radioAddStation("电台",url,-1,category));
  }
  assert(!strcmp(radioAddStation("满了","https://example.invalid/group/full",-1,"额外分类"),"category_full"));
  assert(!strcmp(radioAddStation("重复地址","https://example.invalid/group/a",-1,"额外分类"),"catalog_duplicate"));
  assert(!*radioRemoveStation(first,"https://example.invalid/group/a"));assert(radioCustomCategoryCount()==RADIO_CUSTOM_GROUP_LIMIT);
  assert(!*radioRemoveStation(first+1,"https://example.invalid/group/b"));
  Preferences::failWrite=true;
  assert(!strcmp(radioRemoveStation(first+2,"https://example.invalid/group/c"),"catalog_storage"));
  Preferences::failWrite=false;assert(radioCategoryStationCount(group)==1);
  assert(!*radioRemoveStation(first+2,"https://example.invalid/group/c"));
  assert(!radioCategoryName(group,name,sizeof(name))&&radioCustomCategoryCount()==RADIO_CUSTOM_GROUP_LIMIT-1);
  assert(!*radioAddStation("新分类台","https://example.invalid/group/reused",-1,"其他电台"));
  assert(!strcmp(radioAddStation("旧窗口","https://example.invalid/group/stale",group,"本地电台"),"catalog_changed"));
  restartCatalog();assert(radioCategoryName(group,name,sizeof(name))&&!strcmp(name,"其他电台"));
  assert(audio.connections==connections);
  std::puts("PASS: atomic custom categories, V1 migration, V2 corruption, restart, reuse, validation, limits, stale clients and empty-category cleanup");
}
int main() {
  radioTick();
  testGroupedCatalog();
  assert(radioLastSuccessfulStation()==-1 && radioCategoryStationCount(RADIO_CATEGORY_RECENT)==0);
  assert(radioPlayStation(S(0))); assert(radioStatus().currentStation==S(0) && radioPlayState()==RADIO_CONNECTING);
  serviceRadio(); assert(radioPlayState()==RADIO_CONNECTING); // a connected socket is not playback
  pcm(); assert(radioPlayState()==RADIO_PLAYING && radioLastSuccessfulStation()==S(0));
  assert(radioCategoryStationAt(RADIO_CATEGORY_RECENT,0)==S(0));
  radioSetMuted(true); radioSetMuted(true); serviceRadio(); assert(audio.level==0 && audio.running);
  radioSetMuted(false); serviceRadio(); assert(!radioMuted() && audio.running);
  const auto revision = radioCatalogRevision();
  assert(!radioSetFavorite(-1, true) && !radioSetFavorite(StationSlots, true));
  assert(radioSetFavorite(S(0), true) && radioCatalogRevision()==revision+1);
  assert(radioSetFavorite(S(0), true) && radioCatalogRevision()==revision+1);
  assert(radioSetFavorite(S(0), false) && radioCatalogRevision()==revision+2);
  radioToggleMute(); serviceRadio(); assert(audio.level==0 && audio.running);
  radioToggleMute(); radioSetVolume(63); serviceRadio(); assert(audio.level==21);
  stop(); assert(radioStatus().currentStation==S(0));
  // Selecting quickly replaces queued work, and stopping before service cancels it altogether.
  int connections=audio.connections;
  radioPlayStation(S(1)); radioPlayStation(S(2)); serviceRadio(); assert(audio.connections==connections+1 && radioCurrentStationIndex()==S(2));
  stop(); connections=audio.connections; radioPlayStation(S(3)); stop(); assert(audio.connections==connections);
  // A stop arriving during connect cannot be overwritten by the old connection's result.
  audio.onConnect=[] { assert(radioStopRequest(true)); };
  radioPlayStation(S(4)); serviceRadio(); assert(radioStatus().stopping && !radioStopComplete());
  assert(!radioPlayStation(S(5))); serviceRadio(); assert(radioStopComplete()); radioFinishExit(); audio.onConnect=nullptr;
  // Failed targets and mere browsing never replace successful history.
  WiFi.state=0; radioPlayStation(S(5)); serviceRadio(); assert(radioPlayState()==RADIO_ERROR && radioLastSuccessfulStation()==S(0));
  radioSelectStation(S(10)); assert(radioLastSuccessfulStation()==S(0));
  WiFi.state=WL_CONNECTED; audio.connectResult=true; radioResume(); serviceRadio(); pcm(); assert(radioLastSuccessfulStation()==S(5));
  // A stall has bounded reconnect attempts with 1/2/4-second backoff.
  audio.running=false; serviceRadio(); assert(radioStatus().retry==1);
  audio.connectResult=false;
  clockMs+=1000; serviceRadio(); assert(radioStatus().retry==2);
  clockMs+=2000; serviceRadio(); assert(radioStatus().retry==3);
  clockMs+=4000; serviceRadio(); assert(radioPlayState()==RADIO_ERROR && !radioActive());
  // Initial connection timeout, with no decoded PCM, must not pollute recent stations.
  audio.connectResult=true; radioPlayStation(S(6)); serviceRadio(); clockMs+=10001; serviceRadio();
  assert(radioPlayState()==RADIO_ERROR && radioLastSuccessfulStation()==S(5));
  // PCM arriving during audio.loop can have a timestamp newer than this loop's start.
  radioPlayStation(S(7)); serviceRadio();
  audio.onLoop=[] { ++clockMs; bool forward; audio_process_i2s(nullptr,64,&forward); };
  serviceRadio(); serviceRadio(); assert(radioPlayState()==RADIO_PLAYING); audio.onLoop=nullptr;
  // Recent list deduplicates and is bounded to ten successful stations.
  for(int i=10;i<22;++i) { radioPlayStation(S(i)); serviceRadio(); pcm(); }
  assert(radioCategoryStationCount(RADIO_CATEGORY_RECENT)==10 && radioCategoryStationAt(RADIO_CATEGORY_RECENT,0)==S(21));
  radioPlayStation(S(18)); serviceRadio(); pcm(); assert(radioCategoryStationAt(RADIO_CATEGORY_RECENT,0)==S(18));
  for(int i=1;i<10;++i) assert(radioCategoryStationAt(RADIO_CATEGORY_RECENT,i)!=S(18));
  radioToggleFavorite(S(18)); clockMs+=800; serviceRadio(); assert(Preferences::values.count("FavIDsV2"));
  radioToggleFavorite(S(18)); clockMs+=800; serviceRadio(); assert(!Preferences::values.count("FavIDsV2"));
  stop(); catalogLoaded=false; recentCount=0; status.lastSuccessfulStation=-1; loadCatalog();
  assert(radioLastSuccessfulStation()==S(18) && radioCategoryStationAt(RADIO_CATEGORY_RECENT,0)==S(18) && !radioStationFavorite(S(18)));
  std::puts("PASS: PCM acknowledgement, command cancellation, exit lock, mute, retry limits, timeouts, recent history and persistence");
  testCatalogEditing();
  testCustomCategories();
}
