#include "BarcodeActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BarcodeTables.h"

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

void BarcodeActivity::drawPattern(int x, int y, int h, const uint8_t pattern[6], int unitW) const {
    int cx = x;
    for (int i = 0; i < 6; i++) {
        int w = pattern[i] * unitW;
        if (i % 2 == 0) {
            // Bar (filled black)
            renderer.fillRect(cx, y, w, h, true);
        }
        // Space: just advance (background is white)
        cx += w;
    }
}

// ---------------------------------------------------------------------------
// Activity lifecycle
// ---------------------------------------------------------------------------

void BarcodeActivity::onEnter() {
    Activity::onEnter();
    state = TYPE_SELECT;
    barcodeType = CODE128;
    inputText.clear();
    requestUpdate();
}

void BarcodeActivity::onExit() {
    Activity::onExit();
}

void BarcodeActivity::launchKeyboard() {
    const char* title = "Enter Barcode Text";
    if (barcodeType == EAN13) title = "Enter 13 Digits";
    else if (barcodeType == CODE39) title = "Enter A-Z, 0-9, - . $/%+";

    startActivityForResult(
        std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, title, inputText, 0),
        [this](const ActivityResult& result) {
            if (result.isCancelled) {
                // Return to type selection
                state = TYPE_SELECT;
                requestUpdate();
            } else {
                inputText = std::get<KeyboardResult>(result.data).text;
                if (inputText.empty()) {
                    state = TYPE_SELECT;
                } else {
                    state = SHOWING;
                }
                requestUpdate();
            }
        });
    state = TEXT_INPUT;
}

void BarcodeActivity::loop() {
    if (state == TEXT_INPUT) {
        // Keyboard sub-activity is running; nothing to handle here
        return;
    }

    if (state == TYPE_SELECT) {
        if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
            finish();
            return;
        }
        if (mappedInput.wasPressed(MappedInputManager::Button::Up)) {
            barcodeType = static_cast<BarcodeType>(
                (static_cast<int>(barcodeType) - 1 + BARCODE_TYPE_COUNT) % BARCODE_TYPE_COUNT);
            requestUpdate();
        }
        if (mappedInput.wasPressed(MappedInputManager::Button::Down)) {
            barcodeType = static_cast<BarcodeType>(
                (static_cast<int>(barcodeType) + 1) % BARCODE_TYPE_COUNT);
            requestUpdate();
        }
        if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
            launchKeyboard();
        }
        return;
    }

    if (state == SHOWING) {
        if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
            finish();
            return;
        }
        if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
            state = TYPE_SELECT;
            requestUpdate();
        }
    }
}

// ---------------------------------------------------------------------------
// Render dispatch
// ---------------------------------------------------------------------------

void BarcodeActivity::render(RenderLock&&) {
    renderer.clearScreen();
    const auto& metrics = UITheme::getInstance().getMetrics();
    const auto pageWidth = renderer.getScreenWidth();
    const auto pageHeight = renderer.getScreenHeight();

    if (state == TYPE_SELECT) {
        GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight},
                       "Barcode Generator");

        // Three centered rows for type selection
        static const char* const TYPE_LABELS[BARCODE_TYPE_COUNT] = {
            "Code 128  (alphanumeric)",
            "Code 39   (A-Z, 0-9)",
            "EAN-13    (13 digits)",
        };

        const int rowH = 52;
        const int listTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
        const int totalH = rowH * BARCODE_TYPE_COUNT;
        int startY = listTop + (pageHeight - listTop - metrics.buttonHintsHeight - totalH) / 2;

        for (int i = 0; i < BARCODE_TYPE_COUNT; i++) {
            const int y = startY + i * rowH;
            const int margin = 40;
            const int w = pageWidth - 2 * margin;
            const bool selected = (i == static_cast<int>(barcodeType));

            if (selected) {
                renderer.fillRect(margin, y - 4, w, rowH - 4, true);
                renderer.drawCenteredText(UI_10_FONT_ID, y + 8, TYPE_LABELS[i], false);
            } else {
                renderer.drawRect(margin, y - 4, w, rowH - 4, true);
                renderer.drawCenteredText(UI_10_FONT_ID, y + 8, TYPE_LABELS[i], true);
            }
        }

        const auto labels = mappedInput.mapLabels("Back", "Select", "^", "v");
        GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

    } else if (state == SHOWING) {
        GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight},
                       "Barcode Generator");
        renderBarcode();

        const auto labels = mappedInput.mapLabels("Back", "New", "", "");
        GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }

    renderer.displayBuffer(HalDisplay::FULL_REFRESH);
}

// ---------------------------------------------------------------------------
// Barcode rendering
// ---------------------------------------------------------------------------

void BarcodeActivity::renderBarcode() const {
    switch (barcodeType) {
        case CODE128: renderCode128(); break;
        case CODE39:  renderCode39();  break;
        case EAN13:   renderEan13();   break;
    }
}

// --- Code 128B ---

void BarcodeActivity::renderCode128() const {
    const auto& metrics = UITheme::getInstance().getMetrics();
    const int pageWidth  = renderer.getScreenWidth();
    const int pageHeight = renderer.getScreenHeight();

    const int headerBottom = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
    const int footerTop    = pageHeight - metrics.buttonHintsHeight - metrics.verticalSpacing;

    // Build symbol sequence: [StartB] [data chars] [checksum] [Stop]
    // Limit input to printable ASCII (0x20..0x7E)
    static constexpr int MAX_DATA = 48;
    uint8_t syms[MAX_DATA + 4]; // StartB + data + check + Stop
    int symCount = 0;

    syms[symCount++] = 104; // Start B

    int checksum = 104; // Start B value
    int dataCount = 0;

    for (char c : inputText) {
        if (c < 0x20 || c > 0x7E) continue;
        if (dataCount >= MAX_DATA) break;
        uint8_t codeIdx = static_cast<uint8_t>(c - 0x20); // maps space->0, ! -> 1, etc.
        syms[symCount++] = codeIdx;
        checksum += static_cast<int>(codeIdx) * (dataCount + 1);
        dataCount++;
    }

    uint8_t checkVal = static_cast<uint8_t>(checksum % 103);
    syms[symCount++] = checkVal;
    syms[symCount++] = 106; // Stop

    // Calculate total units:
    // Each normal symbol = 11 units; Stop = 13 units (6-element pattern = 11 + trailing bar 2)
    // Quiet zones: 10 units each side
    int totalUnits = 10 + 10; // quiet zones
    for (int i = 0; i < symCount; i++) {
        if (syms[i] == 106) {
            totalUnits += 13; // Stop: 11 + trailing bar 2
        } else {
            totalUnits += 11;
        }
    }

    const int availW = pageWidth - 20; // 10px margin each side
    int unitW = availW / totalUnits;
    if (unitW < 1) unitW = 1;

    // Center the barcode
    const int barcodeW = totalUnits * unitW;
    const int startX = (pageWidth - barcodeW) / 2;

    // Bar height: fill most of the available vertical space
    const int barcodeH = 220;
    const int barcodeY = headerBottom + (footerTop - headerBottom - barcodeH - 30) / 2;

    // Draw quiet zone (white — already clear), then symbols
    int cx = startX + 10 * unitW; // skip left quiet zone

    for (int i = 0; i < symCount; i++) {
        const uint8_t* pat = CODE128_PATTERNS[syms[i]];
        drawPattern(cx, barcodeY, barcodeH, pat, unitW);

        // Advance past all 6 elements
        int symW = 0;
        for (int j = 0; j < 6; j++) symW += pat[j] * unitW;
        cx += symW;

        // Stop symbol: append trailing bar (width 2 units)
        if (syms[i] == 106) {
            renderer.fillRect(cx, barcodeY, 2 * unitW, barcodeH, true);
            cx += 2 * unitW;
        }
    }

    // Draw text label below barcode
    const int labelY = barcodeY + barcodeH + 10;
    static char labelBuf[53];  // 50 chars + ".." + NUL
    int len = 0;
    for (char c : inputText) {
        if (len >= 50) { labelBuf[len++] = '.'; labelBuf[len++] = '.'; break; }
        labelBuf[len++] = c;
    }
    labelBuf[len] = '\0';
    renderer.drawCenteredText(UI_10_FONT_ID, labelY, labelBuf, true);
}

// --- Code 39 ---

void BarcodeActivity::renderCode39() const {
    const auto& metrics = UITheme::getInstance().getMetrics();
    const int pageWidth  = renderer.getScreenWidth();
    const int pageHeight = renderer.getScreenHeight();

    const int headerBottom = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
    const int footerTop    = pageHeight - metrics.buttonHintsHeight - metrics.verticalSpacing;

    // Each character: 5 bars + 4 spaces = 9 elements, plus 1-unit inter-character gap
    // Narrow = 1 unit, Wide = 3 units
    // A typical character has: 2 wide + 7 narrow = 2*3 + 7*1 = 13 units (+ 1 gap = 14)
    // Star (start/stop): same pattern

    // Build list of pattern indices (into CODE39_PATTERNS / CODE39_STAR)
    static constexpr int MAX_C39 = 32;
    uint16_t patterns[MAX_C39 + 2]; // +2 for start/stop stars
    int count = 0;
    patterns[count++] = CODE39_STAR;

    for (char c : inputText) {
        if (count - 1 >= MAX_C39) break; // leave room for stop
        // Uppercase
        char uc = (c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c;
        // Find in character table
        const char* found = nullptr;
        for (int k = 0; CODE39_CHARS[k]; k++) {
            if (CODE39_CHARS[k] == uc) {
                found = CODE39_CHARS + k;
                patterns[count++] = CODE39_PATTERNS[k];
                break;
            }
        }
        (void)found; // unsupported chars silently skipped
    }
    patterns[count++] = CODE39_STAR;

    // Calculate units per character: sum of narrow/wide elements
    // For each pattern, tally units
    auto charUnits = [](uint16_t pat) -> int {
        int u = 0;
        for (int b = 8; b >= 0; b--) {
            u += ((pat >> b) & 1) ? 3 : 1;
        }
        return u;
    };

    int totalUnits = 20; // quiet zones
    for (int i = 0; i < count; i++) {
        totalUnits += charUnits(patterns[i]);
        if (i < count - 1) totalUnits += 1; // inter-char gap
    }

    const int availW = pageWidth - 20;
    int unitW = availW / totalUnits;
    if (unitW < 1) unitW = 1;

    const int barcodeW = totalUnits * unitW;
    const int startX = (pageWidth - barcodeW) / 2;

    const int barcodeH = 220;
    const int barcodeY = headerBottom + (footerTop - headerBottom - barcodeH - 30) / 2;

    int cx = startX + 10 * unitW; // left quiet zone

    for (int i = 0; i < count; i++) {
        uint16_t pat = patterns[i];
        // Draw 9 elements (alternating bar/space, bar first)
        for (int b = 8; b >= 0; b--) {
            int w = ((pat >> b) & 1) ? (3 * unitW) : unitW;
            int elemIdx = 8 - b; // 0-based element index
            if (elemIdx % 2 == 0) {
                // Bar
                renderer.fillRect(cx, barcodeY, w, barcodeH, true);
            }
            cx += w;
        }
        // Inter-character gap (1 narrow space)
        if (i < count - 1) {
            cx += unitW;
        }
    }

    // Label
    const int labelY = barcodeY + barcodeH + 10;
    static char labelBuf[37];  // 34 chars + ".." + NUL
    int len = 0;
    for (char c : inputText) {
        if (len >= 34) { labelBuf[len++] = '.'; labelBuf[len++] = '.'; break; }
        labelBuf[len++] = (c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c;
    }
    labelBuf[len] = '\0';
    renderer.drawCenteredText(UI_10_FONT_ID, labelY, labelBuf, true);
}

// --- EAN-13 ---

void BarcodeActivity::renderEan13() const {
    const auto& metrics = UITheme::getInstance().getMetrics();
    const int pageWidth  = renderer.getScreenWidth();
    const int pageHeight = renderer.getScreenHeight();

    const int headerBottom = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
    const int footerTop    = pageHeight - metrics.buttonHintsHeight - metrics.verticalSpacing;

    // Validate: must be exactly 13 digits
    if (inputText.size() != 13) {
        renderer.drawCenteredText(UI_10_FONT_ID, (headerBottom + footerTop) / 2 - 20,
                                  "EAN-13 requires exactly 13 digits", true);
        return;
    }
    for (char c : inputText) {
        if (c < '0' || c > '9') {
            renderer.drawCenteredText(UI_10_FONT_ID, (headerBottom + footerTop) / 2 - 20,
                                      "EAN-13: digits only (0-9)", true);
            return;
        }
    }

    int digits[13];
    for (int i = 0; i < 13; i++) digits[i] = inputText[i] - '0';

    // Verify check digit (digit 12)
    int sum = 0;
    for (int i = 0; i < 12; i++) {
        sum += digits[i] * (i % 2 == 0 ? 1 : 3);
    }
    int calcCheck = (10 - (sum % 10)) % 10;
    if (calcCheck != digits[12]) {
        static char errbuf[48];
        snprintf(errbuf, sizeof(errbuf), "Bad check digit (expected %d)", calcCheck);
        renderer.drawCenteredText(UI_10_FONT_ID, (headerBottom + footerTop) / 2 - 20, errbuf, true);
        return;
    }

    // EAN-13 structure:
    //  3 (guard) | 6*7 (left, L/G by parity) | 5 (center guard) | 6*7 (right, R) | 3 (guard)
    // Total = 3 + 42 + 5 + 42 + 3 = 95 modules + 2 quiet zones (11 each)
    const int totalUnits = 11 + 3 + 42 + 5 + 42 + 3 + 11; // = 117

    const int availW = pageWidth - 20;
    int unitW = availW / totalUnits;
    if (unitW < 1) unitW = 1;

    const int barcodeW = totalUnits * unitW;
    const int startX   = (pageWidth - barcodeW) / 2;

    const int barcodeH = 220;
    const int guardExt = 15; // guard bars extend below normal bars
    const int barcodeY = headerBottom + (footerTop - headerBottom - barcodeH - 30) / 2;

    // Helper: draw a 7-module pattern from a uint8_t bitmask (MSB first)
    auto draw7 = [&](int& cx, uint8_t pattern, bool extended) {
        int h = extended ? (barcodeH + guardExt) : barcodeH;
        for (int bit = 6; bit >= 0; bit--) {
            int w = unitW;
            if ((pattern >> bit) & 1) {
                renderer.fillRect(cx, barcodeY, w, h, true);
            }
            cx += w;
        }
    };

    // Helper: draw guard bars (bar-space-bar = 1,0,1)
    auto drawGuard = [&](int& cx, bool extended) {
        int h = extended ? (barcodeH + guardExt) : barcodeH;
        renderer.fillRect(cx, barcodeY, unitW, h, true); cx += unitW; // bar
        cx += unitW;                                                    // space
        renderer.fillRect(cx, barcodeY, unitW, h, true); cx += unitW; // bar
    };

    // Helper: draw center guard (space-bar-space-bar-space = 0,1,0,1,0)
    auto drawCenter = [&](int& cx) {
        cx += unitW;                                                         // space
        renderer.fillRect(cx, barcodeY, unitW, barcodeH + guardExt, true); cx += unitW; // bar
        cx += unitW;                                                         // space
        renderer.fillRect(cx, barcodeY, unitW, barcodeH + guardExt, true); cx += unitW; // bar
        cx += unitW;                                                         // space
    };

    int cx = startX + 11 * unitW; // left quiet zone

    // Left guard
    drawGuard(cx, true);

    // Left 6 digits using L/G parity from first digit
    uint8_t parity = EAN13_PARITY[digits[0]];
    for (int i = 1; i <= 6; i++) {
        int d = digits[i];
        bool useG = (parity >> (6 - i)) & 1;
        draw7(cx, useG ? EAN13_G[d] : EAN13_L[d], false);
    }

    // Center guard
    drawCenter(cx);

    // Right 6 digits using R-codes
    for (int i = 7; i <= 12; i++) {
        draw7(cx, EAN13_R[digits[i]], false);
    }

    // Right guard
    drawGuard(cx, true);

    // Draw the first digit (system digit) to the left of the barcode
    char sysBuf[2] = {static_cast<char>('0' + digits[0]), '\0'};
    int sysDX = startX + 11 * unitW - renderer.getTextWidth(UI_10_FONT_ID, sysBuf) - 4;
    renderer.drawText(UI_10_FONT_ID, sysDX, barcodeY + barcodeH - 16, sysBuf, true);

    // Draw the 12-digit label split below guard extensions
    static char leftBuf[8], rightBuf[8];
    snprintf(leftBuf,  sizeof(leftBuf),  "%d%d%d%d%d%d", digits[1], digits[2], digits[3], digits[4], digits[5], digits[6]);
    snprintf(rightBuf, sizeof(rightBuf), "%d%d%d%d%d%d", digits[7], digits[8], digits[9], digits[10], digits[11], digits[12]);

    const int labelY = barcodeY + barcodeH + guardExt + 4;

    // Left group: center under left 6 digits zone
    // Left zone: after guard (3) for 42 modules
    int leftZoneX  = startX + (11 + 3) * unitW;
    int leftZoneW  = 42 * unitW;
    int rightZoneX = startX + (11 + 3 + 42 + 5) * unitW;
    int rightZoneW = 42 * unitW;

    int lw = renderer.getTextWidth(UI_10_FONT_ID, leftBuf);
    int rw = renderer.getTextWidth(UI_10_FONT_ID, rightBuf);
    renderer.drawText(UI_10_FONT_ID, leftZoneX  + (leftZoneW  - lw) / 2, labelY, leftBuf,  true);
    renderer.drawText(UI_10_FONT_ID, rightZoneX + (rightZoneW - rw) / 2, labelY, rightBuf, true);
}
