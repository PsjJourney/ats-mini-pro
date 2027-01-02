#ifndef RADIO_H
#define RADIO_H

#include <stdbool.h>
#include <stdint.h>

// Network-radio MVP. radioTick() starts a dedicated high-priority task which owns
// the Audio object and executes commands queued by web, UI and power-management tasks.
bool radioPlay(const char *url);
bool radioStopRequest();
void radioStopNow();
void radioTick();
bool radioActive();
typedef enum {
  RADIO_STOPPED = 0,
  RADIO_CONNECTING,
  RADIO_PLAYING,
  RADIO_ERROR
} RadioPlayState;
RadioPlayState radioPlayState();
bool radioMuted();
void radioToggleMute();
void radioSetMute(bool value);
void radioSetVolume(uint8_t volume0To63);
const char *radioStationName();
const char *radioStreamTitle();
const char *radioLastUrl();

// Built-in station catalogue and favourites (persisted in the settings partition).
int radioStationCount();
int radioStationIndexAt(int position);
const char *radioStationName(int index);
const char *radioStationCategoryName(int index);
const char *radioStationUrl(int index);
int radioStationGroup(int index);
bool radioStationFavorite(int index);
int radioSelectedStation();
int radioCurrentStationIndex();
void radioSelectStation(int index);
bool radioPlayStation(int index);
void radioCycleStation(int delta);
void radioToggleFavorite(int index);

// Flat filter browser (no station categories): rows pass -1, 0, 1 for
// 全部 / 收藏 / 最近; NetRadioApi also accepts the Web filter ids -2 / -1 / -3.
int radioCategoryCount();
const char *radioCategoryName(int category);
int radioCategoryStationCount(int category);
int radioCategoryStationAt(int category, int position);

#endif
