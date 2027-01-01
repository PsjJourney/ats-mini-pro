#pragma once
#include <functional>
struct Audio {
  bool running=false, connectResult=true;
  int connections=0, stops=0, level=-1;
  std::function<void()> onConnect, onLoop;
  void setConnectionTimeout(int,int) {}
  void setPinout(int,int,int) {}
  void setVolume(int v) { level=v; }
  void stopSong() { running=false; ++stops; }
  bool connecttohost(const char *) { ++connections; if(onConnect) onConnect(); return running=connectResult; }
  void loop() { if(onLoop) onLoop(); }
  bool isRunning() { return running; }
  uint32_t getTotalPlayingTime() { return 0; }
};
