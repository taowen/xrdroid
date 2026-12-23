#include "context.h"
#include "engine_internal.h"
#include "framework_bridge.h"
#include "jni_support.h"

#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>

namespace desk::host {

struct LibArtPhdrInfo {
  uintptr_t base = 0;
  const ElfW(Phdr)* phdr = nullptr;
  size_t phnum = 0;
};

int find_libart_phdr(struct dl_phdr_info* info, size_t, void* data) {
  if (info->dlpi_name && strstr(info->dlpi_name, "libart.so")) {
    auto* out = static_cast<LibArtPhdrInfo*>(data);
    out->base = static_cast<uintptr_t>(info->dlpi_addr);
    out->phdr = info->dlpi_phdr;
    out->phnum = info->dlpi_phnum;
    return 1;
  }
  return 0;
}

uintptr_t normalize_dyn_ptr(uintptr_t base, uintptr_t value) {
  return value < base ? base + value : value;
}

bool find_libart_symbol(const char* name, uintptr_t* out) {
  LibArtPhdrInfo info;
  dl_iterate_phdr(find_libart_phdr, &info);
  if (!info.base || !info.phdr)
    return false;
  const ElfW(Dyn)* dyn = nullptr;
  for (size_t i = 0; i < info.phnum; i++) {
    if (info.phdr[i].p_type == PT_DYNAMIC) {
      dyn = reinterpret_cast<const ElfW(Dyn)*>(info.base +
                                               info.phdr[i].p_vaddr);
      break;
    }
  }
  if (!dyn)
    return false;
  const char* strtab = nullptr;
  const ElfW(Sym)* symtab = nullptr;
  const uint32_t* sysv_hash = nullptr;
  const uint32_t* gnu_hash = nullptr;
  for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
    switch (d->d_tag) {
      case DT_STRTAB:
        strtab = reinterpret_cast<const char*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_SYMTAB:
        symtab = reinterpret_cast<const ElfW(Sym)*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_HASH:
        sysv_hash = reinterpret_cast<const uint32_t*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_GNU_HASH:
        gnu_hash = reinterpret_cast<const uint32_t*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      default:
        break;
    }
  }
  if (!strtab || !symtab)
    return false;
  if (sysv_hash) {
    uint32_t nchain = sysv_hash[1];
    for (uint32_t i = 0; i < nchain; i++) {
      const ElfW(Sym)& sym = symtab[i];
      if (sym.st_name && strcmp(strtab + sym.st_name, name) == 0) {
        *out = info.base + sym.st_value;
        return true;
      }
    }
  }
  if (gnu_hash) {
    uint32_t nbuckets = gnu_hash[0];
    uint32_t symoffset = gnu_hash[1];
    uint32_t bloom_size = gnu_hash[2];
    const uint8_t* gnu_bytes = reinterpret_cast<const uint8_t*>(gnu_hash + 4);
    const ElfW(Xword)* bloom =
        reinterpret_cast<const ElfW(Xword)*>(gnu_bytes);
    const uint32_t* buckets =
        reinterpret_cast<const uint32_t*>(bloom + bloom_size);
    const uint32_t* chains = buckets + nbuckets;
    uint32_t hash = 5381;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name);
         *p; ++p) {
      hash = hash * 33 + *p;
    }
    uint32_t bucket = buckets[hash % nbuckets];
    if (bucket >= symoffset) {
      const uint32_t* chain = chains + (bucket - symoffset);
      for (uint32_t idx = bucket;; ++idx, ++chain) {
        if ((*chain | 1u) == (hash | 1u)) {
          const ElfW(Sym)& sym = symtab[idx];
          if (sym.st_name && strcmp(strtab + sym.st_name, name) == 0) {
            *out = info.base + sym.st_value;
            return true;
          }
        }
        if (*chain & 1u)
          break;
      }
    }
  }
  return false;
}

void patch_hidden_api_checks() {
  static bool done = false;
  if (done)
    return;
  done = true;
  static const char* kSymbols[] = {
      "_ZN3art9hiddenapi6detail28ShouldDenyAccessToMemberImplINS_8ArtFieldEEEbPT_NS0_7ApiListENS0_12AccessMethodE",
      "_ZN3art9hiddenapi6detail28ShouldDenyAccessToMemberImplINS_9ArtMethodEEEbPT_NS0_7ApiListENS0_12AccessMethodE"};
  for (const char* name : kSymbols) {
    uintptr_t addr = 0;
    if (!find_libart_symbol(name, &addr)) {
      host_log("hiddenapi patch: symbol missing");
      continue;
    }
    uintptr_t page = addr & ~static_cast<uintptr_t>(0xfff);
    if (mprotect(reinterpret_cast<void*>(page), 0x1000,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
      host_log("hiddenapi patch: mprotect failed errno=%d", errno);
      continue;
    }
    uint32_t* code = reinterpret_cast<uint32_t*>(addr);
    code[0] = 0x52800000u;  // mov w0, #0
    code[1] = 0xd65f03c0u;  // ret
    __builtin___clear_cache(reinterpret_cast<char*>(addr),
                            reinterpret_cast<char*>(addr) + 8);
    mprotect(reinterpret_cast<void*>(page), 0x1000, PROT_READ | PROT_EXEC);
    host_log("hiddenapi patch installed");
  }
}

void ensure_java_debuggable() {
  static bool attempted = false;
  if (attempted)
    return;
  attempted = true;
  uintptr_t instance_addr = 0;
  uintptr_t setter_addr = 0;
  if (!find_libart_symbol("_ZN3art7Runtime9instance_E", &instance_addr) ||
      !find_libart_symbol("_ZN3art7Runtime17SetJavaDebuggableEb",
                          &setter_addr)) {
    host_log("java debuggable: libart symbols not found");
    return;
  }
  void* runtime = *reinterpret_cast<void**>(instance_addr);
  if (!runtime) {
    host_log("java debuggable: runtime null");
    return;
  }
  auto set_java_debuggable =
      reinterpret_cast<void (*)(void*, bool)>(setter_addr);
  set_java_debuggable(runtime, true);
  host_log("java debuggable enabled");
}

}  // namespace desk::host
