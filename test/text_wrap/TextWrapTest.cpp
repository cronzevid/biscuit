#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "util/TextWrap.h"

namespace {

using Lines = std::vector<std::string>;

// Monospace: every UTF-8 code point is 1 unit wide.
int codepoints(const std::string& s) {
  int n = 0;
  for (const char c : s) {
    if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) n++;
  }
  return n;
}

Lines wrap(const std::string& text, const int width, const size_t maxLines = 0) {
  return TextWrap::wrap(text, width, codepoints, maxLines);
}

TEST(TextWrap, EmptyInput) {
  EXPECT_TRUE(wrap("", 10).empty());
  EXPECT_TRUE(TextWrap::wrap("abc", 10, nullptr).empty());
}

TEST(TextWrap, UnlimitedLinesDoesNotDropContent) {
  // Regression: GfxRenderer::wrappedText(..., maxLines = 0) returned nothing, so the SD file
  // viewer, HTTP client body and steganography message screens were always blank.
  EXPECT_EQ(wrap("hello world", 20), (Lines{"hello world"}));
}

TEST(TextWrap, WrapsAtSpaces) {
  EXPECT_EQ(wrap("the quick brown fox", 10), (Lines{"the quick", "brown fox"}));
  EXPECT_EQ(wrap("aaa bbb ccc", 7), (Lines{"aaa bbb", "ccc"}));
}

TEST(TextWrap, HonoursNewlinesAndBlankLines) {
  EXPECT_EQ(wrap("line1\nline2", 20), (Lines{"line1", "line2"}));
  EXPECT_EQ(wrap("a\n\nb", 20), (Lines{"a", "", "b"}));
  EXPECT_EQ(wrap("\n", 20), (Lines{""}));
}

TEST(TextWrap, TrailingNewlineDoesNotAddLine) {
  EXPECT_EQ(wrap("a\nb\n", 20), (Lines{"a", "b"}));
  EXPECT_EQ(wrap("a\n\n", 20), (Lines{"a", ""}));
}

TEST(TextWrap, HandlesCrLf) {
  EXPECT_EQ(wrap("key=1\r\nother=2\r\n", 20), (Lines{"key=1", "other=2"}));
}

TEST(TextWrap, TabsAndControlCharacters) {
  EXPECT_EQ(wrap("a\tb", 20), (Lines{"a b"}));
  EXPECT_EQ(wrap(std::string("a\x01\x7f" "b"), 20), (Lines{"a\x7f" "b"}));
}

TEST(TextWrap, SkipsUtf8Bom) { EXPECT_EQ(wrap("\xEF\xBB\xBFhello", 20), (Lines{"hello"})); }

TEST(TextWrap, KeepsIndentation) {
  EXPECT_EQ(wrap("  indented", 20), (Lines{"  indented"}));
  EXPECT_EQ(wrap("a  b", 20), (Lines{"a  b"}));
}

TEST(TextWrap, HardBreaksLongWords) {
  // Regression: wrappedText stopped at the first over-wide word and dropped the rest of the text.
  EXPECT_EQ(wrap("abcdefghij", 4), (Lines{"abcd", "efgh", "ij"}));
  EXPECT_EQ(wrap("hi abcdefgh there", 4), (Lines{"hi", "abcd", "efgh", "ther", "e"}));
}

TEST(TextWrap, HardBreakRespectsUtf8Boundaries) {
  const std::string word = "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82";  // "привет", 6 code points
  const Lines lines = wrap(word, 4);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0], "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2");
  EXPECT_EQ(lines[1], "\xD0\xB5\xD1\x82");
}

TEST(TextWrap, SingleGlyphWiderThanLineStillProgresses) {
  const auto wide = [](const std::string& s) { return static_cast<int>(s.size()) * 10; };
  EXPECT_EQ(TextWrap::wrap("abc", 5, wide), (Lines{"a", "b", "c"}));
}

TEST(TextWrap, NonPositiveWidthDoesNotHang) {
  EXPECT_EQ(wrap("ab", 0), (Lines{"a", "b"}));
  EXPECT_EQ(wrap("ab", -5), (Lines{"a", "b"}));
}

TEST(TextWrap, MaxLinesCapsOutput) {
  EXPECT_EQ(wrap("a\nb\nc\nd", 20, 2), (Lines{"a", "b"}));
  EXPECT_EQ(wrap("abcdefghij", 2, 3), (Lines{"ab", "cd", "ef"}));
}

TEST(TextWrap, EveryLineFitsAndNoTextIsLost) {
  std::string text;
  for (int i = 0; i < 200; i++) {
    text += "word" + std::to_string(i) + (i % 7 == 0 ? "\n" : " ");
  }
  text += "averyveryveryverylongtokenwithoutspaces";
  const int width = 13;
  const Lines lines = wrap(text, width);

  std::string rejoined;
  for (const auto& line : lines) {
    EXPECT_LE(codepoints(line), width) << line;
    rejoined += line;
  }
  std::string expected;
  for (const char c : text) {
    if (c != ' ' && c != '\n') expected += c;
  }
  std::string actual;
  for (const char c : rejoined) {
    if (c != ' ') actual += c;
  }
  EXPECT_EQ(actual, expected);
}

}  // namespace
