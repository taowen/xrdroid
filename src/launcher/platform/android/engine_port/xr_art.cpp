// SPDX-License-Identifier: GPL-3.0-or-later
#include "xr_art.h"
#include <android/log.h>
#include <elf.h>
#include <link.h>
#include <cstdint>
#include <cstring>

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

}  // namespace

void report_capabilities(const char* stage) noexcept {
  static const Symbols symbols = resolve_symbols();
  __android_log_print(ANDROID_LOG_INFO, "XrGame",
                      "%s ART probe instance=%d debug=%d verification=%d",
                      stage, int(symbols.instance_slot != nullptr),
                      int(symbols.set_debuggable != nullptr),
                      int(symbols.verification_enabled != nullptr));
}
}  // namespace venture::xr_art
