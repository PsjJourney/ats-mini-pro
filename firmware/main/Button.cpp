#include "Common.h"
#include "Button.h"

ButtonTracker::ButtonTracker() {
  reset();
}

void ButtonTracker::reset() {
  lastState = false;
  lastStableState = false;
  longPressReported = false;
  lastDebounceTime = millis();
  pressStartTime = 0;
}

ButtonTracker::State ButtonTracker::update(bool currentState, unsigned int debounceInterval,
                                         unsigned int longPressInterval) {
  unsigned long now = millis();
  State result = {};

  // Debounce logic
  if (currentState != lastState) {
    lastDebounceTime = now;
    lastState = currentState;
  }

  // Check if debounce period has passed
  if ((now - lastDebounceTime) >= debounceInterval) {
    // Only consider state change if it's different from stable state
    if (currentState != lastStableState) {
      lastStableState = currentState;

      // Handle press start
      if (currentState) {
        pressStartTime = now;
        longPressReported = false;
      } else { // Handle release
        unsigned long pressDuration = now - pressStartTime;
        if (!longPressReported && pressDuration >= longPressInterval) {
          result.wasLongPressed = true;
          longPressReported = true;
        } else if (!longPressReported) {
          if (pressDuration >= SHORT_PRESS_INTERVAL) {
            result.wasShortPressed = true;
          } else {
            result.wasClicked = true;
          }
        }
      }
    }
  }

  // Update current pressed state
  result.isPressed = lastStableState;

  // Check for long press (still pressed)
  if (result.isPressed) {
    result.isLongPressed = ((now - pressStartTime) >= longPressInterval);
    result.wasLongPressed = result.isLongPressed && !longPressReported;
    if(result.wasLongPressed) longPressReported = true;
    if(!longPressReported && longPressInterval)
      result.holdProgress = (now - pressStartTime) * 100 / longPressInterval;
  }
  return result;
}
