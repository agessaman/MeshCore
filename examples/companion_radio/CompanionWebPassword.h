#pragma once

#include "CompanionWebAuth.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

// SPIFFS.exists() also returns false on open errors. Only ENOENT permits provisioning.
class CompanionWebPassword {
public:
  enum class Load { Ready, Missing, Error };

  CompanionWebPassword(const char* path, const char* temp, const char* backup)
      : _path(path), _temp(temp), _backup(backup) {}

  const char* value() const { return _value; }
  bool announce() const { return _announce; }

  template <class FS>
  static bool clearOtherFiles(FS& fs) {
    auto root = fs.open("/");
    if (!root || !root.isDirectory()) return false;
    for (auto path = root.getNextFileName(); path.length(); path = root.getNextFileName()) {
      if (path != "/web_auth" && path != "/web_auth.bak" && !fs.remove(path.c_str())) return false;
    }
    return true;
  }

  Load load() {
    clear();
    Load result = readFile(_path);
    if (result == Load::Missing) {
      result = readFile(_backup);
      if (result == Load::Ready && rename(_backup, _path) != 0) {
        clear();
        return Load::Error;
      }
    }
    return result;
  }

  bool save(const char* password, bool announce) {
    bool ok = replace(password, announce);
    if (!ok) clear();
    return ok;
  }

private:
  const char *_path, *_temp, *_backup;
  char _value[CompanionWebAuth::MaxPassword + 1] = {};
  bool _announce = false;

  void clear() {
    memset(_value, 0, sizeof(_value));
    _announce = false;
  }

  Load readFile(const char* path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return errno == ENOENT ? Load::Missing : Load::Error;
    uint8_t bytes[sizeof(_value) + 1];
    ssize_t n = read(fd, bytes, sizeof(bytes));
    if (close(fd) || n < 9 || n > (ssize_t)sizeof(_value) || memchr(bytes + 1, 0, n - 1) ||
        bytes[0] > 2 || (bytes[0] == 2 && n != 13)) return Load::Error;
    // Legacy flags 0 and 1 could both describe a user-set password.
    _announce = bytes[0] == 2;
    memcpy(_value, bytes + 1, n - 1);
    return Load::Ready;
  }

  bool replace(const char* password, bool announce) {
    size_t len = strlen(password);
    if (len < 8 || len > CompanionWebAuth::MaxPassword || (announce && len != 12)) return false;
    int fd = open(_temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    uint8_t flag = announce ? 2 : 1;
    bool written = write(fd, &flag, 1) == 1 && write(fd, password, len) == (ssize_t)len;
    if (close(fd) || !written) return false;
    CompanionWebPassword check(_path, _temp, _backup);
    if (check.readFile(_temp) != Load::Ready || check.announce() != announce ||
        strcmp(check.value(), password)) return false;

    int current = open(_path, O_RDONLY);
    bool replacing = current >= 0;
    if (replacing) {
      if (close(current) || (unlink(_backup) && errno != ENOENT) || rename(_path, _backup)) return false;
    } else if (errno != ENOENT) {
      return false;
    }
    if (rename(_temp, _path)) {
      if (replacing) rename(_backup, _path);
      return false;
    }
    clear();
    if (readFile(_path) != Load::Ready || _announce != announce || strcmp(_value, check.value())) {
      if (replacing && !unlink(_path)) rename(_backup, _path);
      return false;
    }
    return !replacing || unlink(_backup) == 0;
  }
};
