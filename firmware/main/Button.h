#ifndef BUTTON_H
#define BUTTON_H

#define DEBOUNCE_INTERVAL    50
#define SHORT_PRESS_INTERVAL 500
#define LONG_PRESS_INTERVAL  2000

class ButtonTracker {
  public:
    struct State {
      bool isPressed;       // Current pressed state (after debounce)
      bool wasClicked;      // Released after <0.5s press
      bool wasShortPressed; // Released after >0.5s press
      bool isLongPressed;   // Still pressed after the configured hold interval
      bool wasLongPressed;  // Fires once per hold, including a delayed release sample
      unsigned char holdProgress; // 0..99 before the hold fires; zero on release/consumption
    };

  ButtonTracker();
  void reset();
  State update(bool currentState, unsigned int debounceInterval = DEBOUNCE_INTERVAL,
               unsigned int longPressInterval = LONG_PRESS_INTERVAL);

  private:
    bool lastState; // Last raw input state
    bool lastStableState; // Last debounced state
    bool longPressReported;
    unsigned long lastDebounceTime;
    unsigned long pressStartTime;
};

#endif
