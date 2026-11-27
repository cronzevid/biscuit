#include "TextWrap.h"

namespace TextWrap {

namespace {

// Byte length of the UTF-8 sequence starting at s[i], clamped to valid continuation bytes so
// malformed input still advances by at least one byte.
size_t codepointLength(const std::string& s, const size_t i) {
  const auto lead = static_cast<unsigned char>(s[i]);
  size_t expected = 1;
  if (lead >= 0xF0) {
    expected = 4;
  } else if (lead >= 0xE0) {
    expected = 3;
  } else if (lead >= 0xC0) {
    expected = 2;
  }
  size_t n = 1;
  while (n < expected && i + n < s.size() && (static_cast<unsigned char>(s[i + n]) & 0xC0) == 0x80) {
    n++;
  }
  return n;
}

class Wrapper {
 public:
  Wrapper(const int maxWidth, const MeasureFn& measure, const size_t maxLines)
      : maxWidth(maxWidth), measure(measure), maxLines(maxLines) {}

  bool full() const { return maxLines != 0 && lines.size() >= maxLines; }

  void emit(std::string line) {
    if (!full()) lines.push_back(std::move(line));
  }

  void wrapParagraph(const std::string& para) {
    if (para.empty()) {
      emit("");
      return;
    }

    std::string current;
    bool lineStarted = false;
    size_t start = 0;
    while (start <= para.size() && !full()) {
      size_t space = para.find(' ', start);
      if (space == std::string::npos) space = para.size();
      const std::string word = para.substr(start, space - start);
      start = space + 1;

      std::string candidate = lineStarted ? current + " " + word : word;
      if (measure(candidate) <= maxWidth) {
        current = std::move(candidate);
        lineStarted = true;
        continue;
      }

      if (lineStarted) {
        emit(std::move(current));
        current.clear();
        lineStarted = false;
      }

      if (measure(word) <= maxWidth) {
        current = word;
        lineStarted = true;
        continue;
      }

      // Hard-break an over-wide word; every piece holds at least one code point.
      std::string piece;
      for (size_t i = 0; i < word.size();) {
        const size_t len = codepointLength(word, i);
        const std::string cp = word.substr(i, len);
        i += len;
        if (!piece.empty() && measure(piece + cp) > maxWidth) {
          emit(std::move(piece));
          piece.clear();
        }
        piece += cp;
      }
      current = std::move(piece);
      lineStarted = true;
    }

    if (lineStarted) emit(std::move(current));
  }

  std::vector<std::string> lines;

 private:
  int maxWidth;
  const MeasureFn& measure;
  size_t maxLines;
};

}  // namespace

std::vector<std::string> wrap(const std::string& text, const int maxWidth, const MeasureFn& measure,
                              const size_t maxLines) {
  Wrapper wrapper(maxWidth < 1 ? 1 : maxWidth, measure, maxLines);
  if (text.empty() || !measure) return std::move(wrapper.lines);

  size_t pos = 0;
  if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) pos = 3;

  std::string para;
  for (; pos <= text.size() && !wrapper.full(); pos++) {
    const char c = pos < text.size() ? text[pos] : '\n';
    if (c == '\n') {
      // A trailing '\n' terminates the last line, it does not open a new empty one.
      if (pos < text.size() || !para.empty()) wrapper.wrapParagraph(para);
      para.clear();
      continue;
    }
    if (c == '\t') {
      para += ' ';
    } else if (static_cast<unsigned char>(c) >= 0x20) {
      para += c;  // drops '\r' (so "\r\n" works) and other control bytes
    }
  }
  return std::move(wrapper.lines);
}

}  // namespace TextWrap
