#pragma once
// Firmware version comparison for the update check. Plain C++ (no Arduino), unit-tested in
// test/test_version.
//
// Versions come from `git describe --tags` (tools/version.py, leading "v" dropped) or a release tag:
//   "1.2.3"              a release
//   "1.2.3-4-gabc1234"   4 commits after the 1.2.3 tag (a dev build ahead of 1.2.3)
//   "1.2.3-dirty"        1.2.3 with uncommitted changes
//   "1.3.0-rc1", "0.0.0-dev"  pre-releases: older than the release with the same number
//   "abc1234"            no tag in the repo: can't be compared
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace Version {

struct Parsed {
  bool ok = false;     // starts with "major.minor"
  long part[3] = {0, 0, 0};
  bool pre = false;    // pre-release suffix (-rc1, -dev, ...)
};

inline bool isHex(const char* s, const char* end) {
  if (s >= end) return false;
  for (; s < end; ++s)
    if (!isxdigit((unsigned char)*s)) return false;
  return true;
}

inline Parsed parse(const char* s) {
  Parsed v;
  if (!s) return v;
  if (*s == 'v' || *s == 'V') ++s;
  if (!isdigit((unsigned char)*s)) return v;
  for (int i = 0; i < 3; ++i) {
    char* end;
    v.part[i] = strtol(s, &end, 10);
    s = end;
    // at least "major.minor": a bare number is no version, and a hash such as "7b7554e" starts like one
    if (i == 0 && (*s != '.' || !isdigit((unsigned char)s[1]))) return v;
    if (i < 2) {
      if (*s != '.' || !isdigit((unsigned char)s[1])) break;
      ++s;
    }
  }
  v.ok = true;
  if (*s != '-') return v;  // end of string, or "+build" metadata: a release
  const char* suf = s + 1;
  if (strcmp(suf, "dirty") == 0) return v;
  // git describe: "<n>-g<hash>" with an optional "-dirty"
  const char* p = suf;
  if (isdigit((unsigned char)*p)) {
    while (isdigit((unsigned char)*p)) ++p;
    if (p[0] == '-' && p[1] == 'g') {
      const char* h = p + 2;
      const char* hend = strchr(h, '-');
      if (!hend) hend = h + strlen(h);
      if (isHex(h, hend) && (*hend == 0 || strcmp(hend, "-dirty") == 0)) return v;  // ahead of the tag
    }
  }
  v.pre = true;
  return v;
}

// -1, 0 or 1. Both must parse (check ok first).
inline int compare(const Parsed& a, const Parsed& b) {
  for (int i = 0; i < 3; ++i)
    if (a.part[i] != b.part[i]) return a.part[i] < b.part[i] ? -1 : 1;
  if (a.pre != b.pre) return a.pre ? -1 : 1;
  return 0;
}

// True if `remote` (a release tag) is newer than the running `local` version. False when either
// can't be parsed, so an untagged dev build never offers an update.
inline bool isNewer(const char* remote, const char* local) {
  Parsed r = parse(remote), l = parse(local);
  if (!r.ok || !l.ok) return false;
  return compare(r, l) > 0;
}

}  // namespace Version
