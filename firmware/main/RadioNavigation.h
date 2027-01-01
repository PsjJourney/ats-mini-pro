#ifndef RADIO_NAVIGATION_H
#define RADIO_NAVIGATION_H

// Device-independent navigation. Counts include the final Back entry.
enum class RadioPage { Player, Stations, Categories, Actions, ExitConfirm, Exiting };

struct RadioNavigation {
  static constexpr int MaxCategories = 16;
  RadioPage page = RadioPage::Player;
  int category = 2; // recent, favourites, all, then catalogue groups
  int categoryCursor = 2;
  int stationCursors[MaxCategories];
  int actionCursor = 0;
  int exitCursor = 0;

  RadioNavigation() { for(int &cursor : stationCursors) cursor = -1; }
  static int bounded(int value, int count) {
    return value < 0 ? 0 : value >= count ? (count > 0 ? count - 1 : 0) : value;
  }
  int cursor(int count) const {
    int value = page == RadioPage::Stations ? stationCursors[category] :
                page == RadioPage::Categories ? categoryCursor :
                page == RadioPage::Actions ? actionCursor : exitCursor;
    return bounded(value, count);
  }
  void rotate(int delta, int count) {
    int value = bounded(cursor(count) + delta, count);
    if(page == RadioPage::Stations) stationCursors[category] = value;
    else if(page == RadioPage::Categories) categoryCursor = value;
    else if(page == RadioPage::Actions) actionCursor = value;
    else if(page == RadioPage::ExitConfirm) exitCursor = value;
  }
  void openStations(int initialCursor) {
    if(stationCursors[category] < 0) stationCursors[category] = initialCursor;
    page = RadioPage::Stations;
  }
  void openCategories() { categoryCursor = category; page = RadioPage::Categories; }
  void openActions() { actionCursor = 0; page = RadioPage::Actions; }
  void confirmExit() { exitCursor = 0; page = RadioPage::ExitConfirm; }
  void back() {
    if(page == RadioPage::Categories) page = RadioPage::Stations;
    else if(page == RadioPage::ExitConfirm) page = RadioPage::Actions;
    else if(page == RadioPage::Stations || page == RadioPage::Actions) page = RadioPage::Player;
  }
};

#endif
