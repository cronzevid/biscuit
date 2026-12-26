#include "SpectrumActivity.h"

#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <sdkconfig.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/FftQ15.h"
#include "util/RadioManager.h"

#if CONFIG_IDF_TARGET_ESP32C3
#include <esp_sdr_c3.h>
#include <spectrum_math.h>
#endif

namespace {

constexpr int RANGE_CODES = 80;  // 40 dB of display range above the noise floor (codes are 0.5 dB)
constexpr int SWEEP_START_MHZ = SpectrumActivity::FIRST_CENTER_MHZ - SpectrumActivity::TUNE_SPAN_MHZ / 2;
constexpr int SWEEP_SPAN_MHZ = SpectrumActivity::TUNES * SpectrumActivity::TUNE_SPAN_MHZ;
constexpr float BIN_MHZ = static_cast<float>(SpectrumActivity::SAMPLE_RATE_MHZ) / SpectrumActivity::FFT_N;
constexpr uint8_t BAYER4[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

using fftq15::clamp16;
using fftq15::transform;

}  // namespace

#if CONFIG_IDF_TARGET_ESP32C3

namespace {
struct CaptureJob {
  unsigned samples;
  const uint32_t* words;
};
void runCapture(void* arg) {
  auto* job = static_cast<CaptureJob*>(arg);
  job->words = esp_sdr_capture(job->samples, ESP_SDR_RATE_40M);
}
}  // namespace

void SpectrumActivity::fail(const char* why) {
  failure = why;
  state = FAILED;
  LOG_ERR("SDR", "%s (heap %u, largest %u)", why, static_cast<unsigned>(ESP.getFreeHeap()),
          static_cast<unsigned>(ESP.getMaxAllocHeap()));
  requestUpdate();
}

void SpectrumActivity::onEnter() {
  Activity::onEnter();
  state = STARTING;
  view = SPECTRUM;
  requestUpdate();
  // The peak-hold export needs the card, and a missing card means a broken setup anyway.
  if (!Storage.ready()) {
    fail("No SD card: insert it and restart");
    return;
  }
  start();
}

bool SpectrumActivity::start() {
  RADIO.shutdown();  // the bank must be taken before Wi-Fi allocates its buffers
  if (!esp_sdr_reserve()) {
    if (!afterRestart) {
      silentRestartToSpectrum();  // returns only when sleep supersedes it
    }
    fail("Memory busy: restart the device, then open Spectrum");
    return false;
  }

  columns = renderer.getScreenWidth();
  fft.reset(new (std::nothrow) int16_t[FFT_N * 2]);
  twiddle.reset(new (std::nothrow) int16_t[FFT_N]);
  window.reset(new (std::nothrow) int16_t[FFT_N]);
  power.reset(new (std::nothrow) uint32_t[FFT_N]);
  sweep.reset(new (std::nothrow) uint8_t[SWEEP_BINS]);
  live.reset(new (std::nothrow) uint8_t[columns]);
  peak.reset(new (std::nothrow) uint8_t[columns]);
  waterfall.reset(new (std::nothrow) uint8_t[(columns + 7) / 8 * WATERFALL_ROWS]);
  if (!fft || !twiddle || !window || !power || !sweep || !live || !peak || !waterfall) {
    esp_sdr_end();
    fail("Out of memory");
    return false;
  }
  memset(live.get(), 0, columns);
  memset(peak.get(), 0, columns);
  memset(waterfall.get(), 0, (columns + 7) / 8 * WATERFALL_ROWS);
  fftq15::makeTwiddles(twiddle.get(), FFT_N);
  for (int j = 0; j < FFT_N; j++) {  // Hann, peak 32767 (as esp-sdr)
    window[j] = static_cast<int16_t>(lrintf(16383.5f * (1.0f - cosf(2.0f * static_cast<float>(M_PI) * j / FFT_N))));
  }

  if (!RADIO.ensureWifi()) {
    esp_sdr_end();
    fail("Radio unavailable (RF silence on?)");
    return false;
  }
  radioStarted = true;
  if (!esp_sdr_begin(FIRST_CENTER_MHZ)) {
    manualGain = false;  // manual gain did not latch: fall back to the hardware AGC
  }
  gainIndex = std::min(gainIndex, esp_sdr_gain_max());
  applyGain();
  markerColumn = columns * (2437 - SWEEP_START_MHZ) / SWEEP_SPAN_MHZ;  // Wi-Fi channel 6
  tuneIndex = 0;
  sweepStartMs = millis();
  state = RUNNING;
  return true;
}

void SpectrumActivity::applyGain() {
  if (manualGain && !esp_sdr_set_gain(true, gainIndex)) manualGain = false;
  if (!manualGain) esp_sdr_set_gain(false, 0);
}

// Capture at centerMhz and return level codes for FFT offsets firstBin..firstBin+count-1
// (offset 0 = center frequency).
bool SpectrumActivity::captureLevels(const unsigned centerMhz, uint8_t* out, const int firstBin, const int count) {
  if (!esp_sdr_tune(centerMhz)) return false;
  CaptureJob job{CAPTURE_SAMPLES, nullptr};
  {
    // No display or SD DMA may run while the engine owns the SRAM block.
    RenderLock lock;
    Storage.runLocked(runCapture, &job);
  }
  if (!job.words) {
    captureErrors++;
    return false;
  }

  int32_t sumI = 0;
  int32_t sumQ = 0;
  for (int j = 0; j < CAPTURE_SAMPLES; j++) {
    sumI += esp_sdr_i(job.words[j]);
    sumQ += esp_sdr_q(job.words[j]);
  }
  const int32_t meanI = sumI / CAPTURE_SAMPLES;  // remove the LO leakage before windowing
  const int32_t meanQ = sumQ / CAPTURE_SAMPLES;

  constexpr int SEGMENTS = CAPTURE_SAMPLES / FFT_N;
  memset(power.get(), 0, FFT_N * sizeof(uint32_t));
  for (int s = 0; s < SEGMENTS; s++) {
    const uint32_t* w = job.words + s * FFT_N;
    for (int j = 0; j < FFT_N; j++) {
      fft[2 * j] = clamp16(((esp_sdr_i(w[j]) - meanI) * window[j]) >> 9);
      fft[2 * j + 1] = clamp16(((esp_sdr_q(w[j]) - meanQ) * window[j]) >> 9);
    }
    transform(fft.get(), twiddle.get(), FFT_N);
    for (int j = 0; j < FFT_N; j++) {
      power[j] += spectrum_complex_power(fft[2 * j], fft[2 * j + 1]) / SEGMENTS;
    }
  }
  for (int i = 0; i < count; i++) {
    const int offset = firstBin + i;
    const int k = offset < 0 ? offset + FFT_N : offset;
    // Bins next to DC carry the residual LO spur; borrow the neighbours' level.
    const int kk = (offset >= -1 && offset <= 1) ? (offset < 0 ? FFT_N - 2 : 2) : k;
    out[i] = spectrum_power_code(power[kk]);
  }
  return true;
}

void SpectrumActivity::finishSweep() {
  std::unique_ptr<uint8_t[]> next(new (std::nothrow) uint8_t[columns]);
  if (!next) return;
  for (int c = 0; c < columns; c++) {
    const int from = c * SWEEP_BINS / columns;
    const int to = std::max(from + 1, (c + 1) * SWEEP_BINS / columns);
    uint8_t m = 0;
    for (int b = from; b < to; b++) m = std::max(m, sweep[b]);
    next[c] = m;
  }
  // Noise floor: the 20th percentile of the columns.
  std::unique_ptr<uint8_t[]> sorted(new (std::nothrow) uint8_t[columns]);
  uint8_t floor = floorCode;
  if (sorted) {
    memcpy(sorted.get(), next.get(), columns);
    std::nth_element(sorted.get(), sorted.get() + columns / 5, sorted.get() + columns);
    floor = sorted[columns / 5];
  }

  const int rowBytes = (columns + 7) / 8;
  RenderLock lock;
  memcpy(live.get(), next.get(), columns);
  for (int c = 0; c < columns; c++) peak[c] = std::max(peak[c], live[c]);
  floorCode = floor;
  memmove(waterfall.get() + rowBytes, waterfall.get(), rowBytes * (WATERFALL_ROWS - 1));
  uint8_t* row = waterfall.get();
  memset(row, 0, rowBytes);
  for (int c = 0; c < columns; c++) {
    const int t = std::clamp(static_cast<int>(live[c]) - floor, 0, RANGE_CODES);
    if (t * 16 / RANGE_CODES > BAYER4[sweeps & 3][c & 3]) row[c >> 3] |= static_cast<uint8_t>(0x80 >> (c & 7));
  }
  waterfallFilled = std::min(waterfallFilled + 1, WATERFALL_ROWS);
  haveSweep = true;
  sweeps++;
  sweepMs = millis() - sweepStartMs;
  sweepStartMs = millis();
}

void SpectrumActivity::stepSpectrum() {
  const unsigned center = FIRST_CENTER_MHZ + tuneIndex * TUNE_SPAN_MHZ;
  if (!captureLevels(center, sweep.get() + tuneIndex * BINS_PER_TUNE, -BINS_PER_TUNE / 2, BINS_PER_TUNE)) {
    memset(sweep.get() + tuneIndex * BINS_PER_TUNE, 0, BINS_PER_TUNE);
  }
  if (++tuneIndex == TUNES) {
    tuneIndex = 0;
    finishSweep();
    requestUpdate();
  }
}

void SpectrumActivity::stepLocator() {
  // Tune 3 MHz below the marker so it sits clear of the DC bin, inside the analog filter.
  const float mhz = columnMhz(markerColumn);
  const unsigned center = static_cast<unsigned>(lrintf(mhz)) - 3;
  const int markerBin = static_cast<int>(lrintf((mhz - center) / BIN_MHZ));
  uint8_t levels[13];
  if (!captureLevels(center, levels, markerBin - 6, 13)) return;  // +-0.5 MHz around the marker
  const uint8_t level = *std::max_element(levels, levels + 13);
  RenderLock lock;
  locatorLevel = level;
  if (historyCount < HISTORY) {
    history[historyCount++] = level;
  } else {
    memmove(history, history + 1, HISTORY - 1);
    history[HISTORY - 1] = level;
  }
  requestUpdate();
}

void SpectrumActivity::loop() {
  if (state != RUNNING) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      finish();
    }
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (view == LOCATOR) {
      view = SPECTRUM;
      tuneIndex = 0;
      sweepStartMs = millis();
      requestUpdate();
    } else {
      finish();
    }
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (mappedInput.getHeldTime() >= 500) {
      view = view == SPECTRUM ? LOCATOR : SPECTRUM;
      historyCount = 0;
      tuneIndex = 0;
      sweepStartMs = millis();
    } else {
      RenderLock lock;
      if (view == SPECTRUM) {
        memcpy(peak.get(), live.get(), columns);  // restart peak hold and waterfall
        waterfallFilled = 0;
      } else {
        historyCount = 0;
      }
    }
    requestUpdate();
    return;
  }
  const bool left = mappedInput.wasReleased(MappedInputManager::Button::Left);
  const bool right = mappedInput.wasReleased(MappedInputManager::Button::Right);
  if (left || right) {
    // 1 MHz per press, 10 MHz when held.
    const int mhz = mappedInput.getHeldTime() >= 500 ? 10 : 1;
    const int step = std::max(1, columns * mhz / SWEEP_SPAN_MHZ);
    {
      RenderLock lock;
      markerColumn = std::clamp(markerColumn + (right ? step : -step), 0, columns - 1);
      historyCount = 0;
    }
    requestUpdate();
    return;
  }
  const bool up = mappedInput.wasReleased(MappedInputManager::Button::Up);
  const bool down = mappedInput.wasReleased(MappedInputManager::Button::Down);
  if (up || down) {
    // Down from index 0 hands over to the hardware AGC; Up from AGC returns to manual gain.
    if (!manualGain) {
      if (up) {
        manualGain = true;
        gainIndex = 0;
      }
    } else if (down && gainIndex < 4) {
      manualGain = false;
    } else {
      gainIndex = std::clamp<int>(static_cast<int>(gainIndex) + (up ? 4 : -4), 0, esp_sdr_gain_max());
    }
    applyGain();
    requestUpdate();
    return;
  }

  if (view == SPECTRUM) {
    stepSpectrum();
  } else {
    stepLocator();
  }
}

void SpectrumActivity::savePeakCsv() const {
  if (!haveSweep || !Storage.ready()) return;
  Storage.mkdir("/biscuit/sdr");
  char path[64];
  snprintf(path, sizeof(path), "/biscuit/sdr/peak_%lu.csv", millis());
  HalFile file = Storage.open(path, O_WRITE | O_CREAT | O_TRUNC);
  if (!file) return;
  file.print("mhz,peak_db,last_db,floor_db\n");  // relative dB (uncalibrated gain)
  char line[48];
  for (int c = 0; c < columns; c++) {
    snprintf(line, sizeof(line), "%.2f,%.1f,%.1f,%.1f\n", columnMhz(c), peak[c] / 2.0f, live[c] / 2.0f,
             floorCode / 2.0f);
    file.print(line);
  }
  file.close();
  LOG_INF("SDR", "Saved %s", path);
}

void SpectrumActivity::onExit() {
  savePeakCsv();
  esp_sdr_end();
  if (radioStarted) {
    RADIO.shutdown();
    radioStarted = false;
    Activity::onExit();
    silentRestart();  // the bank dance fragments the heap; come back on a clean one
    return;
  }
  Activity::onExit();
}

#else  // not an ESP32-C3: the capture path exists only for that chip

void SpectrumActivity::fail(const char* why) {
  failure = why;
  state = FAILED;
  requestUpdate();
}
void SpectrumActivity::onEnter() {
  Activity::onEnter();
  fail("Spectrum needs an ESP32-C3 device");
}
bool SpectrumActivity::start() { return false; }
bool SpectrumActivity::captureLevels(unsigned, uint8_t*, int, int) { return false; }
void SpectrumActivity::finishSweep() {}
void SpectrumActivity::stepSpectrum() {}
void SpectrumActivity::stepLocator() {}
void SpectrumActivity::applyGain() {}
void SpectrumActivity::savePeakCsv() const {}
void SpectrumActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) finish();
}
void SpectrumActivity::onExit() { Activity::onExit(); }

#endif

// ---- Rendering (shared) -----------------------------------------------------------------

float SpectrumActivity::columnMhz(const int column) const {
  return SWEEP_START_MHZ + (column + 0.5f) * SWEEP_SPAN_MHZ / std::max(1, columns);
}

void SpectrumActivity::drawFooter(const char* confirmLabel) {
  const auto labels = mappedInput.mapLabels("Back", confirmLabel, "<", ">");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, "Gain+", "Gain-");
}

void SpectrumActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight},
                 view == LOCATOR ? "Signal locator" : "Spectrum 2.4 GHz");

  if (state != RUNNING) {
    const int y = renderer.getScreenHeight() / 2 - 20;
    renderer.drawCenteredText(UI_12_FONT_ID, y, state == FAILED ? "Cannot start" : "Starting radio...", true,
                              EpdFontFamily::BOLD);
    if (state == FAILED) renderer.drawCenteredText(UI_10_FONT_ID, y + 36, failure);
    const auto labels = mappedInput.mapLabels("Back", "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    renderer.displayBuffer();
    return;
  }

  if (view == SPECTRUM) {
    renderSpectrum();
  } else {
    renderLocator();
  }
  renderer.displayBuffer();
}

void SpectrumActivity::renderSpectrum() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = columns;
  int y = metrics.topPadding + metrics.headerHeight + 4;

  char buf[80];
  if (manualGain) {
    snprintf(buf, sizeof(buf), "Gain %u  %lu ms/sweep  %u sweeps", gainIndex, sweepMs, sweeps);
  } else {
    snprintf(buf, sizeof(buf), "AGC  %lu ms/sweep  %u sweeps", sweepMs, sweeps);
  }
  renderer.drawText(SMALL_FONT_ID, 6, y, buf);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 2;
  const int markerNow = haveSweep ? live[markerColumn] - floorCode : 0;
  const int markerPeak = haveSweep ? peak[markerColumn] - floorCode : 0;
  snprintf(buf, sizeof(buf), "%.1f MHz  now %+.1f  peak %+.1f dB", columnMhz(markerColumn), markerNow / 2.0f,
           markerPeak / 2.0f);
  renderer.drawText(UI_10_FONT_ID, 6, y, buf, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(UI_10_FONT_ID) + 6;

  // Plot: levels above the noise floor, 0..40 dB.
  const int plotTop = y;
  const int plotH = 230;
  const int base = plotTop + plotH;
  renderer.drawRect(0, plotTop, w, plotH + 1);
  for (int db = 10; db < RANGE_CODES / 2; db += 10) {
    const int gy = base - db * 2 * plotH / RANGE_CODES;
    for (int x = 0; x < w; x += 6) renderer.drawPixel(x, gy, true);
    snprintf(buf, sizeof(buf), "+%d", db);
    renderer.drawText(SMALL_FONT_ID, 2, gy - renderer.getLineHeight(SMALL_FONT_ID), buf);
  }
  if (haveSweep) {
    for (int x = 0; x < w; x++) {
      const int l = std::clamp(static_cast<int>(live[x]) - floorCode, 0, RANGE_CODES);
      const int p = std::clamp(static_cast<int>(peak[x]) - floorCode, 0, RANGE_CODES);
      if (l > 0) renderer.drawLine(x, base, x, base - l * plotH / RANGE_CODES, true);
      const int py = base - p * plotH / RANGE_CODES;
      renderer.drawPixel(x, py, true);
      renderer.drawPixel(x, py - 1, true);
    }
  } else {
    renderer.drawCenteredText(UI_10_FONT_ID, plotTop + plotH / 2 - 10, "First sweep...");
  }
  // Marker: dashed, readable over filled columns too.
  for (int yy = plotTop + 1; yy < base; yy += 2) renderer.drawPixel(markerColumn, yy, (yy / 2) % 2 == 0);

  // Frequency axis and Wi-Fi channels 1/6/11.
  y = base + 3;
  for (int mhz = 2400; mhz <= SWEEP_START_MHZ + SWEEP_SPAN_MHZ; mhz += 25) {
    const int x = (mhz - SWEEP_START_MHZ) * w / SWEEP_SPAN_MHZ;
    renderer.drawLine(x, base, x, base + 4, true);
    snprintf(buf, sizeof(buf), "%d", mhz);
    const int tw = renderer.getTextWidth(SMALL_FONT_ID, buf);
    renderer.drawText(SMALL_FONT_ID, std::clamp(x - tw / 2, 0, w - tw), y + 4, buf);
  }
  for (const int ch : {1, 6, 11}) {
    const int x = (2407 + 5 * ch - SWEEP_START_MHZ) * w / SWEEP_SPAN_MHZ;
    snprintf(buf, sizeof(buf), "ch%d", ch);
    renderer.drawText(SMALL_FONT_ID, x - renderer.getTextWidth(SMALL_FONT_ID, buf) / 2, plotTop + 2, buf);
  }
  y += renderer.getLineHeight(SMALL_FONT_ID) + 8;

  // Waterfall, newest sweep on top.
  const int rowBytes = (w + 7) / 8;
  const int rows = std::min(waterfallFilled, WATERFALL_ROWS);
  for (int r = 0; r < rows; r++) {
    const uint8_t* row = waterfall.get() + r * rowBytes;
    for (int x = 0; x < w; x++) {
      if (row[x >> 3] & (0x80 >> (x & 7))) renderer.drawPixel(x, y + r, true);
    }
  }
  renderer.drawRect(0, y - 1, w, WATERFALL_ROWS + 2);

  drawFooter("Reset/Hold:Loc");
}

void SpectrumActivity::renderLocator() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int w = renderer.getScreenWidth();
  int y = metrics.topPadding + metrics.headerHeight + 20;
  char buf[64];

  snprintf(buf, sizeof(buf), "%.1f MHz", columnMhz(markerColumn));
  renderer.drawCenteredText(UI_12_FONT_ID, y, buf, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(UI_12_FONT_ID) + 16;

  // Relative to the last sweep's noise floor when there is one.
  const int rel = static_cast<int>(locatorLevel) - (haveSweep ? floorCode : 0);
  snprintf(buf, sizeof(buf), haveSweep ? "%+.1f dB over floor" : "%.1f dB (relative)", rel / 2.0f);
  renderer.drawCenteredText(UI_12_FONT_ID, y, buf, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(UI_12_FONT_ID) + 16;

  const int barW = w - 40;
  renderer.drawRect(20, y, barW, 24);
  const int fill = std::clamp(rel, 0, RANGE_CODES) * (barW - 4) / RANGE_CODES;
  if (fill > 0) renderer.fillRect(22, y + 2, fill, 20, true);
  y += 44;

  // Level history, newest on the right.
  const int graphH = 200;
  renderer.drawRect(0, y, w, graphH + 1);
  const int barStep = std::max(1, w / HISTORY);
  for (int i = 0; i < historyCount; i++) {
    const int level = std::clamp(static_cast<int>(history[i]) - (haveSweep ? floorCode : 0), 0, RANGE_CODES);
    const int h = level * graphH / RANGE_CODES;
    const int x = w - (historyCount - i) * barStep;
    if (h > 0 && x >= 0) renderer.fillRect(x, y + graphH - h, std::max(1, barStep - 1), h, true);
  }
  y += graphH + 10;
  renderer.drawCenteredText(SMALL_FONT_ID, y, "Walk around: the level rises toward the transmitter");

  drawFooter("Reset/Hold:Spec");
}
