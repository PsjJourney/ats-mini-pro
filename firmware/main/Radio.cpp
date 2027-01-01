#include "Common.h"
#include "Radio.h"
#include "Utils.h"
#include "Storage.h"
#include "Menu.h"

#include <Preferences.h>
#include <Audio.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <esp_rom_sys.h>
#include <vector>
#include <algorithm>
#include "RadioCatalog.h"

#define RADIO_DAC_POWER 14
#define RADIO_I2S_BCLK  12
#define RADIO_I2S_LRC   13
#define RADIO_I2S_DOUT  11
#define RADIO_URL_MAX   256
#define RADIO_TASK_STACK 16384
#define RADIO_TASK_PRIO  6

namespace {

enum RadioCommandType : uint8_t {
  RADIO_CMD_PLAY, RADIO_CMD_STOP, RADIO_CMD_MUTE, RADIO_CMD_VOLUME
};

struct RadioCommand {
  RadioCommandType type;
  uint8_t value;
  char url[RADIO_URL_MAX];
};

Audio audio;
QueueHandle_t commandQueue = nullptr;
TaskHandle_t radioTaskHandle = nullptr;
bool active = false;
volatile RadioPlayState playState = RADIO_STOPPED;
bool muted = false;
bool dacPowered = false;
char stationName[128] = "";
char streamTitle[256] = "";
char lastUrl[RADIO_URL_MAX] = "";

static const RadioCatalogEntry *stations = radioCatalog;

static Preferences radioPrefs;
static std::vector<uint32_t> favoriteIds;

static uint32_t radioStationId(const char *url)
{
  uint32_t hash = 2166136261U;
  for(const unsigned char *p = (const unsigned char *)url; *p; ++p) {
    hash ^= *p;
    hash *= 16777619U;
  }
  return hash;
}
static int selectedStation = 0;
static bool catalogLoaded = false;

void copyText(char *dst, size_t size, const char *src)
{
  if(!src) src = "";
  strlcpy(dst, src, size);
}

void enterNetworkAudio()
{
  if(active) return;

  // The analog and network paths share GPIO3/GPIO10. Silence both before switching.
  muteOn(MUTE_FORCE, true);
  rx.setAudioMute(true);

  pinMode(RADIO_DAC_POWER, OUTPUT);
  digitalWrite(RADIO_DAC_POWER, HIGH);
  dacPowered = true;
  delay(50);

  WiFi.setSleep(false);
  setCpuFrequencyMhz(240);
  audio.setPinout(RADIO_I2S_BCLK, RADIO_I2S_LRC, RADIO_I2S_DOUT);
  audio.setVolume(muted ? 0 : (volume * 21 + 31) / 63);

  // Network-audio polarity is the reverse of the analog muteOn() path.
  digitalWrite(AUDIO_MUTE, LOW);
  digitalWrite(PIN_AMP_EN, HIGH);
  active = true;
}

void leaveNetworkAudio()
{
  if(!active && !dacPowered) return;

  audio.stopSong();
  digitalWrite(PIN_AMP_EN, LOW);
  digitalWrite(AUDIO_MUTE, HIGH);
  if(dacPowered) {
    digitalWrite(RADIO_DAC_POWER, LOW);
    dacPowered = false;
  }
  active = false;
  playState = RADIO_STOPPED;
  // Keep modem sleep disabled when the device is serving the Web interface.
  WiFi.setSleep(wifiModeIdx == NET_OFF || wifiModeIdx == NET_SYNC);

  // Restore the SI4732 analog path after the network DAC has been powered down,
  // but keep it silenced while the Net Radio browser page is still open.
  if(currentCmd != CMD_RADIO) {
    if(muteOn(MUTE_MAIN) || muteOn(MUTE_SQUELCH)) muteOn(MUTE_FORCE, true);
    else muteOn(MUTE_FORCE, false);
  }
  setCpuFrequencyMhz(80);
}

bool sendCommand(RadioCommandType type, const char *url = nullptr, uint8_t value = 0)
{
  if(!commandQueue) return false;
  RadioCommand cmd = {};
  cmd.type = type;
  cmd.value = value;
  if(url) copyText(cmd.url, sizeof(cmd.url), url);
  return xQueueSend(commandQueue, &cmd, 0) == pdTRUE;
}

void executeCommand(const RadioCommand &cmd)
{
  switch(cmd.type) {
    case RADIO_CMD_STOP:
      leaveNetworkAudio();
      break;
    case RADIO_CMD_MUTE:
      audio.setVolume(muted ? 0 : (volume * 21 + 31) / 63);
      break;
    case RADIO_CMD_VOLUME:
      audio.setVolume(muted ? 0 : (cmd.value * 21 + 31) / 63);
      break;
    case RADIO_CMD_PLAY:
      playState = RADIO_STOPPED;
      if(sweepBusy() || WiFi.status() != WL_CONNECTED) {
        playState = RADIO_ERROR;
        return;
      }
      if(active) audio.stopSong();
      enterNetworkAudio();
      copyText(lastUrl, sizeof(lastUrl), cmd.url);
      stationName[0] = '\0';
      streamTitle[0] = '\0';
      playState = RADIO_CONNECTING;
      if(!audio.connecttohost(cmd.url)) {
        leaveNetworkAudio();
        playState = RADIO_ERROR;
      }
      break;
  }
}

void radioTask(void *)
{
  uint32_t lastLoop = 0;
  uint32_t nextDiagnostic = millis() + 10000;
  uint32_t maxLoopGap = 0;

  for(;;) {
    RadioCommand cmd;
    if(xQueueReceive(commandQueue, &cmd, pdMS_TO_TICKS(5)) == pdTRUE)
      executeCommand(cmd);

    const uint32_t now = millis();
    if(active) {
      if(lastLoop) {
        const uint32_t gap = now - lastLoop;
        if(gap > maxLoopGap) maxLoopGap = gap;
      }
      lastLoop = now;
      audio.loop();
      // HTTP/header/decoder failures can stop Audio without an EOF callback.
      // Release the audio path so the UI can retry and analog controls work again.
      if(!audio.isRunning() || playState == RADIO_ERROR) {
        leaveNetworkAudio();
        playState = RADIO_ERROR;
        continue;
      }
      // AudioI2S only reports the first decoded audio after headers and buffers arrive.
      // Keep CONNECTING distinct until actual encoded audio is available for playback.
      if(playState == RADIO_CONNECTING && audio.inBufferFilled() > 8192)
        playState = RADIO_PLAYING;
      if(now >= nextDiagnostic) {
        esp_rom_printf("Radio diag: in=%u free=%u size=%u task_gap=%u ms cpu=%u MHz\n",
                       (unsigned)audio.inBufferFilled(), (unsigned)audio.inBufferFree(),
                       (unsigned)audio.getInBufferSize(), (unsigned)maxLoopGap,
                       (unsigned)getCpuFrequencyMhz());
        nextDiagnostic = now + 10000;
        maxLoopGap = 0;
      }
    } else {
      lastLoop = 0;
      // Keep the diagnostic timestamp aligned when playback is stopped.
      nextDiagnostic = now + 10000;
    }
  }
}

} // namespace

// AudioI2S 3.4.0 uses weak callbacks. All callbacks run on radioTask.
void audio_info(const char *text) { if(text) esp_rom_printf("Audio: %s\n", text); }
void audio_showstation(const char *text) { copyText(stationName, sizeof(stationName), text); }
void audio_showstreamtitle(const char *text) { copyText(streamTitle, sizeof(streamTitle), text); }
void audio_eof_stream(const char *text)
{
  esp_rom_printf("Radio stream ended: %s\n", text ? text : "");
  if(active) playState = RADIO_ERROR;
}

bool radioPlay(const char *url)
{
  if(!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) return false;
  if(strlen(url) >= RADIO_URL_MAX) return false;
  for(int i = 0; i < radioStationCount(); i++)
    if(!strcmp(url, stations[i].url)) { selectedStation = i; break; }
  return sendCommand(RADIO_CMD_PLAY, url);
}

bool radioStopRequest()
{
  return sendCommand(RADIO_CMD_STOP);
}

static void radioLoadCatalog()
{
  if(catalogLoaded) return;
  if(!radioPrefs.begin("radio", false, STORAGE_PARTITION)) return;

  // Replace only the radio namespace. Wi-Fi, analog presets and UI settings
  // belong to other namespaces and are not part of this catalogue reset.
  if(radioPrefs.getUChar("CatalogV", 0) != RADIO_CATALOG_VERSION) {
    favoriteIds.clear();
    selectedStation = 0;
    if(!radioPrefs.clear() ||
       !radioPrefs.putUInt("SelectedV2", 0) ||
       !radioPrefs.putUChar("CatalogV", RADIO_CATALOG_VERSION)) {
      radioPrefs.end();
      return; // Retry initialization if a storage write failed.
    }
    esp_rom_printf("[radio] catalogue reset: %u station(s)\n", (unsigned)RADIO_CATALOG_COUNT);
  }

  favoriteIds.clear();
  const size_t bytes = radioPrefs.isKey("FavIDsV2") ? radioPrefs.getBytesLength("FavIDsV2") : 0;
  if(bytes && bytes % sizeof(uint32_t) == 0 && bytes <= RADIO_CATALOG_COUNT * sizeof(uint32_t)) {
    favoriteIds.resize(bytes / sizeof(uint32_t));
    radioPrefs.getBytes("FavIDsV2", favoriteIds.data(), bytes);
  }
  selectedStation = radioPrefs.getUInt("SelectedV2", 0);
  radioPrefs.end();
  if(selectedStation < 0 || selectedStation >= radioStationCount()) selectedStation = 0;
  catalogLoaded = true;
}

void radioTick()
{
  radioLoadCatalog();
  if(radioTaskHandle || !commandQueue) {
    if(!commandQueue) commandQueue = xQueueCreate(4, sizeof(RadioCommand));
    if(!radioTaskHandle && commandQueue) {
      if(xTaskCreatePinnedToCore(radioTask, "netRadio", RADIO_TASK_STACK, nullptr,
                                 RADIO_TASK_PRIO, &radioTaskHandle, 1) != pdPASS)
        radioTaskHandle = nullptr;
    }
  }
}

void radioStopNow()
{
  if(!radioTaskHandle || !sendCommand(RADIO_CMD_STOP)) return;
  // Power-down must not leave the decoder running while GPIOs are re-purposed.
  const uint32_t start = millis();
  while(active && millis() - start < 2000) delay(1);
}

bool radioActive() { return active; }
RadioPlayState radioPlayState() { return playState; }
bool radioMuted() { return muted; }

void radioToggleMute()
{
  muted = !muted;
  sendCommand(RADIO_CMD_MUTE);
}

void radioSetVolume(uint8_t volume0To63)
{
  if(volume0To63 > 63) volume0To63 = 63;
  sendCommand(RADIO_CMD_VOLUME, nullptr, volume0To63);
}

const char *radioStationName() { return stationName; }
const char *radioStreamTitle() { return streamTitle; }
const char *radioLastUrl() { return lastUrl; }

int radioStationCount() { return (int)RADIO_CATALOG_COUNT; }

const char *radioStationName(int index)
{
  if(index < 0 || index >= radioStationCount()) return "";
  return stations[index].name;
}

const char *radioStationCategoryName(int index)
{
  if(index < 0 || index >= radioStationCount()) return "网络电台";
  return radioCategoryName(stations[index].group);
}

const char *radioStationUrl(int index)
{
  if(index < 0 || index >= radioStationCount()) return "";
  return stations[index].url;
}

bool radioStationFavorite(int index)
{
  radioLoadCatalog();
  if(index < 0 || index >= radioStationCount()) return false;
  const uint32_t id = radioStationId(stations[index].url);
  return std::find(favoriteIds.begin(), favoriteIds.end(), id) != favoriteIds.end();
}

int radioSelectedStation()
{
  radioLoadCatalog();
  return selectedStation;
}

int radioCurrentStationIndex()
{
  for(int i = 0; i < radioStationCount(); i++)
    if(!strcmp(lastUrl, stations[i].url)) return i;
  return -1;
}

void radioSelectStation(int index)
{
  radioLoadCatalog();
  if(index < 0) index = 0;
  if(index >= radioStationCount()) index = radioStationCount() - 1;
  selectedStation = index;
}

bool radioPlayStation(int index)
{
  radioLoadCatalog();
  if(index < 0 || index >= radioStationCount()) return false;
  selectedStation = index;
  return radioPlay(stations[index].url);
}

void radioCycleStation(int delta)
{
  radioLoadCatalog();
  const int count = radioStationCount();
  selectedStation = (selectedStation + delta % count + count) % count;
  radioPlayStation(selectedStation);
}

void radioToggleFavorite(int index)
{
  radioLoadCatalog();
  if(index < 0 || index >= radioStationCount()) return;
  const uint32_t id = radioStationId(stations[index].url);
  auto it = std::find(favoriteIds.begin(), favoriteIds.end(), id);
  if(it == favoriteIds.end()) favoriteIds.push_back(id);
  else favoriteIds.erase(it);
  if(radioPrefs.begin("radio", false, STORAGE_PARTITION)) {
    if(favoriteIds.empty()) radioPrefs.remove("FavIDsV2");
    else radioPrefs.putBytes("FavIDsV2", favoriteIds.data(),
                             favoriteIds.size() * sizeof(uint32_t));
    radioPrefs.putUChar("CatalogV", RADIO_CATALOG_VERSION);
    radioPrefs.putUInt("SelectedV2", selectedStation);
    radioPrefs.end();
  }
}

int radioCategoryCount() { return RADIO_GROUP_COUNT + 1; }

const char *radioCategoryName(int category)
{
  static const char *names[] = {"收藏", "央广"};
  static_assert(sizeof(names) / sizeof(names[0]) == RADIO_GROUP_COUNT + 1,
                "Category names must match the catalogue groups");
  if(category < -1 || category >= RADIO_GROUP_COUNT) return "";
  return names[category + 1];
}

int radioCategoryStationCount(int category)
{
  radioLoadCatalog();
  if(category < -1 || category >= RADIO_GROUP_COUNT) return 0;
  int count = 0;
  for(int i = 0; i < radioStationCount(); ++i)
    if(category == -1 ? radioStationFavorite(i) : stations[i].group == category) ++count;
  return count;
}

int radioCategoryStationAt(int category, int position)
{
  radioLoadCatalog();
  if(position < 0 || position >= radioCategoryStationCount(category)) return -1;
  for(int i = 0; i < radioStationCount(); ++i) {
    const bool match = category == -1 ? radioStationFavorite(i) : stations[i].group == category;
    if(match && position-- == 0) return i;
  }
  return -1;
}
