// SPDX-License-Identifier: GPL-3.0-or-later
// ESP32-C3 receiver adapted from ESPARGOS esp-sdr main/targets/esp32c3/receiver.c
// (https://github.com/ESPARGOS/esp-sdr) for biscuit: no serial protocol, the capture bank is
// taken from the heap at run time instead of a link-time reservation, and the capture window
// runs on a task whose stack lies outside the bank.
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32C3

#include "esp_sdr_c3.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rx_lo.h"
#include "rx_recalibration.h"
#include "rx_tuning.h"
#include "soc/soc.h"

// The dump engine writes the upper half of SRAM block 1; while it owns the block the CPU
// cannot read or write any of it, and biscuit keeps static data in the lower half.
#define BLOCK_LO       0x3fca0000u
#define DUMP_LO        0x3fcb0000u
#define BLOCK_HI       0x3fcc0000u
#define IQ_BUFFER      ((volatile uint32_t *)DUMP_LO)
#define SRAM_OWNER_REG 0x600c1020u
#define DUMP_CTRL      0x60033d5cu
#define DUMP_LANES     0x60033d90u
#define MARKER         0xa5a0055au

extern void stop_tx_tone(unsigned);
extern void rom_pbus_workmode(void);
extern void rom_pbus_xpd_rx_on(unsigned);
extern void rom_pbus_xpd_tx_off(void);
extern void rom_set_rxclk_en(unsigned);
extern void set_chanfreq(unsigned, unsigned);
extern void phy_set_freq(unsigned, int);

// esp-sdr's pinned IDF links force_rx_gain(manual, index, unused); IDF 5.5's libphy exports the
// same register write (0x6001c02c: bit 23 = forced, index from bit 24) as phy_force_rx_gain.
extern void phy_force_rx_gain(unsigned manual, unsigned index);
void force_rx_gain(unsigned manual, unsigned index, unsigned unused) {
    (void)unused;
    phy_force_rx_gain(manual, index);
}

static void reply(const char *s) { (void)s; }  // burst_gain.h's text parser is not used here
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "burst_gain.h"
#pragma GCC diagnostic pop

static unsigned frequency_mhz = 2412;
static bool rx_ready;

static void tune_rx(unsigned mhz) {
    static unsigned calibrated_mhz;
    if (calibrated_mhz != mhz || rx_recalibration_stale()) {
        rx_recalibrate(mhz);
        calibrated_mhz = mhz;
    }
    rx_lo_plan_t plan = rx_lo_plan(mhz);
    bool channel = (mhz >= 2412 && mhz <= 2472 && (mhz - 2412) % 5 == 0) || mhz == 2484;
    rx_lo_select(false);
    set_chanfreq(channel ? mhz : 2412, 0);
    if (!channel) phy_set_freq(plan.mhz, plan.offset_khz);
}

static void prepare_rx(void) {
    if (rx_ready && !rx_recalibration_stale()) {
        if (gain_mode == GAIN_MANUAL) gain_applied = rx_gain_verified_check(gain_code);
        return;
    }
    tune_rx(frequency_mhz);
    stop_tx_tone(1);
    rom_pbus_workmode();
    rom_pbus_xpd_tx_off();
    rom_pbus_xpd_rx_on(1);
    rom_set_rxclk_en(1);
    rx_lo_select(rx_lo_plan(frequency_mhz).alternate);
    esp_rom_delay_us(3000);
    gain_apply();
    rx_ready = true;
}

// ---- Capture bank ownership ------------------------------------------------------------

#define MAX_PIECES 512
#define MAX_HELD   48
static void *held[MAX_HELD];  // heap pieces inside the block (the engine's half is one piece)
static int held_count;
static StaticTask_t *capture_tcb;
static StackType_t *capture_stack;
#define CAPTURE_STACK_WORDS 768

static bool in_block(const void *p, size_t size) {
    uintptr_t a = (uintptr_t)p;
    return a < BLOCK_HI && a + size > BLOCK_LO;
}

// The largest free block can refuse its own size (alignment); step down until it fits.
static void *grab_largest(void) {
    for (size_t size = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); size >= 16; size = size > 64 ? size - 64 : size / 2) {
        void *p = heap_caps_malloc(size, MALLOC_CAP_8BIT);
        if (p) return p;
    }
    return NULL;
}

static void release_held(void) {
    for (int i = 0; i < held_count; i++) heap_caps_free(held[i]);
    held_count = 0;
}

extern char _bss_end;  // end of static data (linker)

bool esp_sdr_reserve(void) {
    if (held_count) return true;
    // Static data must stay below the engine's half (esp-sdr guards this at link time).
    if ((uintptr_t)&_bss_end > DUMP_LO) return false;
    void **pieces = heap_caps_malloc(sizeof(void *) * MAX_PIECES, MALLOC_CAP_8BIT);
    if (!pieces) return false;
    int n = 0;
    bool ok = true;

    // Exhaust the heap, then return what lies outside the block: afterwards every free byte
    // of the block is ours, so neither a stack nor a Wi-Fi buffer can land there later.
    vTaskSuspendAll();
    while (n < MAX_PIECES) {
        void *p = grab_largest();
        if (!p) break;
        pieces[n++] = p;
    }
    // Pieces inside the block: free them so neighbours coalesce, then take them back whole.
    for (int i = 0; i < n; i++) {
        if (pieces[i] && in_block(pieces[i], heap_caps_get_allocated_size(pieces[i]))) {
            heap_caps_free(pieces[i]);
            pieces[i] = NULL;
        }
    }
    while (held_count < MAX_HELD) {
        void *p = grab_largest();
        if (!p) break;
        held[held_count++] = p;
    }
    for (int i = 0; i < n; i++) heap_caps_free(pieces[i]);  // outside the block
    xTaskResumeAll();
    heap_caps_free(pieces);

    // The engine's half must be one piece of ours, its header below DUMP_LO and the next
    // block's header at or above BLOCK_HI; trim what reaches past the block.
    int dump = -1;
    for (int i = 0; i < held_count; i++) {
        uintptr_t a = (uintptr_t)held[i];
        uintptr_t end = a + heap_caps_get_allocated_size(held[i]);
        if (!in_block(held[i], end - a)) continue;
        if (end > BLOCK_HI + 64) {
            void *t = heap_caps_realloc(held[i], BLOCK_HI + 64 - a, MALLOC_CAP_8BIT);
            if (t != held[i]) ok = false;  // shrinking is in place; anything else is unexpected
            end = BLOCK_HI + 64;
        }
        if (a <= DUMP_LO && end >= BLOCK_HI) dump = i;
    }
    // Keep only pieces that touch the block.
    for (int i = 0; i < held_count; i++) {
        if (!in_block(held[i], heap_caps_get_allocated_size(held[i]))) {
            heap_caps_free(held[i]);
            held[i] = held[--held_count];
            if (dump == held_count) dump = i;
            i--;
        }
    }
    if (!ok || dump < 0) {
        release_held();
        return false;
    }

    // The capture task's stack and TCB come from outside the block (the block is all ours).
    capture_stack = heap_caps_malloc(CAPTURE_STACK_WORDS * sizeof(StackType_t), MALLOC_CAP_8BIT);
    capture_tcb = heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_8BIT);
    if (!capture_stack || !capture_tcb || in_block(capture_stack, CAPTURE_STACK_WORDS * sizeof(StackType_t))) {
        heap_caps_free(capture_stack);
        heap_caps_free(capture_tcb);
        capture_stack = NULL;
        capture_tcb = NULL;
        release_held();
        return false;
    }
    return true;
}

// ---- Capture window ---------------------------------------------------------------------

static TaskHandle_t capture_task;
static TaskHandle_t requester;
static volatile unsigned request_n, request_divider;
static volatile bool request_done;

// Runs with the block handed to the engine: registers, this stack and IRAM code only.
static IRAM_ATTR bool dump_window(unsigned n, unsigned divider, uint32_t timeout_cycles) {
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    taskENTER_CRITICAL(&mux);
    uint32_t owner = REG_READ(SRAM_OWNER_REG);
    uint32_t start = esp_cpu_get_cycle_count();
    REG_WRITE(DUMP_CTRL, 0);
    REG_WRITE(DUMP_LANES, (1u << 6) | (2u << 12) | (3u << 18));
    REG_WRITE(SRAM_OWNER_REG, (owner & ~7u) | 2u | 8u);
    __asm__ volatile("fence rw,rw" ::: "memory");
    // Bit 15 halves the 80 MS/s dump clock, bit 16 divides it by five.
    uint32_t ctrl = 0x80000000u | n | (divider == 1 ? 1u << 15 : divider == 6 ? 1u << 16 : 0);
    REG_WRITE(DUMP_CTRL, ctrl);
    REG_WRITE(DUMP_CTRL, ctrl | (1u << 19));
    REG_WRITE(DUMP_CTRL, ctrl);
    while (!(REG_READ(DUMP_CTRL) & (1u << 18)) && esp_cpu_get_cycle_count() - start < timeout_cycles) {
    }
    bool done = (REG_READ(DUMP_CTRL) & (1u << 18)) != 0;
    REG_WRITE(DUMP_CTRL, 0);
    REG_WRITE(SRAM_OWNER_REG, owner);
    __asm__ volatile("fence rw,rw" ::: "memory");
    taskEXIT_CRITICAL(&mux);
    return done;
}

static void capture_main(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const uint32_t timeout = esp_rom_get_cpu_ticks_per_us() * 20000u;  // 20 ms
        request_done = dump_window(request_n, request_divider, timeout);
        xTaskNotifyGive(requester);
    }
}

bool esp_sdr_begin(unsigned mhz) {
    if (!held_count || !capture_stack) return false;
    if (!capture_task) {
        capture_task = xTaskCreateStatic(capture_main, "sdr_dump", CAPTURE_STACK_WORDS, NULL,
                                         configMAX_PRIORITIES - 2, capture_stack, capture_tcb);
        if (!capture_task) return false;
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_promiscuous(true);
    frequency_mhz = mhz;
    rx_ready = false;
    prepare_rx();
    return gain_applied;
}

bool esp_sdr_tune(unsigned mhz) {
    if (!rx_frequency_valid(mhz)) return false;
    if (mhz != frequency_mhz) {
        frequency_mhz = mhz;
        rx_ready = false;
    }
    return true;
}

bool esp_sdr_set_gain(bool manual, unsigned index) {
    gain_mode = manual ? GAIN_MANUAL : GAIN_HARDWARE;
    gain_code = index;
    if (rx_ready) gain_apply();
    return gain_applied;
}

unsigned esp_sdr_gain_max(void) { return gain_max(); }

const uint32_t *esp_sdr_capture(unsigned n, unsigned rate_code) {
    if (!capture_task || n == 0 || n > ESP_SDR_MAX_SAMPLES) return NULL;
    if (rate_code != ESP_SDR_RATE_80M && rate_code != ESP_SDR_RATE_40M && rate_code != ESP_SDR_RATE_16M) return NULL;
    prepare_rx();
    if (!gain_applied) return NULL;
    for (unsigned j = 0; j < n; j++) IQ_BUFFER[j] = MARKER;

    request_n = n;
    request_divider = rate_code;
    request_done = false;
    requester = xTaskGetCurrentTaskHandle();
    xTaskNotifyGive(capture_task);
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200)) || !request_done) return NULL;

    // A word still holding the marker was never written: a truncated capture.
    for (unsigned j = 0; j < n; j++) {
        if (IQ_BUFFER[j] == MARKER) return NULL;
    }
    return (const uint32_t *)IQ_BUFFER;
}

void esp_sdr_end(void) {
    if (capture_task) {
        vTaskDelete(capture_task);
        capture_task = NULL;
    }
    heap_caps_free(capture_stack);
    heap_caps_free(capture_tcb);
    capture_stack = NULL;
    capture_tcb = NULL;
    esp_wifi_set_promiscuous(false);
    rx_ready = false;
    release_held();
}

#endif  // CONFIG_IDF_TARGET_ESP32C3
