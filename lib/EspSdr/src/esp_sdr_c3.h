// SPDX-License-Identifier: GPL-3.0-or-later
// Receive-only SDR on the ESP32-C3 Wi-Fi receiver, after ESPARGOS esp-sdr
// (https://github.com/ESPARGOS/esp-sdr). See LICENSE in this library.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Sample-rate codes of the dump engine.
#define ESP_SDR_RATE_80M 0u
#define ESP_SDR_RATE_40M 1u
#define ESP_SDR_RATE_16M 6u
#define ESP_SDR_MAX_SAMPLES 16380u

// Take the capture bank from the heap (the engine writes 0x3fcb0000..0x3fcc0000 and the CPU
// loses the whole 0x3fca0000..0x3fcc0000 block meanwhile) and start the capture task.
// Call with the radio off, before Wi-Fi starts. False: the bank is in use; a fresh boot helps.
bool esp_sdr_reserve(void);
// Wi-Fi must be started (any mode) before this: promiscuous RX keeps the receiver running.
bool esp_sdr_begin(unsigned mhz);
bool esp_sdr_tune(unsigned mhz);
// Manual PHY gain index (not dB), or hardware AGC.
bool esp_sdr_set_gain(bool manual, unsigned index);
unsigned esp_sdr_gain_max(void);
// Capture n I/Q words into the bank. Each word: I bits 0..9, Q bits 10..19 (signed),
// gain index from bit 20. The pointer stays valid until the next capture or esp_sdr_end().
// The caller must keep display and SD DMA idle during the call.
const uint32_t* esp_sdr_capture(unsigned n, unsigned rateCode);
void esp_sdr_end(void);

static inline int esp_sdr_i(uint32_t w) { return (int32_t)(w << 22) >> 22; }
static inline int esp_sdr_q(uint32_t w) { return (int32_t)(w << 12) >> 22; }

#ifdef __cplusplus
}
#endif
