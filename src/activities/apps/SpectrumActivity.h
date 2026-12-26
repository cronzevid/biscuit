#pragma once
#include <cstdint>
#include <memory>

#include "activities/Activity.h"

// 2.4 GHz spectrum analyzer on the ESP32-C3's own Wi-Fi receiver (lib/EspSdr, from esp-sdr).
// Receive only. Levels are relative dB: the receiver gain is not calibrated.
class SpectrumActivity final : public Activity {
 public:
  // afterRestart: opened by silentRestartToSpectrum(), so a failed bank reservation is final.
  explicit SpectrumActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, bool afterRestart = false)
      : Activity("Spectrum", renderer, mappedInput), afterRestart(afterRestart) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state == RUNNING; }

  // Sweep geometry (public for the CSV export and tests of the mapping).
  static constexpr int FFT_N = 512;
  static constexpr int SAMPLE_RATE_MHZ = 40;
  static constexpr int TUNE_SPAN_MHZ = 16;  // inside the receiver's ~±10 MHz analog filter
  static constexpr int TUNES = 7;           // 2400..2512 MHz
  static constexpr int FIRST_CENTER_MHZ = 2408;
  static constexpr int BINS_PER_TUNE = FFT_N * TUNE_SPAN_MHZ / SAMPLE_RATE_MHZ;  // 204
  static constexpr int SWEEP_BINS = BINS_PER_TUNE * TUNES;
  static constexpr int CAPTURE_SAMPLES = 4096;  // 8 averaged FFTs per tune (~100 us at 40 MS/s)

 private:
  enum State { STARTING, RUNNING, FAILED };
  enum View { SPECTRUM, LOCATOR };

  const bool afterRestart;
  State state = STARTING;
  View view = SPECTRUM;
  const char* failure = "";
  bool radioStarted = false;

  // Work buffers, allocated once the capture bank is held (so they land outside it).
  std::unique_ptr<int16_t[]> fft;      // FFT_N complex Q15
  std::unique_ptr<int16_t[]> twiddle;  // FFT_N/2 (cos, sin) Q15
  std::unique_ptr<int16_t[]> window;   // Hann, Q15
  std::unique_ptr<uint32_t[]> power;   // FFT_N averaged powers
  std::unique_ptr<uint8_t[]> sweep;    // SWEEP_BINS level codes (0.5 dB) of the sweep in progress

  // What render() draws (guarded by the render lock): one entry per screen column.
  int columns = 0;
  std::unique_ptr<uint8_t[]> live;
  std::unique_ptr<uint8_t[]> peak;
  std::unique_ptr<uint8_t[]> waterfall;  // 1 bpp rows, newest first
  static constexpr int WATERFALL_ROWS = 160;
  int waterfallFilled = 0;
  uint8_t floorCode = 0;
  bool haveSweep = false;

  int tuneIndex = 0;
  int markerColumn = 0;
  unsigned gainIndex = 40;
  bool manualGain = true;
  unsigned long sweepStartMs = 0;
  unsigned long sweepMs = 0;
  unsigned sweeps = 0;
  unsigned captureErrors = 0;

  // Locator: level at the marker frequency over time.
  static constexpr int HISTORY = 96;
  uint8_t history[HISTORY] = {};
  int historyCount = 0;
  uint8_t locatorLevel = 0;

  bool start();
  void fail(const char* why);
  bool captureLevels(unsigned centerMhz, uint8_t* out, int firstBin, int count);
  void finishSweep();
  void stepSpectrum();
  void stepLocator();
  void applyGain();
  void savePeakCsv() const;

  float columnMhz(int column) const;
  void renderSpectrum();
  void renderLocator();
  void drawFooter(const char* confirmLabel);
};
