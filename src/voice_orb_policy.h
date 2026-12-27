#pragma once
#include <stdint.h>

namespace orb_policy {
// A photo frame is logically idle/asleep despite showing a visible screen.
// Only a stable frame may override this one prohibition; never a blackout.
inline bool displayAllowed(bool frameActive,bool frameReady,bool sleeping,
                           bool manualOff,bool nightOff,bool lit){
  return !manualOff&&!nightOff&&lit&&(frameActive?frameReady:!sleeping);
}
// Ignoring one contact must not reset the idle timer or suppress a later touch.
struct TouchWatermark {
  uint32_t ignored=0;
  bool accepts(uint32_t stamp,bool suppress){
    if(suppress){ignored=stamp;return false;}
    return stamp&&stamp!=ignored;
  }
};
}
