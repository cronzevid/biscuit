#include <gtest/gtest.h>

#include <string>
#include <vector>
#include <cstdio>
#include <string>

#include "FsHelpers.h"

namespace {

TEST(NormalisePath, CollapsesSeparatorsAndDropsLeadingSlash) {
  EXPECT_EQ(FsHelpers::normalisePath("/books/sci-fi/dune.epub"), "books/sci-fi/dune.epub");
  EXPECT_EQ(FsHelpers::normalisePath("//books///dune.epub/"), "books/dune.epub");
  EXPECT_EQ(FsHelpers::normalisePath("books"), "books");
}

TEST(NormalisePath, RootAndEmptyBecomeEmpty) {
  EXPECT_EQ(FsHelpers::normalisePath(""), "");
  EXPECT_EQ(FsHelpers::normalisePath("/"), "");
  EXPECT_EQ(FsHelpers::normalisePath("///"), "");
}

TEST(NormalisePath, ResolvesParentReferences) {
  EXPECT_EQ(FsHelpers::normalisePath("/a/b/../c"), "a/c");
  EXPECT_EQ(FsHelpers::normalisePath("OEBPS/text/../images/cover.jpg"), "OEBPS/images/cover.jpg");
}

TEST(NormalisePath, CannotEscapeRoot) {
  EXPECT_EQ(FsHelpers::normalisePath("/../../etc/passwd"), "etc/passwd");
  EXPECT_EQ(FsHelpers::normalisePath("a/../../.."), "");
  EXPECT_EQ(FsHelpers::normalisePath("/.."), "");
}

TEST(NormalisePath, DropsCurrentDirectoryComponents) {
  // EPUB hrefs are often written as "./chapter.xhtml" relative to the OPF directory.
  EXPECT_EQ(FsHelpers::normalisePath("OEBPS/./chapter1.xhtml"), "OEBPS/chapter1.xhtml");
  EXPECT_EQ(FsHelpers::normalisePath("./a/./b/."), "a/b");
  EXPECT_EQ(FsHelpers::normalisePath("/."), "");
}

TEST(NormalisePath, KeepsDotPrefixedNames) {
  EXPECT_EQ(FsHelpers::normalisePath("/.crosspoint/cache"), ".crosspoint/cache");
  EXPECT_EQ(FsHelpers::normalisePath("/a/...b"), "a/...b");
}

TEST(DecodeUriEscapes, DecodesValidEscapes) {
  EXPECT_EQ(FsHelpers::decodeUriEscapes("My%20Book.epub"), "My Book.epub");
  EXPECT_EQ(FsHelpers::decodeUriEscapes("%2e%2E%2f"), "../");
  EXPECT_EQ(FsHelpers::decodeUriEscapes("caf%C3%A9"), "caf\xC3\xA9");
}

TEST(DecodeUriEscapes, EscapeAtEndOfString) {
  EXPECT_EQ(FsHelpers::decodeUriEscapes("a%41"), "aA");
  EXPECT_EQ(FsHelpers::decodeUriEscapes("%41"), "A");
}

TEST(DecodeUriEscapes, LeavesMalformedEscapesAlone) {
  EXPECT_EQ(FsHelpers::decodeUriEscapes("100%"), "100%");
  EXPECT_EQ(FsHelpers::decodeUriEscapes("a%4"), "a%4");
  EXPECT_EQ(FsHelpers::decodeUriEscapes("%zz"), "%zz");
  EXPECT_EQ(FsHelpers::decodeUriEscapes("+"), "+");
}

TEST(NaturalLess, OrdersNumbersByValue) {
  EXPECT_TRUE(FsHelpers::naturalLess("Chapter 2", "Chapter 10"));
  EXPECT_FALSE(FsHelpers::naturalLess("Chapter 10", "Chapter 2"));
  EXPECT_TRUE(FsHelpers::naturalLess("vol9.epub", "vol10.epub"));
}

TEST(NaturalLess, IsCaseInsensitive) {
  EXPECT_TRUE(FsHelpers::naturalLess("apple", "Banana"));
  EXPECT_TRUE(FsHelpers::naturalLess("Apple", "banana"));
  EXPECT_FALSE(FsHelpers::naturalLess("ABC", "abc"));
  EXPECT_FALSE(FsHelpers::naturalLess("abc", "ABC"));
}

TEST(NaturalLess, IsIrreflexiveAndPrefixFirst) {
  EXPECT_FALSE(FsHelpers::naturalLess("same", "same"));
  EXPECT_FALSE(FsHelpers::naturalLess("", ""));
  EXPECT_TRUE(FsHelpers::naturalLess("book", "book2"));
  EXPECT_FALSE(FsHelpers::naturalLess("book2", "book"));
  EXPECT_TRUE(FsHelpers::naturalLess("", "a"));
}

TEST(NaturalLess, LeadingZerosCompareByValue) {
  EXPECT_TRUE(FsHelpers::naturalLess("01", "2"));
  EXPECT_TRUE(FsHelpers::naturalLess("2", "010"));
  EXPECT_FALSE(FsHelpers::naturalLess("007", "7"));
  EXPECT_FALSE(FsHelpers::naturalLess("7", "007"));
}

TEST(NaturalLess, HandlesNonAsciiBytes) {
  // Must not hit UB in ctype functions with bytes >= 0x80.
  EXPECT_TRUE(FsHelpers::naturalLess("z", "\xC3\xA9"));
  EXPECT_FALSE(FsHelpers::naturalLess("\xC3\xA9", "z"));
}

TEST(SortFileList, DirectoriesFirstThenNaturalOrder) {
  std::vector<std::string> files = {"b10.epub", "zeta/", "B2.epub", "alpha/", "a.txt", "Alpha2/"};
  FsHelpers::sortFileList(files);
  const std::vector<std::string> expected = {"alpha/", "Alpha2/", "zeta/", "a.txt", "B2.epub", "b10.epub"};
  EXPECT_EQ(files, expected);
}

TEST(CheckFileExtension, CaseInsensitiveSuffixMatch) {
  EXPECT_TRUE(FsHelpers::checkFileExtension(std::string_view("Book.EPUB"), ".epub"));
  EXPECT_TRUE(FsHelpers::hasEpubExtension(std::string_view("a.epub")));
  EXPECT_FALSE(FsHelpers::hasEpubExtension(std::string_view("a.epub.bak")));
  EXPECT_FALSE(FsHelpers::hasEpubExtension(std::string_view("epub")));
  EXPECT_FALSE(FsHelpers::checkFileExtension(std::string_view(""), ".txt"));
  EXPECT_TRUE(FsHelpers::hasXtcExtension(std::string_view("x.XTCH")));
  EXPECT_TRUE(FsHelpers::hasJpgExtension(std::string_view("p.jpeg")));
  EXPECT_TRUE(FsHelpers::hasJpgExtension(std::string_view("p.JPG")));
}

TEST(ExtractFolderPath, ReturnsParent) {
  EXPECT_EQ(FsHelpers::extractFolderPath("/books/a.epub"), "/books");
  EXPECT_EQ(FsHelpers::extractFolderPath("/a/b/c"), "/a/b");
  EXPECT_EQ(FsHelpers::extractFolderPath("/a.epub"), "/");
  EXPECT_EQ(FsHelpers::extractFolderPath("a.epub"), "/");
  EXPECT_EQ(FsHelpers::extractFolderPath("/"), "/");
}

TEST(SanitizePathComponent, ReplacesInvalidCharacters) {
  char out[32];
  FsHelpers::sanitizePathComponentForFat32("a/b:c*d?e\"f<g>h|i j\\k", out, sizeof(out));
  EXPECT_STREQ(out, "a-b-c-d-e-f-g-h-i-j-k");

  FsHelpers::sanitizePathComponentForFat32("tab\there\n", out, sizeof(out));
  EXPECT_STREQ(out, "tab-here-");

  FsHelpers::sanitizePathComponentForFat32("caf\xC3\xA9", out, sizeof(out));
  EXPECT_STREQ(out, "caf\xC3\xA9");
}

TEST(SanitizePathComponent, TruncatesToBuffer) {
  char out[4] = {'x', 'x', 'x', 'x'};
  FsHelpers::sanitizePathComponentForFat32("abcdef", out, sizeof(out));
  EXPECT_STREQ(out, "abc");

  char untouched = 'q';
  FsHelpers::sanitizePathComponentForFat32("abc", &untouched, 0);
  EXPECT_EQ(untouched, 'q');
}

using namespace std::string_view_literals;

TEST(ReflowableBookExtension, IncludesTextFormatsAndExcludesImageBooks) {
  for (const auto path : {"/Books/book.epub"sv, "book.TXT"sv, "book.mD"sv}) {
    EXPECT_TRUE(FsHelpers::hasReflowableBookExtension(path));
  }
  for (const auto path : {"book.xtc"sv, "book.XTCH"sv, "book.bmp"sv, "book.epub.bak"sv, ""sv}) {
    EXPECT_FALSE(FsHelpers::hasReflowableBookExtension(path));
  }
}

TEST(IsSafePathComponent, AcceptsNamesWithRepeatedDots) {
  EXPECT_TRUE(FsHelpers::isSafePathComponent("volume..2.epub"sv));
  EXPECT_TRUE(FsHelpers::isSafePathComponent("notes...txt"sv));
  EXPECT_TRUE(FsHelpers::isSafePathComponent(".hidden"sv));
  EXPECT_TRUE(FsHelpers::isSafePathComponent("a.b"sv));
  EXPECT_TRUE(FsHelpers::isSafePathComponent("book.epub"sv));
}

TEST(IsSafePathComponent, RejectsEmptyAndExactDotComponents) {
  EXPECT_FALSE(FsHelpers::isSafePathComponent(""sv));
  EXPECT_FALSE(FsHelpers::isSafePathComponent("."sv));
  EXPECT_FALSE(FsHelpers::isSafePathComponent(".."sv));
}

TEST(IsSafePathComponent, RejectsPathSeparatorsAnywhereInTheComponent) {
  EXPECT_FALSE(FsHelpers::isSafePathComponent("a/b"sv));
  EXPECT_FALSE(FsHelpers::isSafePathComponent("a\\b"sv));
  EXPECT_FALSE(FsHelpers::isSafePathComponent("../x"sv));
  EXPECT_FALSE(FsHelpers::isSafePathComponent("x/.."sv));
}

TEST(NormalisePath, CollapsesParentReferenceWithinPath) {
  EXPECT_EQ(FsHelpers::normalisePath("/Books/../.crosspoint/x"), ".crosspoint/x");
}

TEST(NormalisePath, DropsLeadingParentReferencesPastRoot) { EXPECT_EQ(FsHelpers::normalisePath("/../../etc"), "etc"); }

// Sanitizes into a buffer of `size` bytes (at most 64, the size ScreenshotUtil uses).
std::string sanitize(const char* input, const size_t size = 64) {
  char out[64];
  FsHelpers::sanitizePathComponentForFat32(input, out, size);
  return out;
}

// Book titles from the EPUBs attached to #2103 and #2199.
constexpr char kTitle2103[] = "Богиня глюкозы. Нормализуйте уровень сахара в крови, чтобы изменить свою жизнь";
constexpr char kTitle2199[] = "Вглядываясь в солнце. Жизнь без страха смерти";

TEST(SanitizePathComponentForFat32, KeepsTitleThatFits) {
  EXPECT_EQ(sanitize("Эдем (полный перевод)"), "Эдем-(полный-перевод)");
}

// The readers copy the title into ScreenshotInfo::title (char[64]) with snprintf, which can
// end the copy partway through a Cyrillic letter.
TEST(SanitizePathComponentForFat32, DropsLetterCutOffByCaller) {
  char title[64];
  snprintf(title, sizeof(title), "%s", kTitle2103);
  EXPECT_EQ(sanitize(title), "Богиня-глюкозы.-Нормализуйте-уров");
  snprintf(title, sizeof(title), "%s", kTitle2199);
  EXPECT_EQ(sanitize(title), "Вглядываясь-в-солнце.-Жизнь-без-ст");
}

TEST(SanitizePathComponentForFat32, DoesNotSplitLetterAtBufferLimit) {
  // Each letter of "Жизнь" is 2 bytes. 7 bytes of room holds "Жиз" and half of "н".
  EXPECT_EQ(sanitize("Жизнь", 8), "Жиз");
  EXPECT_EQ(sanitize(kTitle2103), "Богиня-глюкозы.-Нормализуйте-уров");
}

}  // namespace
