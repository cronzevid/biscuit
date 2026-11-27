#include "QrUtils.h"

#include <Utf8.h>
#include <qrcode.h>

#include <algorithm>
#include <memory>

#include "Logging.h"
#include "QrVersion.h"

void QrUtils::drawQrCode(const GfxRenderer& renderer, const Rect& bounds, const std::string& textPayload) {
  size_t len = textPayload.length();

  // Truncate to the largest payload we encode, at a UTF-8 safe boundary.
  std::string truncated;
  const char* payload = textPayload.c_str();
  if (len > QrVersion::maxPayload()) {
    len = utf8SafeTruncateBuffer(textPayload.c_str(), static_cast<int>(QrVersion::maxPayload()));
    truncated = textPayload.substr(0, len);
    payload = truncated.c_str();
  }

  // Pick the version from byte-mode capacities: the old thresholds (114/395/...) were
  // alphanumeric capacities, so ordinary text of 79-114 bytes overran a version 4 code.
  const int version = QrVersion::pick(len);
  if (version == 0) {
    LOG_ERR("QR", "Payload too large (%u bytes)", static_cast<unsigned>(len));
    return;
  }

  // Make sure we have a large enough buffer on the heap to avoid blowing the stack
  uint32_t bufferSize = qrcode_getBufferSize(version);
  auto qrcodeBytes = std::make_unique<uint8_t[]>(bufferSize);

  QRCode qrcode;
  // Initialize the QR code. We use ECC_LOW for max capacity.
  int8_t res = qrcode_initText(&qrcode, qrcodeBytes.get(), version, ECC_LOW, payload);

  if (res == 0) {
    // Determine the optimal pixel size.
    const int maxDim = std::min(bounds.width, bounds.height);

    int px = maxDim / qrcode.size;
    if (px < 1) px = 1;

    // Calculate centering X and Y
    const int qrDisplaySize = qrcode.size * px;
    const int xOff = bounds.x + (bounds.width - qrDisplaySize) / 2;
    const int yOff = bounds.y + (bounds.height - qrDisplaySize) / 2;

    // Draw the QR Code
    for (uint8_t cy = 0; cy < qrcode.size; cy++) {
      for (uint8_t cx = 0; cx < qrcode.size; cx++) {
        if (qrcode_getModule(&qrcode, cx, cy)) {
          renderer.fillRect(xOff + px * cx, yOff + px * cy, px, px, true);
        }
      }
    }
  } else {
    // If it fails (e.g. text too large), log an error
    LOG_ERR("QR", "Text too large for QR Code version %d", version);
  }
}
