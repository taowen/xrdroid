// SPDX-License-Identifier: GPL-3.0-or-later
//
// Readable port of the ART runtime interactions from Sanbuff 1.6's rebind
// stage.  The original locates libart.so by walking loaded ELF images and
// reading the dynamic symbol table directly (its symbols are not reachable
// through the app linker namespace), then:
//
//   FUN_00180d50  resolves art::Runtime::instance_ and
//                 art::Runtime::SetJavaDebuggable(bool) and invokes the setter;
//   FUN_0017efec  for noverify resolves art::Runtime::IsVerificationEnabled,
//                 discovers the byte offset of the verification flag from the
//                 first three instructions of that function, clears the flag
//                 and keeps it cleared only if the function now returns false;
//   FUN_0017eab4  the rebind stage: SetJavaDebuggable(false) first, the
//                 noverify pass next, then the target lib directory appended
//                 to LD_LIBRARY_PATH, and finally an optional
//                 debug.vdesk.preload library dlopen'd from inside it.
#include "xr_art.h"

#include "common/log.h"
#include "common/platform/android/jni.h"

#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/system_properties.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace venture::xr_art {
namespace {

#if defined(__ANDROID__) || defined(__linux__)
constexpr bool kHasElfImages = true;
#else
constexpr bool kHasElfImages = false;
#endif

struct ArtImage {
  uintptr_t base = 0;
  const ElfW(Phdr)* phdr = nullptr;
  size_t phnum = 0;
  bool found = false;
};

int find_art_image(dl_phdr_info* info, size_t, void* data) {
  if (!info || !info->dlpi_name) return 0;
  const char* leaf = std::strrchr(info->dlpi_name, '/');
  leaf = leaf ? leaf + 1 : info->dlpi_name;
  if (std::strncmp(leaf, "libart.so", 9) != 0) return 0;
  auto* image = static_cast<ArtImage*>(data);
  image->base = static_cast<uintptr_t>(info->dlpi_addr);
  image->phdr = info->dlpi_phdr;
  image->phnum = info->dlpi_phnum;
  image->found = true;
  return 1;
}

// Dynamic tags on disc/RAM can hold either a virtual address or a link-time
// offset; normalize both against the mapped image base.
uintptr_t normalize_dynamic(uintptr_t base, uintptr_t value) {
  return value < base ? base + value : value;
}

uint32_t gnu_hash_name(const char* name) {
  uint32_t hash = 5381;
  for (const auto* p = reinterpret_cast<const unsigned char*>(name); *p; ++p)
    hash = hash * 33 + *p;
  return hash;
}

// Look up an exported symbol in the loaded libart.so image.  The original
// engine bypasses dlsym because the app's linker namespace does not expose
// libart's symbols; parsing the in-memory dynamic table is equivalent and
// works on Android's stripped system libraries.
void* find_art_symbol(const char* name) {
  if (!kHasElfImages || !name) return nullptr;
  ArtImage image;
  dl_iterate_phdr(find_art_image, &image);
  if (!image.found || !image.phdr) return nullptr;

  const ElfW(Dyn)* dynamic = nullptr;
  for (size_t i = 0; i < image.phnum; ++i) {
    if (image.phdr[i].p_type == PT_DYNAMIC) {
      dynamic = reinterpret_cast<const ElfW(Dyn)*>(image.base + image.phdr[i].p_vaddr);
      break;
    }
  }
  if (!dynamic) return nullptr;

  const char* strtab = nullptr;
  const ElfW(Sym)* symtab = nullptr;
  const uint32_t* sysv_hash = nullptr;
  const uint32_t* gnu_hash = nullptr;
  for (const ElfW(Dyn)* entry = dynamic; entry->d_tag != DT_NULL; ++entry) {
    switch (entry->d_tag) {
      case DT_STRTAB:
        strtab = reinterpret_cast<const char*>(
            normalize_dynamic(image.base, entry->d_un.d_ptr));
        break;
      case DT_SYMTAB:
        symtab = reinterpret_cast<const ElfW(Sym)*>(
            normalize_dynamic(image.base, entry->d_un.d_ptr));
        break;
      case DT_HASH:
        sysv_hash = reinterpret_cast<const uint32_t*>(
            normalize_dynamic(image.base, entry->d_un.d_ptr));
        break;
      case DT_GNU_HASH:
        gnu_hash = reinterpret_cast<const uint32_t*>(
            normalize_dynamic(image.base, entry->d_un.d_ptr));
        break;
      default:
        break;
    }
  }
  if (!strtab || !symtab) return nullptr;

  // GNU hash is the format Android's linker emits; fall back to SysV hash
  // for completeness.
  if (gnu_hash) {
    const uint32_t nbuckets = gnu_hash[0];
    const uint32_t symoffset = gnu_hash[1];
    const uint32_t bloom_size = gnu_hash[2];
    const uint8_t* bloom_bytes = reinterpret_cast<const uint8_t*>(gnu_hash + 4);
    const ElfW(Xword)* bloom = reinterpret_cast<const ElfW(Xword)*>(bloom_bytes);
    const uint32_t* buckets = reinterpret_cast<const uint32_t*>(bloom + bloom_size);
    const uint32_t* chains = buckets + nbuckets;
    const uint32_t hash = gnu_hash_name(name);
    if (nbuckets != 0) {
      const uint32_t bucket = buckets[hash % nbuckets];
      if (bucket >= symoffset) {
        const uint32_t* chain = chains + (bucket - symoffset);
        for (uint32_t index = bucket;; ++index, ++chain) {
          if ((*chain | 1u) == (hash | 1u)) {
            const ElfW(Sym)& symbol = symtab[index];
            if (symbol.st_name && std::strcmp(strtab + symbol.st_name, name) == 0)
              return reinterpret_cast<void*>(image.base + symbol.st_value);
          }
          if (*chain & 1u) break;
        }
      }
    }
  }
  if (sysv_hash) {
    const uint32_t count = sysv_hash[1];
    for (uint32_t i = 0; i < count; ++i) {
      const ElfW(Sym)& symbol = symtab[i];
      if (symbol.st_name && std::strcmp(strtab + symbol.st_name, name) == 0)
        return reinterpret_cast<void*>(image.base + symbol.st_value);
    }
  }
  return nullptr;
}

constexpr const char* kRuntimeInstance = "_ZN3art7Runtime9instance_E";
constexpr const char* kSetJavaDebuggable = "_ZN3art7Runtime17SetJavaDebuggableEb";
constexpr const char* kIsVerificationEnabled = "_ZNK3art7Runtime21IsVerificationEnabledEv";

struct Symbols {
  void* instance_slot = nullptr;     // Runtime* Runtime::instance_
  void* set_debuggable = nullptr;    // void Runtime::SetJavaDebuggable(bool)
  void* verification_enabled = nullptr; // bool Runtime::IsVerificationEnabled() const
};

Symbols resolve_symbols() {
  Symbols symbols;
  symbols.instance_slot = find_art_symbol(kRuntimeInstance);
  symbols.set_debuggable = find_art_symbol(kSetJavaDebuggable);
  symbols.verification_enabled = find_art_symbol(kIsVerificationEnabled);
  return symbols;
}

bool read_property_enabled(const char* name) {
  char value[PROP_VALUE_MAX] = {};
  return __system_property_get(name, value) > 0 && value[0] == '1';
}

bool noverify_requested() {
  // Project-specific property first, then the original engine's property.
  return read_property_enabled("debug.venture.noverify") ||
         read_property_enabled("debug.vdesk.noverify");
}

// FUN_00180d50: SetJavaDebuggable(false) on the current ART runtime.
bool apply_java_debuggable(const Symbols& symbols) {
  if (!symbols.instance_slot || !symbols.set_debuggable) {
    log::info("xrdroid", "ART rebind: java-debuggable symbols unavailable");
    return false;
  }
  void* runtime = *reinterpret_cast<void* const volatile*>(symbols.instance_slot);
  if (!runtime) {
    log::info("xrdroid", "ART rebind: Runtime::instance_ is null");
    return false;
  }
  using SetJavaDebuggable = void (*)(void*, bool);
  auto setter = reinterpret_cast<SetJavaDebuggable>(symbols.set_debuggable);
  setter(runtime, false);
  log::info("xrdroid", "ART rebind: SetJavaDebuggable(false) applied");
  return true;
}

// Decode the byte offset of the verification flag from the prologue of
// Runtime::IsVerificationEnabled().  The function loads the flag into w0:
//   LDRB  W0, [X0, #imm12]      0x39400000 mask 0xffc00000
//   LDURB W0, [X0, #simm9]      0x38400000 mask 0xffe00c00
// The original scans only the first 32 instructions and accepts offsets in
// (0xff, 0x2000], which keeps the patch inside the Runtime object.
int discover_verification_offset(const void* function) {
  if (!function) return -1;
  const auto* instructions = reinterpret_cast<const uint32_t*>(function);
  for (int i = 0; i < 0x20; ++i) {
    uint32_t word = 0;
    std::memcpy(&word, instructions + i, sizeof(word));
    const uint32_t base = (word >> 5) & 0x1f; // Rn field
    if (base != 0) continue;                   // only loads from x0 (this) matter
    if ((word & 0xffc00000u) == 0x39400000u) {
      const int offset = static_cast<int>((word >> 10) & 0xfffu);
      return offset > 0xff && offset < 0x2001 ? offset : -1;
    }
    if ((word & 0xffe00c00u) == 0x38400000u) {
      uint32_t offset = (word >> 12) & 0x1ffu;
      if (offset & 0x100u) offset |= 0xfffffe00u; // sign-extend simm9
      const int signed_offset = static_cast<int>(offset);
      return signed_offset > 0xff && signed_offset < 0x2001 ? signed_offset : -1;
    }
  }
  return -1;
}

// FUN_0017efec: clear the verification flag if verification is currently on.
// Returns 2 when already disabled, 1 when this call cleared it, 3 when the
// symbols are unavailable, 4 when the flag could not be located or cleared.
int disable_verification(const Symbols& symbols) {
  if (!symbols.instance_slot || !symbols.verification_enabled) return 3;
  void* runtime = *reinterpret_cast<void* const volatile*>(symbols.instance_slot);
  if (!runtime) return 3;
  using IsVerificationEnabled = bool (*)(const void*);
  auto enabled = reinterpret_cast<IsVerificationEnabled>(symbols.verification_enabled);
  if (!enabled(runtime)) return 2;
  const int offset = discover_verification_offset(symbols.verification_enabled);
  if (offset < 0) return 4;
  auto* flag = static_cast<volatile uint8_t*>(runtime) + offset;
  const uint8_t saved = *flag;
  *flag = 0;
  if (!enabled(runtime)) return 1;
  *flag = saved;
  return 4;
}

// Status of the LD_LIBRARY_PATH update.  Retries are idempotent: a directory
// already present is not appended twice.
enum class PathUpdate { skipped = 0, appended = 1, already_present = 2, failed = 3 };

PathUpdate append_library_path(const std::string& directory) {
  if (directory.empty()) return PathUpdate::skipped;
  const char* current = std::getenv("LD_LIBRARY_PATH");
  std::string combined;
  if (current && current[0] != '\0') {
    // Check for an existing exact component before adding a duplicate when a
    // previous partial attempt already updated the environment.
    const char* begin = current;
    for (const char* p = current;; ++p) {
      if (*p == ':' || *p == '\0') {
        if (static_cast<size_t>(p - begin) == directory.size() &&
            std::memcmp(begin, directory.data(), directory.size()) == 0)
          return PathUpdate::already_present;
        if (*p == '\0') break;
        begin = p + 1;
      }
    }
    combined.reserve(std::strlen(current) + 1 + directory.size());
    combined.append(current);
    combined.push_back(':');
    combined.append(directory);
  } else {
    combined = directory;
  }
  if (setenv("LD_LIBRARY_PATH", combined.c_str(), 1) != 0) {
    const int error = errno;
    log::warn("xrdroid", "ART rebind: LD_LIBRARY_PATH update failed: {}", std::strerror(error));
    return PathUpdate::failed;
  }
  return PathUpdate::appended;
}

// FUN_0017eab4 tail: debug.vdesk.preload names a library inside the target
// lib directory loaded with RTLD_NOW right after the rebind stage.
// Returns 0 when not requested, 1 when loaded, 2 when dlopen failed.
int load_preload_library(const std::string& directory) {
  if (directory.empty()) return 0;
  char name[PROP_VALUE_MAX] = {};
  if (__system_property_get("debug.vdesk.preload", name) <= 0 || name[0] == '\0') return 0;
  const std::string path = directory + "/" + name;
  if (dlopen(path.c_str(), RTLD_NOW) == nullptr) return 2;
  log::info("xrdroid", "ART rebind: preloaded {}", path);
  return 1;
}

}  // namespace

std::string prepare_runtime(const std::string& library_directory) {
  static std::mutex mutex;
  static bool terminal = false;
  static std::string status;
  std::lock_guard lock(mutex);
  if (terminal) return status;

  const Symbols symbols = resolve_symbols();
  const bool debug_symbols = symbols.instance_slot && symbols.set_debuggable;
  const bool request_noverify = noverify_requested();
  const bool verify_symbols = symbols.instance_slot && symbols.verification_enabled;

  // FUN_0017eab4 order: debuggable flag, verification flag, library search
  // path, optional preload.
  const bool debuggable = debug_symbols && apply_java_debuggable(symbols);
  int verification = 0;  // 0 not requested, 1 patched, 2 already off, 3 unavailable, 4 failed
  if (request_noverify) verification = disable_verification(symbols);
  const PathUpdate path = append_library_path(library_directory);
  const int preload = load_preload_library(library_directory);

  const bool noverify_ok = !request_noverify || verification == 1 || verification == 2;
  const bool path_ok = path != PathUpdate::failed;
  const bool symbols_missing = !debug_symbols || (request_noverify && !verify_symbols);
  const char* state;
  if (symbols_missing) {
    // Symbols cannot appear later: libart is already loaded in this process.
    // Still report partial when another requested step failed.
    state = (!path_ok || preload == 2) ? "partial" : "unavailable";
  } else if (!debuggable || !noverify_ok || !path_ok || preload == 2) {
    state = "partial";
  } else {
    state = "ok";
  }
  static const char* const kVerifyStates[] = {"not_requested", "patched", "already_disabled",
                                              "unavailable", "failed"};
  static const char* const kPreloadStates[] = {"not_requested", "loaded", "failed"};
  static const char* const kPathStates[] = {"not_requested", "appended", "already_present", "failed"};
  char buffer[320];
  std::snprintf(buffer, sizeof(buffer),
                "%s debuggable=%d noverify=%s preload=%s library_path=%s", state,
                debuggable ? 1 : 0, kVerifyStates[verification], kPreloadStates[preload],
                kPathStates[static_cast<int>(path)]);
  status = buffer;
  // ok and unavailable are terminal for this process; partial keeps the
  // resolved steps in place and retries the failed ones on the next call.
  terminal = std::strcmp(state, "ok") == 0 || std::strcmp(state, "unavailable") == 0;
  return status;
}

}  // namespace venture::xr_art

extern "C" JNIEXPORT jstring JNICALL Java_com_xrdroid_venture_XrRuntime_prepareArtNative(
    JNIEnv* env, jclass, jstring libraries) {
  std::string status;
  try {
    const auto directory = venture::android::utf8(env, libraries);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      status = "failed: invalid library directory";
    } else {
      status = venture::xr_art::prepare_runtime(directory);
    }
  } catch (const std::exception& e) {
    status = std::string("failed: ") + e.what();
  }
  if (status.rfind("ok ", 0) == 0)
    venture::log::info("xrdroid", "ART rebind {}", status);
  else
    venture::log::warn("xrdroid", "ART rebind {}", status);
  return venture::android::java_string(env, status);
}
