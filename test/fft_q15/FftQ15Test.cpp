#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include "util/FftQ15.h"

namespace {

constexpr int N = 512;

std::vector<int16_t> tone(const int bin, const double amplitude) {
  std::vector<int16_t> x(2 * N);
  for (int j = 0; j < N; j++) {
    const double a = 2.0 * M_PI * bin * j / N;
    x[2 * j] = static_cast<int16_t>(std::lround(amplitude * std::cos(a)));
    x[2 * j + 1] = static_cast<int16_t>(std::lround(amplitude * std::sin(a)));
  }
  return x;
}

int peakBin(const std::vector<int16_t>& x) {
  int best = 0;
  int64_t bestPower = -1;
  for (int k = 0; k < N; k++) {
    const int64_t p = int64_t{x[2 * k]} * x[2 * k] + int64_t{x[2 * k + 1]} * x[2 * k + 1];
    if (p > bestPower) {
      bestPower = p;
      best = k;
    }
  }
  return best;
}

TEST(FftQ15, ComplexToneLandsInItsBin) {
  std::vector<int16_t> tw(N);
  fftq15::makeTwiddles(tw.data(), N);
  for (const int bin : {1, 37, 200, N - 5}) {  // N-5: a negative frequency (-5 bins)
    auto x = tone(bin, 20000);
    fftq15::transform(x.data(), tw.data(), N);
    EXPECT_EQ(peakBin(x), bin);
    // Output is DFT/N: a full-scale complex tone keeps its amplitude in one bin.
    EXPECT_NEAR(x[2 * bin], 20000, 200);
  }
}

TEST(FftQ15, FullScaleInputDoesNotOverflow) {
  std::vector<int16_t> tw(N);
  fftq15::makeTwiddles(tw.data(), N);
  std::vector<int16_t> x(2 * N, 32767);  // DC at full scale on both rails
  fftq15::transform(x.data(), tw.data(), N);
  EXPECT_EQ(peakBin(x), 0);
  EXPECT_NEAR(x[0], 32767, 64);
  EXPECT_NEAR(x[1], 32767, 64);
}

}  // namespace
