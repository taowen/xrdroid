// Guest path prefixes for external files/cache must not fold into each other.
#include "xr_guest_paths.h"

#include <doctest/doctest.h>

namespace {
std::string rewrite(const std::vector<venture::xr_guest_paths::Mapping>& mappings,
                    const std::string& path) {
  for (const auto& m : mappings) {
    if (path.size() < m.from.size() || path.compare(0, m.from.size(), m.from) != 0)
      continue;
    if (path.size() != m.from.size() && path[m.from.size()] != '/')
      continue;
    return m.to + path.substr(m.from.size());
  }
  return path;
}
}  // namespace

TEST_CASE("external files and cache map to their own Java roots") {
  const auto m = venture::xr_guest_paths::build_mappings(
      "com.example.game", "/data/user/0/host/virtual/default/com.example.game", "",
      "/storage/emulated/0/Android/data/host/virtual/default/com.example.game/files",
      "/storage/emulated/0/Android/data/host/virtual/default/com.example.game/cache",
      "/data/user/0/host/files/xrdroid/com.example.game/obb");
  CHECK(rewrite(m, "/storage/emulated/0/Android/data/com.example.game/files/a") ==
        "/storage/emulated/0/Android/data/host/virtual/default/com.example.game/files/a");
  CHECK(rewrite(m, "/storage/emulated/0/Android/data/com.example.game/cache/b") ==
        "/storage/emulated/0/Android/data/host/virtual/default/com.example.game/cache/b");
  CHECK(rewrite(m, "/sdcard/Android/data/com.example.game/files/a") ==
        "/storage/emulated/0/Android/data/host/virtual/default/com.example.game/files/a");
  CHECK(rewrite(m, "/sdcard/Android/data/com.example.game/cache/b") ==
        "/storage/emulated/0/Android/data/host/virtual/default/com.example.game/cache/b");
  CHECK(rewrite(m, "/storage/emulated/0/Android/data/com.example.game/other") ==
        "/storage/emulated/0/Android/data/host/virtual/default/com.example.game/files/other");
  CHECK(rewrite(m, "/data/data/com.example.game/files/x") ==
        "/data/user/0/host/virtual/default/com.example.game/files/x");
  CHECK(rewrite(m, "/storage/emulated/0/Android/obb/com.example.game/main.obb") ==
        "/data/user/0/host/files/xrdroid/com.example.game/obb/main.obb");
  CHECK(rewrite(m, "/storage/emulated/0/Android/data/com.example.game2/files/a") ==
        "/storage/emulated/0/Android/data/com.example.game2/files/a");
}
