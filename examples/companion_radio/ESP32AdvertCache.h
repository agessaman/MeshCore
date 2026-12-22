#pragma once

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

// SPIFFS presents /bl/<16 hex digits> as a flat namespace. Keep the existing
// files readable across upgrades, but treat them as a disposable cache.
class ESP32AdvertCache {
  const char* _dir;
  size_t _limit = 0;
  size_t _free = 0;  // lower bound: a delete or failed write may free more slots

  struct Entry {
    time_t modified;
    char name[17];
    bool operator<(const Entry& other) const { return modified < other.modified; }
  };
  Entry _victims[22];  // oldest entries of the last scan, deleted one per insertion
  size_t _victimCount = 0, _nextVictim = 0;

  static bool isBlob(const char* name) {
    return strlen(name) == 16 && strspn(name, "0123456789abcdefABCDEF") == 16;
  }

  bool pathFor(const char* name, char (&path)[64]) const {
    int n = snprintf(path, sizeof(path), "%s/%s", _dir, name);
    return n > 0 && (size_t)n < sizeof(path);
  }

  // Count cheaply on boot. Only look up mtimes when eviction is necessary.
  // Close the directory before unlinking files, since SPIFFS GC can move them.
  bool scan(size_t& count, Entry* oldest = nullptr, size_t wanted = 0) const {
    DIR* dir = opendir(_dir);
    if (!dir) return false;
    bool ok = true;
    count = 0;
    for (;;) {
      errno = 0;
      dirent* file = readdir(dir);
      if (!file) {
        ok = errno == 0;
        break;
      }
      if (!isBlob(file->d_name)) continue;
      if (wanted) {
        char path[64];
        struct stat st;
        if (!pathFor(file->d_name, path) || stat(path, &st) != 0) {
          ok = false;
          break;
        }
        Entry* slot = count < wanted ? &oldest[count] : std::max_element(oldest, oldest + wanted);
        if (count < wanted || st.st_mtime < slot->modified) {
          slot->modified = st.st_mtime;
          memcpy(slot->name, file->d_name, sizeof(slot->name));
        }
      }
      ++count;
    }
    return closedir(dir) == 0 && ok;
  }

  bool trim(size_t keep) {
    _free = 0;
    size_t count;
    if (!scan(count)) return false;
    // Bound scratch space on the first boot after an upgrade from a
    // filesystem with hundreds of legacy adverts.
    while (count > keep) {
      Entry oldest[32];
      size_t n = std::min(count - keep, sizeof(oldest) / sizeof(oldest[0]));
      if (!scan(count, oldest, n) || count < keep + n) return false;
      for (size_t i = 0; i < n; ++i) {
        char path[64];
        if (!pathFor(oldest[i].name, path) || unlink(path) != 0) return false;
      }
      count -= n;
    }
    _free = _limit - count;
    return true;
  }

  // Scanning and deleting both stall the mesh loop. Scan once per batch, then
  // delete a single file for each insertion.
  bool evict() {
    for (;;) {
      if (_nextVictim == _victimCount) {
        _nextVictim = _victimCount = 0;
        size_t count, wanted = std::min(1 + _limit / 16, sizeof(_victims) / sizeof(_victims[0]));
        if (!scan(count, _victims, wanted)) return false;
        if (count < _limit) {
          _free = _limit - count;
          return true;
        }
        if (count > _limit) return trim(_limit - 1);
        std::sort(_victims, _victims + wanted);
        _victimCount = wanted;
      }
      const char* name = _victims[_nextVictim++].name;
      if (!name[0]) continue;
      char path[64];
      if (!pathFor(name, path) || (unlink(path) != 0 && errno != ENOENT)) return false;
      _free = 1;
      return true;
    }
  }

  // A rewritten entry is no longer among the oldest.
  void spare(const char* name) {
    for (size_t i = _nextVictim; i < _victimCount; ++i) {
      if (!strcmp(_victims[i].name, name)) _victims[i].name[0] = 0;
    }
  }

public:
  explicit ESP32AdvertCache(const char* dir) : _dir(dir) {}

  // Use reported SPIFFS capacity (after filesystem overhead). A 128 KiB
  // partition reports ~110 KiB. Leave room for contacts and observer prefs.
  bool begin(size_t totalBytes) {
    _nextVictim = _victimCount = 0;
    if (!totalBytes) _limit = 0;
    else if (totalBytes < 256 * 1024) _limit = 20;
    else if (totalBytes < 416 * 1024) _limit = 100;
    else _limit = 350;
    return _limit && trim(_limit);
  }

  bool reserve(const char* name) {
    char path[64];
    struct stat st;
    if (!_limit || !isBlob(name) || !pathFor(name, path)) return false;
    spare(name);
    if (stat(path, &st) == 0) return true;  // refresh in place
    if (errno != ENOENT) return false;
    if (!_free && !evict()) return false;
    --_free;
    return true;
  }
};
