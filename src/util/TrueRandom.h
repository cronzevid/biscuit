#pragma once
#include "activities/RenderLock.h"
#include <bootloader_random.h>
#include <esp_random.h>

#include <cstddef>

#include "util/RadioManager.h"

// esp_fill_random() is only true-random while Wi-Fi or BT runs (RF noise). With the radio off,
// enable the SAR-ADC entropy source for the call. It must not overlap radio or ADC use: the
// render lock keeps the render task's battery (ADC) read out, and the radio is checked off.
// Call from the loop task only (not while holding the render lock).
inline void trueRandomFill(void* buf, const size_t len) {
  if (RADIO.getState() != RadioManager::RadioState::OFF) {
    esp_fill_random(buf, len);
    return;
  }
  RenderLock lock;
  bootloader_random_enable();
  esp_fill_random(buf, len);
  bootloader_random_disable();
}
