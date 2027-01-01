#ifndef NET_RADIO_MENU_H
#define NET_RADIO_MENU_H
#include "RadioNavigation.h"
#include <stdint.h>

enum class NetRadioAction { Play, Resume, Stop, Exit, Volume, Mute };
struct NetRadioRemoteStatus {
  bool network, exiting, pending;
  uint32_t requested, completed;
  const char *error;
};
// HTTP only submits bounded commands. Mode/hardware changes execute in the main loop.
bool netRadioRequest(NetRadioAction action, const char *url = nullptr, int value = 0);
NetRadioRemoteStatus netRadioRemoteStatus();
bool netRadioRemoteTick();

struct NetRadioRow {
  char text[128];
  bool selected, back, playing, favorite;
};
struct NetRadioView {
  RadioPage page;
  char title[80], detail[160];
  NetRadioRow rows[4];
  int rowCount;
};
void netRadioPageEnter();
void netRadioPageLeave();
bool netRadioPageTick(); // Dispatch remote commands and finish exit on every main-loop iteration.
void netRadioRotate(int delta);
void netRadioClick(bool shortPress);
void netRadioGetView(NetRadioView &view);
const char *netRadioNotice();
#endif
