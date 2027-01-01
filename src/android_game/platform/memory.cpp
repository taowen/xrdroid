// SPDX-License-Identifier: GPL-3.0-or-later
// platform::read_memory for the Platform loader inside a game: the guest
// seccomp filter denies process_vm_readv, so copy through a thread-local
// non-blocking pipe instead. The kernel returns EFAULT on unmapped addresses
// without raising SIGSEGV.
#include <cerrno>
#include <cstddef>
#include <fcntl.h>
#include <unistd.h>

#include "platform/memory.h"

namespace venture::platform {
namespace {

struct ThreadPipe {
  int fd[2] = {-1, -1};

  ThreadPipe() {
    if (pipe2(fd, O_CLOEXEC | O_NONBLOCK) != 0) {
      fd[0] = -1;
      fd[1] = -1;
    }
  }

  ~ThreadPipe() {
    if (fd[0] >= 0) close(fd[0]);
    if (fd[1] >= 0) close(fd[1]);
  }

  bool valid() const { return fd[0] >= 0 && fd[1] >= 0; }

  void drain(std::size_t count) const {
    unsigned char sink[256];
    while (count > 0) {
      const std::size_t want = count < sizeof(sink) ? count : sizeof(sink);
      const ssize_t n = read(fd[0], sink, want);
      if (n > 0) {
        count -= static_cast<std::size_t>(n);
      } else if (n == -1 && errno == EINTR) {
        continue;
      } else {
        break;
      }
    }
  }
};

}  // namespace

bool read_memory(GuestAddr address, void* out, std::size_t size) {
  if (size == 0) return true;
  if (!address || !out || address + size < address) return false;
  thread_local ThreadPipe pipe;
  if (!pipe.valid()) return false;

  const auto* src = static_cast<const unsigned char*>(g2h(address));
  auto* dst = static_cast<unsigned char*>(out);
  std::size_t done = 0;
  while (done < size) {
    const std::size_t remaining = size - done;
    const std::size_t step = remaining < 4096 ? remaining : 4096;
    std::size_t wrote = 0;
    while (wrote < step) {
      const ssize_t n = write(pipe.fd[1], src + done + wrote, step - wrote);
      if (n > 0) {
        wrote += static_cast<std::size_t>(n);
      } else if (n == -1 && errno == EINTR) {
        continue;
      } else {
        pipe.drain(wrote);
        return false;
      }
    }
    std::size_t got = 0;
    while (got < step) {
      const ssize_t n = read(pipe.fd[0], dst + done + got, step - got);
      if (n > 0) {
        got += static_cast<std::size_t>(n);
      } else if (n == -1 && errno == EINTR) {
        continue;
      } else {
        pipe.drain(step - got);
        return false;
      }
    }
    done += step;
  }
  return true;
}
}  // namespace venture::platform
