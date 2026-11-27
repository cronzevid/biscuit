#include "SdFileBrowserActivity.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BookCacheUtils.h"
#include "util/TextWrap.h"

namespace {
constexpr unsigned long LONG_PRESS_MS = 1000;
constexpr size_t MAX_VIEW_BYTES = 16384;
constexpr size_t MAX_HEADER_BYTES = 30;

// Keep the tail of a path so the deepest directory stays visible, cutting on a UTF-8 boundary.
std::string leftTruncate(const std::string& s, const size_t maxBytes) {
  if (s.size() <= maxBytes) return s;
  size_t start = s.size() - (maxBytes - 3);
  while (start < s.size() && (static_cast<unsigned char>(s[start]) & 0xC0) == 0x80) start++;
  return "..." + s.substr(start);
}
}  // namespace

void SdFileBrowserActivity::onEnter() {
  Activity::onEnter();
  state = BROWSING;
  currentPath = "/";
  ignoreNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  loadDirectory();
  requestUpdate();
}

void SdFileBrowserActivity::onExit() {
  // ActivityManager already holds the RenderLock here (it is not recursive).
  entries.clear();
  viewLines.clear();
  Activity::onExit();
}

std::string SdFileBrowserActivity::entryPath(const FileEntry& e) const {
  return currentPath == "/" ? "/" + e.name : currentPath + "/" + e.name;
}

void SdFileBrowserActivity::loadDirectory(const std::string& selectName) {
  std::vector<FileEntry> loaded;
  bool truncated = false;

  HalFile dir = Storage.open(currentPath.c_str());
  if (dir && dir.isDirectory()) {
    char nameBuf[256];
    for (HalFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      if (loaded.size() >= MAX_ENTRIES) {
        truncated = true;
        entry.close();
        break;
      }
      entry.getName(nameBuf, sizeof(nameBuf));
      const std::string name = nameBuf;
      const bool hidden = !name.empty() && name[0] == '.' && !SETTINGS.showHiddenFiles;
      if (name.empty() || hidden || name == "." || name == ".." || name == "System Volume Information") {
        entry.close();
        continue;
      }
      FileEntry fe;
      fe.name = name;
      fe.isDir = entry.isDirectory();
      fe.size = fe.isDir ? 0 : static_cast<uint32_t>(entry.size());
      loaded.push_back(std::move(fe));
      entry.close();
    }
  }
  if (dir) dir.close();

  // Directories first, then files; natural order inside each group.
  std::sort(loaded.begin(), loaded.end(), [](const FileEntry& a, const FileEntry& b) {
    if (a.isDir != b.isDir) return a.isDir;
    return FsHelpers::naturalLess(a.name, b.name);
  });
  if (currentPath != "/") {
    loaded.insert(loaded.begin(), FileEntry{"..", true, 0});
  }

  int newIndex = 0;
  if (!selectName.empty()) {
    for (size_t i = 0; i < loaded.size(); i++) {
      if (loaded[i].name == selectName) {
        newIndex = static_cast<int>(i);
        break;
      }
    }
  }

  RenderLock lock;
  entries = std::move(loaded);
  entriesTruncated = truncated;
  selectorIndex = newIndex;
}

void SdFileBrowserActivity::navigateInto(const int index) {
  if (entries[index].name == "..") {
    navigateUp();
    return;
  }
  currentPath = entryPath(entries[index]);
  statusMessage.clear();
  loadDirectory();
  requestUpdate();
}

void SdFileBrowserActivity::navigateUp() {
  if (currentPath == "/") {
    finish();
    return;
  }
  // Reselect the directory we came from.
  const std::string previousDir = currentPath.substr(currentPath.rfind('/') + 1);
  currentPath = FsHelpers::extractFolderPath(currentPath);
  statusMessage.clear();
  loadDirectory(previousDir);
  requestUpdate();
}

int SdFileBrowserActivity::viewerVisibleLines() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int lineH = std::max(1, renderer.getLineHeight(UI_10_FONT_ID));
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight =
      renderer.getScreenHeight() - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing;
  return std::max(1, contentHeight / lineH);
}

void SdFileBrowserActivity::viewFile(const int index) {
  const FileEntry e = entries[index];
  const std::string fullPath = entryPath(e);

  HalFile file = Storage.open(fullPath.c_str());
  if (!file) {
    RenderLock lock;
    statusMessage = "Cannot open file";
    requestUpdate();
    return;
  }

  std::string content;
  content.reserve(std::min<size_t>(MAX_VIEW_BYTES, e.size));
  char buffer[512];
  while (content.size() < MAX_VIEW_BYTES) {
    const size_t toRead = std::min(sizeof(buffer), MAX_VIEW_BYTES - content.size());
    const int bytesRead = file.read(buffer, toRead);
    if (bytesRead <= 0) break;
    content.append(buffer, static_cast<size_t>(bytesRead));
  }
  file.close();

  // Binary files: show up to the first NUL, like a C string would.
  const size_t nul = content.find('\0');
  if (nul != std::string::npos) content.resize(nul);

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int maxWidth = renderer.getScreenWidth() - 2 * metrics.contentSidePadding;

  RenderLock lock;
  viewLines = TextWrap::wrap(content, maxWidth,
                             [this](const std::string& s) { return renderer.getTextWidth(UI_10_FONT_ID, s.c_str()); });
  if (e.size > MAX_VIEW_BYTES) {
    viewLines.emplace_back("");
    viewLines.emplace_back("[Truncated at 16KB]");
  }
  if (viewLines.empty()) viewLines.emplace_back("(empty file)");
  viewTitle = e.name + "  " + formatSize(e.size);
  viewScrollOffset = 0;
  statusMessage.clear();
  state = VIEWING_FILE;
  requestUpdate();
}

void SdFileBrowserActivity::showFileInfo() {
  RenderLock lock;
  state = FILE_INFO;
  requestUpdate();
}

void SdFileBrowserActivity::deleteFile() {
  const std::string path = deleteTargetPath;
  // Drop any reader cache for this book before the file disappears (same as the library browser).
  clearBookCache(path);
  const bool ok = Storage.remove(path.c_str());
  if (!ok) {
    LOG_ERR("SdFileBrowser", "Failed to delete %s", path.c_str());
  }

  // Keep the cursor on the neighbour of the deleted entry.
  std::string neighbour;
  for (size_t i = 0; i < entries.size(); i++) {
    if (entries[i].name != deleteTargetName) continue;
    if (i + 1 < entries.size()) {
      neighbour = entries[i + 1].name;
    } else if (i > 0) {
      neighbour = entries[i - 1].name;
    }
    break;
  }
  loadDirectory(ok ? neighbour : deleteTargetName);

  RenderLock lock;
  statusMessage = ok ? "Deleted " + deleteTargetName : "Delete failed";
  state = BROWSING;
  // The dialog acted on the Confirm press; its release must not open the next entry.
  ignoreNextConfirmRelease = true;
  requestUpdate();
}

std::string SdFileBrowserActivity::formatSize(const uint32_t bytes) {
  if (bytes < 1024) return std::to_string(bytes) + " B";
  if (bytes < 1024 * 1024) return std::to_string(bytes / 1024) + " KB";
  return std::to_string(bytes / (1024 * 1024)) + " MB";
}

bool SdFileBrowserActivity::isTextFile(const std::string& name) {
  static const char* const textExts[] = {
      ".txt", ".csv", ".json", ".html", ".htm", ".md",  ".log", ".xml", ".ini", ".cfg",
      ".yml", ".yaml", ".toml", ".conf", ".sh", ".bat", ".py",  ".js",  ".css",
  };
  for (const char* ext : textExts) {
    if (FsHelpers::checkFileExtension(name, ext)) return true;
  }
  return false;
}

void SdFileBrowserActivity::loop() {
  if (state == BROWSING) {
    const int count = static_cast<int>(entries.size());

    buttonNavigator.onNext([this, count] {
      if (count > 0) {
        selectorIndex = ButtonNavigator::nextIndex(selectorIndex, count);
        requestUpdate();
      }
    });

    buttonNavigator.onPrevious([this, count] {
      if (count > 0) {
        selectorIndex = ButtonNavigator::previousIndex(selectorIndex, count);
        requestUpdate();
      }
    });

    // Side Up/Down are NavPrevious/NavNext here (they also map to PageBack/PageForward), so
    // file actions live on Confirm: short press opens, long press asks to delete.
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      if (ignoreNextConfirmRelease) {
        ignoreNextConfirmRelease = false;
        return;
      }
      if (selectorIndex >= count) return;
      const FileEntry e = entries[selectorIndex];
      const bool longPress = mappedInput.getHeldTime() >= LONG_PRESS_MS;

      if (longPress) {
        if (e.name != ".." && !e.isDir) {
          RenderLock lock;
          deleteTargetName = e.name;
          deleteTargetPath = entryPath(e);
          state = CONFIRM_DELETE;
          requestUpdate();
        }
      } else if (e.isDir) {
        navigateInto(selectorIndex);
      } else if (isTextFile(e.name)) {
        viewFile(selectorIndex);
      } else {
        showFileInfo();
      }
      return;
    }

    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      navigateUp();  // finishes at the root
    }
    return;
  }

  if (state == VIEWING_FILE) {
    const int visibleLines = viewerVisibleLines();
    const int totalLines = static_cast<int>(viewLines.size());

    buttonNavigator.onNext([this, visibleLines, totalLines] {
      if (viewScrollOffset + visibleLines < totalLines) {
        viewScrollOffset += visibleLines;
        requestUpdate();
      }
    });

    buttonNavigator.onPrevious([this, visibleLines] {
      if (viewScrollOffset > 0) {
        viewScrollOffset = std::max(0, viewScrollOffset - visibleLines);
        requestUpdate();
      }
    });

    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      RenderLock lock;
      state = BROWSING;
      viewLines.clear();
      viewLines.shrink_to_fit();
      requestUpdate();
    }
    return;
  }

  if (state == FILE_INFO) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      RenderLock lock;
      state = BROWSING;
      requestUpdate();
    }
    return;
  }

  if (state == CONFIRM_DELETE) {
    // The long press that opened this dialog ends with a Confirm release: ignore releases of
    // presses that started before the dialog, act on a fresh press only.
    if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      deleteFile();
      return;
    }
    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      RenderLock lock;
      state = BROWSING;
      requestUpdate();
    }
    return;
  }
}

void SdFileBrowserActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const Rect headerRect{0, metrics.topPadding, pageWidth, metrics.headerHeight};
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight = pageHeight - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing;

  if (state == BROWSING) {
    const std::string headerTitle = leftTruncate(currentPath, MAX_HEADER_BYTES);
    std::string subtitle = statusMessage;
    if (subtitle.empty()) subtitle = entriesTruncated ? "First 200 entries" : "Hold Open: delete";
    GUI.drawHeader(renderer, headerRect, headerTitle.c_str(), subtitle.c_str());

    if (entries.empty()) {
      renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2, "Empty directory");
    } else {
      GUI.drawList(
          renderer, Rect{0, contentTop, pageWidth, contentHeight}, static_cast<int>(entries.size()), selectorIndex,
          [this](int index) -> std::string {
            const auto& e = entries[index];
            return e.isDir ? (e.name + "/") : e.name;
          },
          [this](int index) -> std::string {
            const auto& e = entries[index];
            if (e.name == "..") return "Parent directory";
            return e.isDir ? "<DIR>" : formatSize(e.size);
          });
    }

    const auto labels = mappedInput.mapLabels("Back", entries.empty() ? "" : "Open", "^", "v");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

    renderer.displayBuffer();
    return;
  }

  if (state == VIEWING_FILE) {
    GUI.drawHeader(renderer, headerRect, "File Viewer", viewTitle.c_str());

    const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
    const int visibleLines = viewerVisibleLines();
    const int totalLines = static_cast<int>(viewLines.size());

    int y = contentTop;
    for (int i = viewScrollOffset; i < viewScrollOffset + visibleLines && i < totalLines; i++) {
      renderer.drawText(UI_10_FONT_ID, metrics.contentSidePadding, y, viewLines[i].c_str());
      y += lineH;
    }

    const int totalPages = std::max(1, (totalLines + visibleLines - 1) / visibleLines);
    const int currentPage = viewScrollOffset / visibleLines + 1;
    char pageInfo[32];
    snprintf(pageInfo, sizeof(pageInfo), "%d/%d", currentPage, totalPages);
    const int pageInfoWidth = renderer.getTextWidth(SMALL_FONT_ID, pageInfo);
    renderer.drawText(SMALL_FONT_ID, pageWidth - pageInfoWidth - metrics.contentSidePadding,
                      pageHeight - metrics.buttonHintsHeight - 20, pageInfo);

    const auto labels = mappedInput.mapLabels("Back", "", "PgUp", "PgDn");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

    renderer.displayBuffer();
    return;
  }

  if (state == FILE_INFO) {
    GUI.drawHeader(renderer, headerRect, "File Info");

    const int leftPad = metrics.contentSidePadding;
    const int maxWidth = pageWidth - 2 * leftPad;
    int y = contentTop + 20;
    const int lineH = 45;

    if (selectorIndex < static_cast<int>(entries.size())) {
      const auto& e = entries[selectorIndex];
      const std::string fullPath = entryPath(e);

      renderer.drawText(SMALL_FONT_ID, leftPad, y, "Name", true, EpdFontFamily::BOLD);
      y += 22;
      renderer.drawText(UI_10_FONT_ID, leftPad, y, renderer.truncatedText(UI_10_FONT_ID, e.name.c_str(), maxWidth).c_str());
      y += lineH;

      renderer.drawText(SMALL_FONT_ID, leftPad, y, "Path", true, EpdFontFamily::BOLD);
      y += 22;
      renderer.drawText(UI_10_FONT_ID, leftPad, y, renderer.truncatedText(UI_10_FONT_ID, fullPath.c_str(), maxWidth).c_str());
      y += lineH;

      renderer.drawText(SMALL_FONT_ID, leftPad, y, "Type", true, EpdFontFamily::BOLD);
      y += 22;
      renderer.drawText(UI_10_FONT_ID, leftPad, y, e.isDir ? "Directory" : "File");
      y += lineH;

      if (!e.isDir) {
        renderer.drawText(SMALL_FONT_ID, leftPad, y, "Size", true, EpdFontFamily::BOLD);
        y += 22;
        renderer.drawText(UI_10_FONT_ID, leftPad, y, formatSize(e.size).c_str());
      }
    }

    const auto labels = mappedInput.mapLabels("Back", "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    renderer.displayBuffer();
    return;
  }

  if (state == CONFIRM_DELETE) {
    GUI.drawHeader(renderer, headerRect, "Confirm Delete");

    int y = pageHeight / 2 - 30;
    const int maxWidth = pageWidth - 2 * metrics.contentSidePadding;
    const std::string msg = "Delete \"" + deleteTargetName + "\"?";
    renderer.drawCenteredText(UI_12_FONT_ID, y,
                              renderer.truncatedText(UI_12_FONT_ID, msg.c_str(), maxWidth, EpdFontFamily::BOLD).c_str(),
                              true, EpdFontFamily::BOLD);
    y += 40;
    renderer.drawCenteredText(UI_10_FONT_ID, y,
                              renderer.truncatedText(UI_10_FONT_ID, deleteTargetPath.c_str(), maxWidth).c_str());

    const auto labels = mappedInput.mapLabels("Cancel", "Delete", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    renderer.displayBuffer();
    return;
  }
}
