#ifndef NET_RADIO_API_H
#define NET_RADIO_API_H

#include <Arduino.h>

class AsyncWebServerRequest;

// Unified station catalogue shared by the device UI and the Web v2 API.
int nrStationCount();
int nrStationIndexAt(int position);
const char *nrStationName(int index);
const char *nrStationUrl(int index);
int nrStationGroup(int index);
bool nrStationBuiltin(int index);
bool nrStationFavorite(int index);
void nrSetFavorite(int index, bool value);
void nrSelectStation(int index);
int nrSelectedStation();
int nrCurrentStationIndex();
uint32_t nrStationId(const char *url);

// Flat list filters only (no station categories): 0/-2 all, 1/-1 favourites, 2/-3 recent.
int nrCategoryCount();
int nrCategoryId(int position);
const char *nrCategoryName(int id);
int nrCategoryStationCount(int filterOrPosition);
int nrCategoryStationAt(int filterOrPosition, int position);
int nrCatalogRevision();

// Web v2 status object and command handling (mode changes run in the main loop).
String netRadioV2StatusJSON();
bool netRadioV2Handle(AsyncWebServerRequest *request, const String &action);
void netRadioV2Tick();
void netRadioV2NotifyAnalog();
bool netRadioTakePageExit();
bool netRadioTakePageEnter();

#endif
