#pragma once
#include <string>
#include <vector>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

class SdFileBrowserActivity final : public Activity {
 public:
  explicit SdFileBrowserActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("SdFileBrowser", renderer, mappedInput) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  enum State { BROWSING, VIEWING_FILE, CONFIRM_DELETE, FILE_INFO };

  struct FileEntry {
    std::string name;
    bool isDir;
    uint32_t size;
  };

  static constexpr size_t MAX_ENTRIES = 200;

  // All members below are read by render() on the render task; loop() mutates them
  // only while holding a RenderLock.
  State state = BROWSING;
  std::string currentPath;
  std::vector<FileEntry> entries;
  bool entriesTruncated = false;
  ButtonNavigator buttonNavigator;
  int selectorIndex = 0;

  // Viewer: content is wrapped once when the file is opened, not on every render.
  std::vector<std::string> viewLines;
  std::string viewTitle;
  int viewScrollOffset = 0;

  std::string deleteTargetPath;
  std::string deleteTargetName;
  std::string statusMessage;

  // Confirm was held when the activity opened (launched from a menu): ignore its release.
  bool ignoreNextConfirmRelease = false;

  void loadDirectory(const std::string& selectName = "");
  void navigateInto(int index);
  void navigateUp();
  void viewFile(int index);
  void showFileInfo();
  void deleteFile();
  std::string entryPath(const FileEntry& e) const;
  int viewerVisibleLines() const;

  static std::string formatSize(uint32_t bytes);
  static bool isTextFile(const std::string& name);
};
