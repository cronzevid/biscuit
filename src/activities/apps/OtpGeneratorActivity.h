#pragma once
#include <cstdint>

#include "activities/Activity.h"

class OtpGeneratorActivity final : public Activity {
 public:
  explicit OtpGeneratorActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("OtpGenerator", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  static constexpr int BYTES_PER_PAGE = 100;
  static constexpr int COLS = 10;
  static constexpr int ROWS = 10;

  // Pages of this session, so Prev shows the page again; never written anywhere.
  static constexpr int HISTORY = 8;
  uint8_t history[HISTORY][BYTES_PER_PAGE] = {};
  int pageCount = 0;  // pages generated so far (newest = pageCount - 1)
  uint8_t* pageData = history[0];
  int pageNumber = 0;

  void generatePage();
};
