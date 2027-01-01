// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/paths.h"

#include <cerrno>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string_view>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace venture::fd_io {

// Matches an exact "/proc/self/fd/<digits>" path created for an already-open
// descriptor (for example, Android SAF ParcelFileDescriptor.detachFd()).
// Using the descriptor directly avoids re-opening the procfs magic symlink,
// which fails under Android 16 / PICO OS 6.4.0 FUSE/DocumentProvider checks.
inline std::optional<int> parse_proc_self_fd(const fs::path &path) {
#ifdef _WIN32
  (void)path;
  return std::nullopt;
#else
  const std::string text = paths::utf8(path);
  constexpr std::string_view kPrefix = "/proc/self/fd/";
  if (!text.starts_with(kPrefix) || text.size() == kPrefix.size()) return std::nullopt;
  std::uint64_t value = 0;
  for (char c : std::string_view(text).substr(kPrefix.size())) {
    if (c < '0' || c > '9') return std::nullopt;
    value = value * 10 + std::uint64_t(c - '0');
    if (value > std::uint64_t(std::numeric_limits<int>::max())) return std::nullopt;
  }
  return static_cast<int>(value);
#endif
}

inline int dup_cloexec(int fd) {
#ifdef _WIN32
  (void)fd;
  return -1;
#else
  int copy = -1;
#ifdef F_DUPFD_CLOEXEC
  copy = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
  if (copy >= 0) return copy;
#endif
  copy = ::dup(fd);
  if (copy >= 0) ::fcntl(copy, F_SETFD, FD_CLOEXEC);
  return copy;
#endif
}

inline std::optional<std::uint64_t> fd_size(int fd) {
#ifdef _WIN32
  (void)fd;
  return std::nullopt;
#else
  struct stat st {};
  if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0)
    return static_cast<std::uint64_t>(st.st_size);
  const off_t cur = ::lseek(fd, 0, SEEK_CUR);
  if (cur < 0) return std::nullopt;
  const off_t end = ::lseek(fd, 0, SEEK_END);
  ::lseek(fd, cur, SEEK_SET);
  if (end < 0) return std::nullopt;
  return static_cast<std::uint64_t>(end);
#endif
}

// Reads up to `n` bytes at `offset` directly from `fd`. Returns the number of
// bytes read (0 at EOF). Retries on EINTR and short reads. For non-seekable
// descriptors at offset 0 (ESPIPE), falls back to read().
inline std::size_t pread_all(int fd, std::uint64_t offset, void *buffer, std::size_t n,
                             int *error_out = nullptr) {
  if (error_out) *error_out = 0;
#ifdef _WIN32
  (void)fd;
  (void)offset;
  (void)buffer;
  (void)n;
  if (error_out) *error_out = ENOSYS;
  return 0;
#else
  auto *dst = static_cast<std::uint8_t *>(buffer);
  std::size_t done = 0;
  bool sequential = false;
  while (done < n) {
    const std::size_t remaining = n - done;
    ssize_t got = -1;
    if (!sequential) {
      got = ::pread(fd, dst + done, remaining, static_cast<off_t>(offset + done));
      if (got < 0 && errno == ESPIPE && offset == 0 && done == 0) {
        sequential = true;
        continue;
      }
    } else {
      got = ::read(fd, dst + done, remaining);
    }
    if (got < 0) {
      if (errno == EINTR) continue;
      if (error_out) *error_out = errno;
      break;
    }
    if (got == 0) break;  // EOF
    done += static_cast<std::size_t>(got);
  }
  return done;
#endif
}

inline std::uint64_t copy_fd_to_path(int fd, const fs::path &dest, std::stop_token stop = {}) {
  std::ofstream out(dest, std::ios::binary | std::ios::trunc);
  if (!out) throw std::runtime_error("Could not write " + paths::utf8(dest.filename()) + ".");
  constexpr std::size_t kBlock = 1 << 20;
  auto buffer = std::make_unique_for_overwrite<std::uint8_t[]>(kBlock);
  std::uint64_t offset = 0;
  for (;;) {
    if (stop.stop_requested()) throw std::runtime_error("Transfer paused.");
    int err = 0;
    const std::size_t n = pread_all(fd, offset, buffer.get(), kBlock, &err);
    if (err != 0) throw std::runtime_error("Could not read the source file (errno " + std::to_string(err) + ").");
    if (n == 0) break;
    out.write(reinterpret_cast<const char *>(buffer.get()), std::streamsize(n));
    if (!out) throw std::runtime_error("Could not write " + paths::utf8(dest.filename()) + ".");
    offset += n;
  }
  out.flush();
  if (!out) throw std::runtime_error("Could not write " + paths::utf8(dest.filename()) + ".");
  return offset;
}

}  // namespace venture::fd_io
