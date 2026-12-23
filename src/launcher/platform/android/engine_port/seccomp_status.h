#pragma once

namespace desk {
// Installer returns zero on completion, a positive conflicting TID or a
// negative error. Layer counts are progress, never installer return codes.
struct SeccompStatus {
  int result;
  int layers;
  int local_layers;
  bool armed;

  bool complete() const { return result == 0 && armed; }
  int conflict_tid() const { return result > 0 ? result : 0; }
  const char* state() const {
    if (complete()) return "complete";
    return layers ? "partial" : "failed";
  }
  const char* scope() const {
    if (!layers) return "none";
    return local_layers ? "thread-fallback" : "tsync";
  }
};
}  // namespace desk
