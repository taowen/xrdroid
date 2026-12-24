// SPDX-License-Identifier: GPL-3.0-or-later
//
// Readable port of libnative 0x17e238: prepare the virtual data/external
// directory tree for the target package before any guest code can run.
//
// The original derives its paths from Context.getDataDir() and the target
// package, creates the internal tree recursively with mode 0700 and the
// external tree with 0755, removes stale per-process marker files and writes
// the current package name into the process marker.  XRDroid keeps its guest
// data under <hostData>/virtual/<profile>/<package> and its external data
// under <externalRoot>/virtual/<profile>/<package>, matching the original
// 0x17e238 path layout.
#include "xr_guest_dirs.h"

#include "common/log.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace venture::xr_guest_dirs {
namespace {

constexpr mode_t kPrivateDir = 0700;  // 0x1c0 in the original
constexpr mode_t kPublicDir = 0755;   // 0x1ed in the original

void ensure_dir(const std::string& path, mode_t mode) {
  if (path.empty()) return;
  if (mkdir(path.c_str(), mode) == 0) return;
  const int mkdir_error = errno;
  if (mkdir_error == EEXIST) {
    // The directory already exists.  Do not let a failing stat() (for
    // example a process whose /storage/emulated ancestor is a bind mount
    // hidden from stat) overwrite errno and turn EEXIST into a bogus error.
    struct stat info {};
    if (stat(path.c_str(), &info) == 0 && !S_ISDIR(info.st_mode))
      throw std::runtime_error("Guest layout: not a directory: " + path);
    return;
  }
  throw std::runtime_error("Guest layout: cannot create " + path + ": " +
                           std::strerror(mkdir_error));
}

// Create every parent component as well (the original walks the buffer and
// calls mkdir at each '/').  Existing ancestors keep their mode.
void ensure_tree(const std::string& path, mode_t mode) {
  if (path.empty() || path[0] != '/')
    throw std::runtime_error("Guest layout: path must be absolute: " + path);
  for (size_t slash = path.find('/', 1); slash != std::string::npos;
       slash = path.find('/', slash + 1)) {
    if (slash == 0) continue;
    ensure_dir(path.substr(0, slash), mode);
  }
  ensure_dir(path, mode);
}

void prepare_internal_root(const std::string& root) {
  if (root.empty()) return;
  ensure_tree(root, kPrivateDir);
  static const char* const kSubdirs[] = {"cache", "files", "code_cache", "no_backup"};
  for (const char* name : kSubdirs)
    ensure_dir(root + "/" + name, kPrivateDir);
}

bool live_process(int pid) {
  if (pid <= 0) return false;
  if (pid == static_cast<int>(getpid())) return true;
  errno = 0;
  return kill(pid, 0) == 0 || errno == EPERM;
}

// 0x2368b4: remove stale per-process marker files (entries are named after
// the PID that owned them).  Only numeric names are considered.
void remove_stale_markers(const std::string& directory) {
  DIR* dir = opendir(directory.c_str());
  if (!dir) return;
  while (dirent* entry = readdir(dir)) {
    const char* name = entry->d_name;
    if (name[0] == '.') continue;
    char* end = nullptr;
    errno = 0;
    const long pid = std::strtol(name, &end, 10);
    if (errno != 0 || !end || *end != '\0' || pid <= 0) continue;
    if (live_process(static_cast<int>(pid))) continue;
    const std::string path = directory + "/" + name;
    unlink(path.c_str());
  }
  closedir(dir);
}

// 0x356ff8/f_tmp_f and 0x3570f8/.cmdline in the original.  The package marker
// is still written so native components can correlate the guest root.  Open,
// write and close failures are errors: reporting the layout ready while the
// marker is missing would leave native components with a stale identity.
void prepare_marker(const std::string& root, const std::string& package) {
  const std::string temp = root + "/f_tmp_f";
  ensure_dir(temp, kPrivateDir);
  remove_stale_markers(temp);
  const std::string marker = temp + "/.cmdline";
  errno = 0;
  FILE* file = std::fopen(marker.c_str(), "w");
  if (!file) {
    const int error = errno;
    throw std::runtime_error("Guest layout: cannot open marker " + marker + ": " +
                             std::strerror(error));
  }
  errno = 0;
  const bool wrote = std::fwrite(package.data(), 1, package.size(), file) == package.size();
  const int write_error = wrote ? 0 : (errno ? errno : EIO);
  errno = 0;
  const bool closed = std::fclose(file) == 0;
  const int close_error = closed ? 0 : (errno ? errno : EIO);
  if (!wrote || !closed) {
    const int error = write_error ? write_error : close_error;
    throw std::runtime_error("Guest layout: cannot write marker " + marker + ": " +
                             std::strerror(error));
  }
}

}  // namespace

void prepare(const Layout& layout) {
  if (layout.package.empty())
    throw std::runtime_error("Guest layout: empty package name");
  prepare_internal_root(layout.data_root);
  prepare_marker(layout.data_root, layout.package);
  if (!layout.device_root.empty() && layout.device_root != layout.data_root)
    prepare_internal_root(layout.device_root);
  if (!layout.external_files_root.empty())
    ensure_tree(layout.external_files_root, kPublicDir);
  if (!layout.external_cache_root.empty())
    ensure_tree(layout.external_cache_root, kPublicDir);
  if (!layout.obb_root.empty())
    ensure_dir(layout.obb_root, kPrivateDir);
  log::info("xrdroid", "Guest layout ready: package={} root={} marker=ok", layout.package,
            layout.data_root);
}

}  // namespace venture::xr_guest_dirs
