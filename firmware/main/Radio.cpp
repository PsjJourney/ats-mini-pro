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
#include "esp_heap_caps.h"
#include <vector>
#include <algorithm>
#include "RadioCatalog.h"
#include "NetRadioApi.h"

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
uint32_t playCommandMs = 0;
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
      playCommandMs = millis();
      if(playCommandMs == 0) playCommandMs = 1;
      playState = RADIO_CONNECTING;
      esp_rom_printf("[radio] play url=%s int=%u/%u psram=%u\n", cmd.url,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
      if(!audio.connecttohost(cmd.url)) {
        esp_rom_printf("[radio] play request rejected: %s\n", cmd.url);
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
        esp_rom_printf("[radio] stream failed: state=%d url=%s int=%u/%u\n",
                       (int)playState, lastUrl,
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                       (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        leaveNetworkAudio();
        playState = RADIO_ERROR;
        continue;
      }
      // AudioI2S stamps m_PlayingStartTime when the first decoded samples are ready
      // (right before the first I2S write). Before this stream decodes anything,
      // getTotalPlayingTime() still reflects the previous start (or 0) and is larger
      // than the time elapsed since the PLAY command; afterwards it is not. This
      // flips PLAYING at audible start instead of waiting for an 8 KB input buffer.
      // The buffer check remains a fallback for streams that never stamp a start.
      const uint32_t elapsed = now - playCommandMs;
      const uint32_t playingTime = audio.getTotalPlayingTime();
      if(playState == RADIO_CONNECTING &&
         (playingTime <= elapsed || audio.inBufferFilled() > 8192))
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
  for(int i = 0; i < nrStationCount(); i++) {
    const int index = nrStationIndexAt(i);
    if(index >= 0 && !strcmp(url, nrStationUrl(index))) { nrSelectStation(index); break; }
  }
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

void radioSetMute(bool value)
{
  if(muted == value) return;
  muted = value;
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

// The unified catalogue lives in NetRadioApi so device UI and Web share
// favourites, recents, custom stations and revisions.
int radioStationCount() { return nrStationCount(); }

int radioStationIndexAt(int position) { return nrStationIndexAt(position); }

const char *radioStationName(int index) { return nrStationName(index); }

const char *radioStationCategoryName(int index)
{
  (void)index;
  return "网络电台"; // flat catalogue; no station categories
}

const char *radioStationUrl(int index) { return nrStationUrl(index); }

int radioStationGroup(int index) { return nrStationGroup(index); }

bool radioStationFavorite(int index) { return nrStationFavorite(index); }

int radioSelectedStation() { return nrSelectedStation(); }

int radioCurrentStationIndex() { return nrCurrentStationIndex(); }

void radioSelectStation(int index) { nrSelectStation(index); }

bool radioPlayStation(int index)
{
  const char *url = nrStationUrl(index);
  if(!url || !*url) return false;
  nrSelectStation(index);
  return radioPlay(url);
}

void radioCycleStation(int delta)
{
  const int count = nrStationCount();
  if(count <= 0) return;
  int position = 0;
  for(int i = 0; i < count; i++)
    if(nrStationIndexAt(i) == nrSelectedStation()) { position = i; break; }
  position = (position + delta % count + count) % count;
  const int next = nrStationIndexAt(position);
  if(next >= 0) radioPlayStation(next);
}

void radioToggleFavorite(int index)
{
  nrSetFavorite(index, !nrStationFavorite(index));
}

int radioCategoryCount() { return nrCategoryCount(); }

// Device list rows pass -1, 0, 1 (netRadioSelectedCategory); map them to the
// flat filter ids used by NetRadioApi (-2 all, -1 favourites, -3 recent).
// Legacy category ids also fall back to the flat "all" list.
static int radioCategoryFilter(int category)
{
  if(category == 0) return -1;
  if(category == 1 || category == -3) return -3;
  return -2;
}

const char *radioCategoryName(int category)
{
  const char *name = nrCategoryName(radioCategoryFilter(category));
  return name && *name ? name : "";
}

int radioCategoryStationCount(int category)
{
  return nrCategoryStationCount(radioCategoryFilter(category));
}

int radioCategoryStationAt(int category, int position)
{
  return nrCategoryStationAt(radioCategoryFilter(category), position);
}
