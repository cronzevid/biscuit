#pragma once
#include <cmath>
#include <cstdint>
#include <utility>

// Integer FFT for the C3 (no FPU), used by the Spectrum app.
namespace fftq15 {

inline int16_t clamp16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : static_cast<int16_t>(v); }

// In-place radix-2 DIT FFT on interleaved Q15 complex data. Each stage halves, so the
// output is DFT/N and never overflows (no FPU on the C3: integer only).
inline void transform(int16_t* x, const int16_t* tw, const int n) {
  for (int i = 1, j = 0; i < n; i++) {
    int bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      std::swap(x[2 * i], x[2 * j]);
      std::swap(x[2 * i + 1], x[2 * j + 1]);
    }
  }
  for (int len = 2; len <= n; len <<= 1) {
    const int half = len / 2;
    const int step = n / len;
    for (int i = 0; i < n; i += len) {
      for (int k = 0; k < half; k++) {
        const int32_t wr = tw[2 * k * step];
        const int32_t wi = tw[2 * k * step + 1];
        const int a = 2 * (i + k);
        const int b = 2 * (i + k + half);
        const int32_t tr = (x[b] * wr - x[b + 1] * wi) >> 15;
        const int32_t ti = (x[b] * wi + x[b + 1] * wr) >> 15;
        const int32_t ur = x[a];
        const int32_t ui = x[a + 1];
        x[a] = static_cast<int16_t>((ur + tr) >> 1);
        x[a + 1] = static_cast<int16_t>((ui + ti) >> 1);
        x[b] = static_cast<int16_t>((ur - tr) >> 1);
        x[b + 1] = static_cast<int16_t>((ui - ti) >> 1);
      }
    }
  }
}


// twiddle[2k], twiddle[2k+1] = cos, -sin of 2*pi*k/n in Q15, for k < n/2.
inline void makeTwiddles(int16_t* twiddle, const int n) {
  for (int k = 0; k < n / 2; k++) {
    const double a = 2.0 * M_PI * k / n;
    twiddle[2 * k] = static_cast<int16_t>(std::lround(32767.0 * std::cos(a)));
    twiddle[2 * k + 1] = static_cast<int16_t>(std::lround(-32767.0 * std::sin(a)));
  }
}

}  // namespace fftq15
