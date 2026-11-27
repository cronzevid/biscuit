#pragma once

#include <cstdio>
#include <cstring>

namespace VersionUtils {

struct Version {
  int major = 0;
  int minor = 0;
  int patch = 0;
};

// Parses "1.2.3", "v1.2.3", "1.2.3-rc+abc", "1.2.3-branch-sha". Returns false when the string
// does not start with three numeric segments (optionally prefixed by 'v' or 'V').
inline bool parse(const char* text, Version& out) {
  if (!text) return false;
  if (*text == 'v' || *text == 'V') text++;
  Version v;
  int consumed = 0;
  if (sscanf(text, "%d.%d.%d%n", &v.major, &v.minor, &v.patch, &consumed) != 3 || consumed == 0) return false;
  if (v.major < 0 || v.minor < 0 || v.patch < 0) return false;
  out = v;
  return true;
}

// True when `latest` (a release tag such as "v0.2.0") should be offered over `current`
// (the running firmware's version string).
//  - an unparseable `latest` is never newer (previously the comparison ran on uninitialised ints);
//  - an unparseable `current` (e.g. a local dev build) is treated as older than any release;
//  - on equal numbers, a running "-rc" build is considered older than the final release.
inline bool isNewer(const char* latest, const char* current) {
  Version l;
  if (!parse(latest, l)) return false;
  Version c;
  if (!parse(current, c)) return true;

  if (l.major != c.major) return l.major > c.major;
  if (l.minor != c.minor) return l.minor > c.minor;
  if (l.patch != c.patch) return l.patch > c.patch;
  return current && strstr(current, "-rc") != nullptr && strstr(latest, "-rc") == nullptr;
}

}  // namespace VersionUtils
