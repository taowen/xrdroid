// SPDX-License-Identifier: GPL-3.0-or-later
// Loaded library path aliases (libnative 0x23bfd8 / 0x23c1b4 / 0x23c044).
//
// Guest processes see the sanitized resource paths for their code, while the
// dynamic linker still reports the private extraction directory. Rewrite the
// loaded object names in place to the installed APK / system library layout
// before any guest code can inspect /proc/self/maps.

#include "engine_internal.h"

#include <android/log.h>
#include <cstdio>
#include <cstring>

namespace desk {
namespace {

// 0x23c6fc: verify the mapping containing `addr` is writable before patching.
bool mapping_is_writable(const void* addr) {
  const uintptr_t target = reinterpret_cast<uintptr_t>(addr);
  FILE* fp = fopen("/proc/self/maps", "re");
  if (!fp) return false;
  char line[512];
  bool writable = false;
  while (fgets(line, sizeof(line), fp)) {
    unsigned long long start = 0, end = 0;
    char perms[8] = {};
    if (sscanf(line, "%llx-%llx %7s", &start, &end, perms) != 3) continue;
    if (target >= start && target < end) {
      writable = perms[1] == 'w';
      break;
    }
  }
  fclose(fp);
  return writable;
}

// 0x23c43c: 1 = host package resource (system library layout),
// 2 = package / extraction resource (installed APK layout).
int classify_library_path(const char* path) {
  if (!path || !*path) return 0;
  if (g_target_package[0] && strstr(path, g_target_package)) return 2;
  if (strstr(path, "/files/target_apk/")) return 2;
  if (g_host_package[0] && strstr(path, g_host_package)) return 1;
  if (strstr(path, "/com.xrdroid.venture")) return 1;
  return 0;
}

// 0x23c5b8: basename of a library path.
const char* library_basename(const char* path) {
  const char* slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

// 0x23c618: installed package name used by the /data/app/<pkg>-1 alias.
void installed_target_package(char* out, size_t size) {
  out[0] = '\0';
  if (g_target_package[0]) snprintf(out, size, "%s", g_target_package);
}

// 0x23c044: rewrite one loaded object name in place when the replacement fits.
void rewrite_loaded_name(char* path, int kind) {
  if (!path || !*path || !strstr(path, ".so")) return;
  if (kind == 0) return;
  char target[256] = {};
  char replacement[512] = {};
  if (kind == 1) {
    snprintf(replacement, sizeof(replacement), "/system/lib64/%s",
             library_basename(path));
  } else {
    installed_target_package(target, sizeof(target));
    if (!target[0]) return;
    snprintf(replacement, sizeof(replacement), "/data/app/%s-1/lib/%s", target,
             library_basename(path));
  }
  const size_t old_len = strlen(path);
  const size_t new_len = strlen(replacement);
  if (new_len > old_len) return;
  if (!mapping_is_writable(path)) return;
  memcpy(path, replacement, new_len + 1);
}

int rewrite_phdr(struct dl_phdr_info* info, size_t, void*) {
  if (!info || !info->dlpi_name || !*info->dlpi_name) return 0;
  if (!strstr(info->dlpi_name, ".so")) return 0;
  // 0x23c1d4 only rewrites host package resources during the phdr walk.
  if (classify_library_path(info->dlpi_name) == 1)
    rewrite_loaded_name(const_cast<char*>(info->dlpi_name), 1);
  return 0;
}

}  // namespace

// 0x23bfd8 (dladdr on the engine library) + 0x23c1b4 (dl_iterate_phdr).
void alias_loaded_libraries() {
  Dl_info info{};
  if (dladdr(reinterpret_cast<void*>(&alias_loaded_libraries), &info) && info.dli_fname) {
    char* name = const_cast<char*>(info.dli_fname);
    const int kind = classify_library_path(name);
    if (kind != 0 && strstr(name, ".so")) rewrite_loaded_name(name, kind);
  }
  dl_iterate_phdr(rewrite_phdr, nullptr);
}

}  // namespace desk
