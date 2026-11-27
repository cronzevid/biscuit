#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

// Line wrapping for scrollable text viewers (file viewer, HTTP response body, ...).
//
// Unlike GfxRenderer::wrappedText (meant for short titles: requires maxLines > 0,
// ignores '\n' and stops at the first over-wide word), this never drops content:
//  - '\n' and "\r\n" start a new line, empty lines are preserved;
//  - tabs become a single space, other control bytes are dropped, a leading UTF-8 BOM is skipped;
//  - words are wrapped at spaces, runs of spaces inside a line are kept;
//  - a word wider than maxWidth is hard-broken on UTF-8 code point boundaries.
namespace TextWrap {

using MeasureFn = std::function<int(const std::string&)>;

// maxLines == 0 means unlimited.
std::vector<std::string> wrap(const std::string& text, int maxWidth, const MeasureFn& measure, size_t maxLines = 0);

}  // namespace TextWrap
