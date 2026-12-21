// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace venture::private_app {
// One registry per process. The coordinator waits for Binder drain
// acknowledgements instead of trying to share memory with workers.
class ServiceManager {
 public:
  using Id = std::int64_t;
  enum class Completion { retain, forget, detach };

  bool reserve_start();
  bool begin_close();
  bool closing() const;
  int pending() const;
  bool complete();

  Id begin_bind(Id existing);
  bool active(Id id) const;
  Completion finish_bind(Id id, bool returned);
  bool release(Id id, bool count_request);
  void collected(Id id);

 private:
  struct Binding {
    int inflight = 0;
    bool registered = false;
    bool released = false;
  };
  mutable std::mutex mutex_;
  std::unordered_map<Id, Binding> bindings_;
  Id next_ = 0;
  bool closing_ = false;
  int pending_ = 0;
};
}
