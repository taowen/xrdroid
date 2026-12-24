// Inline hooks for the profile chain (Sanbuff 1.6 libnative 0x18858, 0x199254,
// 0x1998c8 and the shared inline patch helper 0x18cd6c).
//
// Part of the engine runtime; module layout documented in engine_internal.h.
//
// All hooks are gated by debug.vdesk.fp_inline == "1" (0x1942fc).  When the
// gate is off this file does nothing, matching the original.

#include "engine_internal.h"

#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <sys/mman.h>
#include <unistd.h>

namespace desk {

namespace {

// ---------------------------------------------------------------------------
// Minimal ARM64 inline hook (the original uses a custom trampoline engine at
// 0x18cd6c that runs a callback with a saved register frame).  Here a normal
// replacement function receives the original call through the trampoline and
// runs the relocation for the first four instructions.
// ---------------------------------------------------------------------------
constexpr int kPatchInstructions = 4;
constexpr size_t kPatchBytes = kPatchInstructions * 4;

struct HookRecord {
  void* target;
  void* trampoline;
};

HookRecord g_hooks[16] = {};
int g_hook_count = 0;
std::mutex g_hook_mutex;

bool is_pc_relative(uint32_t insn) {
  if ((insn & 0x7c000000u) == 0x14000000u) return true;  // B / BL
  if ((insn & 0xff000010u) == 0x54000000u) return true;  // B.cond
  if ((insn & 0x7e000000u) == 0x34000000u) return true;  // CBZ / CBNZ
  if ((insn & 0x7e000000u) == 0x36000000u) return true;  // TBZ / TBNZ
  if ((insn & 0x1f000000u) == 0x10000000u) return true;  // ADR / ADRP
  if ((insn & 0x3b000000u) == 0x18000000u) return true;  // LDR literal
  return false;
}

int64_t sign_extend(uint64_t value, int bits) {
  const uint64_t shift = 64 - bits;
  return static_cast<int64_t>(value << shift) >> shift;
}

// Relocate one PC-relative instruction from old_pc to new_pc.  Returns false
// when the instruction form is not supported or the new offset overflows.
bool relocate_instruction(uint32_t insn, uintptr_t old_pc, uintptr_t new_pc,
                          uint32_t* out) {
  if ((insn & 0x7c000000u) == 0x14000000u) {  // B / BL
    const int64_t offset = sign_extend(insn & 0x03ffffffu, 26) << 2;
    const int64_t target = static_cast<int64_t>(old_pc) + offset;
    const int64_t delta = target - static_cast<int64_t>(new_pc);
    if (delta < -(1LL << 27) || delta >= (1LL << 27))
      return false;
    *out = (insn & 0xfc000000u) |
           (static_cast<uint32_t>(delta >> 2) & 0x03ffffffu);
    return true;
  }
  if ((insn & 0xff000010u) == 0x54000000u) {  // B.cond
    const int64_t offset = sign_extend((insn >> 5) & 0x7ffffu, 19) << 2;
    const int64_t target = static_cast<int64_t>(old_pc) + offset;
    const int64_t delta = target - static_cast<int64_t>(new_pc);
    if (delta < -(1LL << 20) || delta >= (1LL << 20))
      return false;
    *out = (insn & ~0x00ffffe0u) |
           ((static_cast<uint32_t>(delta >> 2) & 0x7ffffu) << 5);
    return true;
  }
  if ((insn & 0x7e000000u) == 0x34000000u) {  // CBZ / CBNZ
    const int64_t offset = sign_extend((insn >> 5) & 0x7ffffu, 19) << 2;
    const int64_t target = static_cast<int64_t>(old_pc) + offset;
    const int64_t delta = target - static_cast<int64_t>(new_pc);
    if (delta < -(1LL << 20) || delta >= (1LL << 20))
      return false;
    *out = (insn & ~0x00ffffe0u) |
           ((static_cast<uint32_t>(delta >> 2) & 0x7ffffu) << 5);
    return true;
  }
  if ((insn & 0x7e000000u) == 0x36000000u) {  // TBZ / TBNZ
    const int64_t offset = sign_extend((insn >> 5) & 0x3fffu, 14) << 2;
    const int64_t target = static_cast<int64_t>(old_pc) + offset;
    const int64_t delta = target - static_cast<int64_t>(new_pc);
    if (delta < -(1LL << 15) || delta >= (1LL << 15))
      return false;
    *out = (insn & ~0x0007ffe0u) |
           ((static_cast<uint32_t>(delta >> 2) & 0x3fffu) << 5);
    return true;
  }
  if ((insn & 0x1f000000u) == 0x10000000u) {  // ADR / ADRP
    const uint32_t immlo = (insn >> 29) & 3u;
    const uint32_t immhi = (insn >> 5) & 0x7ffffu;
    const int64_t imm = sign_extend((static_cast<uint64_t>(immhi) << 2) | immlo, 21);
    const uint32_t rd = insn & 0x1fu;
    if (insn & 0x80000000u) {  // ADRP
      const int64_t target_page = (static_cast<int64_t>(old_pc) & ~0xfffLL) + (imm << 12);
      const int64_t new_imm =
          (target_page - (static_cast<int64_t>(new_pc) & ~0xfffLL)) >> 12;
      if (new_imm < -(1LL << 20) || new_imm >= (1LL << 20))
        return false;
      const uint32_t hi = (static_cast<uint32_t>(new_imm) >> 2) & 0x7ffffu;
      const uint32_t lo = static_cast<uint32_t>(new_imm) & 3u;
      *out = 0x90000000u | (lo << 29) | (hi << 5) | rd;
      return true;
    }
    const int64_t target = static_cast<int64_t>(old_pc) + imm;
    const int64_t new_imm = target - static_cast<int64_t>(new_pc);
    if (new_imm < -(1LL << 20) || new_imm >= (1LL << 20))
      return false;
    const uint32_t hi = (static_cast<uint32_t>(new_imm) >> 2) & 0x7ffffu;
    const uint32_t lo = static_cast<uint32_t>(new_imm) & 3u;
    *out = 0x10000000u | (lo << 29) | (hi << 5) | rd;
    return true;
  }
  return false;
}

bool make_page_writable(void* address, size_t size, int* saved_prot, void** page,
                        size_t* page_size) {
  const size_t commit = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  const size_t pagesz = commit > 0 ? commit : 4096;
  const uintptr_t begin = reinterpret_cast<uintptr_t>(address) & ~(pagesz - 1);
  const uintptr_t end =
      (reinterpret_cast<uintptr_t>(address) + size + pagesz - 1) & ~(pagesz - 1);
  *page = reinterpret_cast<void*>(begin);
  *page_size = end - begin;
  *saved_prot = PROT_READ | PROT_EXEC;
  return mprotect(*page, *page_size, PROT_READ | PROT_WRITE | PROT_EXEC) == 0;
}

// Patch `target` to jump to `replace`.  Returns the executable trampoline
// (which runs the relocated original prologue and resumes at target+16).
bool inline_hook(void* target, void* replace, void** trampoline_out) {
  if (!target || !replace || !trampoline_out)
    return false;
  std::lock_guard lock(g_hook_mutex);
  for (int i = 0; i < g_hook_count; ++i) {
    if (g_hooks[i].target == target) {
      *trampoline_out = g_hooks[i].trampoline;
      return false;  // already hooked by us; keep the first replacement
    }
  }
  if (g_hook_count >= static_cast<int>(sizeof(g_hooks) / sizeof(g_hooks[0])))
    return false;
  uint32_t prologue[kPatchInstructions] = {};
  memcpy(prologue, target, sizeof(prologue));
  const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  const size_t tramp_size = page > 0 ? page : 4096;
  void* mem = mmap(nullptr, tramp_size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem == MAP_FAILED)
    return false;
  uint32_t* code = static_cast<uint32_t*>(mem);
  const uintptr_t old_pc = reinterpret_cast<uintptr_t>(target);
  const uintptr_t new_pc = reinterpret_cast<uintptr_t>(mem);
  for (int i = 0; i < kPatchInstructions; ++i) {
    const uintptr_t instr_old_pc = old_pc + static_cast<uintptr_t>(i) * 4;
    const uintptr_t instr_new_pc = new_pc + static_cast<uintptr_t>(i) * 4;
    uint32_t relocated = 0;
    if (is_pc_relative(prologue[i])) {
      if (!relocate_instruction(prologue[i], instr_old_pc, instr_new_pc,
                                &relocated)) {
        munmap(mem, tramp_size);
        return false;
      }
    } else {
      relocated = prologue[i];
    }
    code[i] = relocated;
  }
  // ldr x17, #8 ; br x17 ; .quad target + 16
  code[kPatchInstructions] = 0x58000051u;
  code[kPatchInstructions + 1] = 0xd61f0220u;
  const uintptr_t resume = old_pc + kPatchBytes;
  memcpy(&code[kPatchInstructions + 2], &resume, sizeof(resume));
  __builtin___clear_cache(reinterpret_cast<char*>(mem),
                          reinterpret_cast<char*>(mem) + tramp_size);
  if (mprotect(mem, tramp_size, PROT_READ | PROT_EXEC) != 0) {
    munmap(mem, tramp_size);
    return false;
  }
  // Patch the target entry: ldr x16, #8 ; br x16 ; .quad replace
  int saved_prot = 0;
  void* page_addr = nullptr;
  size_t page_size = 0;
  if (!make_page_writable(target, kPatchBytes, &saved_prot, &page_addr,
                          &page_size)) {
    munmap(mem, tramp_size);
    return false;
  }
  uint32_t patch[kPatchInstructions] = {};
  patch[0] = 0x58000050u;
  patch[1] = 0xd61f0200u;
  const uintptr_t replacement = reinterpret_cast<uintptr_t>(replace);
  memcpy(&patch[2], &replacement, sizeof(replacement));
  memcpy(target, patch, sizeof(patch));
  __builtin___clear_cache(static_cast<char*>(target),
                          static_cast<char*>(target) + kPatchBytes);
  mprotect(page_addr, page_size, saved_prot);
  g_hooks[g_hook_count].target = target;
  g_hooks[g_hook_count].trampoline = mem;
  g_hook_count += 1;
  *trampoline_out = mem;
  return true;
}

// ---------------------------------------------------------------------------
// GLES hooks (0x198858 / 0x1989b4 / 0x198c30)
// ---------------------------------------------------------------------------
char g_gpu_vendor[0x60] = {};
char g_gpu_renderer[0x60] = {};
const char* (*g_gl_get_string_orig)(unsigned int) = nullptr;
bool g_gl_v2_hooked = false;
bool g_gl_mali_hooked = false;

const char* hook_gl_get_string(unsigned int name) {
  if (name == 0x1f00 && g_gpu_vendor[0])
    return g_gpu_vendor;
  if (name == 0x1f01 && g_gpu_renderer[0])
    return g_gpu_renderer;
  return g_gl_get_string_orig ? g_gl_get_string_orig(name) : nullptr;
}

void hook_gl_library(void* handle, const char* library, bool* installed) {
  if (!handle || !library || *installed)
    return;
  if (strcmp(library, "libGLESv2.so") != 0 &&
      strcmp(library, "libGLES_mali.so") != 0)
    return;
  void* symbol = dlsym(handle, "glGetString");
  if (!symbol)
    return;
  void* trampoline = nullptr;
  if (!inline_hook(symbol, reinterpret_cast<void*>(&hook_gl_get_string),
                   &trampoline))
    return;
  *installed = true;
  if (!g_gl_get_string_orig)
    g_gl_get_string_orig = reinterpret_cast<const char* (*)(unsigned int)>(trampoline);
}

// ---------------------------------------------------------------------------
// sysconf hook (0x199254 / 0x19938c)
// ---------------------------------------------------------------------------
int g_hook_cores = 0;
int g_hook_memory_mb = 0;
long g_hook_pagesize = 0;
long (*g_sysconf_orig)(int) = nullptr;
bool g_sysconf_hooked = false;

long hook_sysconf(int name) {
  if ((name == 0x60 || name == 0x61) && g_hook_cores > 0)
    return g_hook_cores;
  if (name == 0x62 && g_hook_memory_mb > 0) {
    const long pagesize = g_hook_pagesize > 0 ? g_hook_pagesize : 4096;
    return (static_cast<long>(g_hook_memory_mb) << 20) / pagesize;
  }
  return g_sysconf_orig ? g_sysconf_orig(name) : sysconf(name);
}

// ---------------------------------------------------------------------------
// statfs hooks (0x1998c8 / 0x199b8c..0x199f48)
// ---------------------------------------------------------------------------
long g_storage_total_mb = 0;
long g_storage_free_mb = 0;
bool g_statfs_hooked = false;

void patch_statfs(void* buffer) {
  char* bytes = static_cast<char*>(buffer);
  const long block_size = *reinterpret_cast<long*>(bytes + 8);
  if (block_size <= 0)
    return;
  if (g_storage_total_mb > 0)
    *reinterpret_cast<unsigned long*>(bytes + 0x10) =
        (static_cast<unsigned long>(g_storage_total_mb) << 20) /
        static_cast<unsigned long>(block_size);
  if (g_storage_free_mb > 0) {
    const unsigned long free_blocks =
        (static_cast<unsigned long>(g_storage_free_mb) << 20) /
        static_cast<unsigned long>(block_size);
    *reinterpret_cast<unsigned long*>(bytes + 0x18) = free_blocks;
    *reinterpret_cast<unsigned long*>(bytes + 0x20) = free_blocks;
  }
}

void patch_statvfs(void* buffer) {
  unsigned long* words = static_cast<unsigned long*>(buffer);
  const unsigned long block_size = words[1] ? words[1] : words[0];
  if (!block_size)
    return;
  if (g_storage_total_mb > 0)
    words[2] = (static_cast<unsigned long>(g_storage_total_mb) << 20) / block_size;
  if (g_storage_free_mb > 0) {
    const unsigned long free_blocks =
        (static_cast<unsigned long>(g_storage_free_mb) << 20) / block_size;
    words[3] = free_blocks;
    words[4] = free_blocks;
  }
}

int (*g_statfs_orig)(const char*, void*) = nullptr;
int (*g_statvfs_orig)(const char*, void*) = nullptr;
int (*g_fstatfs_orig)(int, void*) = nullptr;
int (*g_fstatvfs_orig)(int, void*) = nullptr;

bool fd_under_data(int fd) {
  char link[64] = {};
  char path[256] = {};
  snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
  ssize_t n = readlink(link, path, sizeof(path) - 1);
  if (n <= 0)
    return false;
  path[n] = '\0';
  return strncmp(path, "/data/", 6) == 0;
}

int hook_statfs(const char* path, void* buffer) {
  const int result = g_statfs_orig ? g_statfs_orig(path, buffer) : -1;
  if (result == 0 && path && strncmp(path, "/data/", 6) == 0)
    patch_statfs(buffer);
  return result;
}

int hook_statvfs(const char* path, void* buffer) {
  const int result = g_statvfs_orig ? g_statvfs_orig(path, buffer) : -1;
  if (result == 0 && path && strncmp(path, "/data/", 6) == 0)
    patch_statvfs(buffer);
  return result;
}

int hook_fstatfs(int fd, void* buffer) {
  const int result = g_fstatfs_orig ? g_fstatfs_orig(fd, buffer) : -1;
  if (result == 0 && fd_under_data(fd))
    patch_statfs(buffer);
  return result;
}

int hook_fstatvfs(int fd, void* buffer) {
  const int result = g_fstatvfs_orig ? g_fstatvfs_orig(fd, buffer) : -1;
  if (result == 0 && fd_under_data(fd))
    patch_statvfs(buffer);
  return result;
}

void hook_symbol(const char* name, void* replace, void** original) {
  void* symbol = dlsym(RTLD_DEFAULT, name);
  if (!symbol)
    return;
  void* trampoline = nullptr;
  if (!inline_hook(symbol, replace, &trampoline))
    return;
  *original = trampoline;
}

}  // namespace

void profile_install_gl_hooks(const char* vendor, const char* renderer) {
  if (!target_profile_fp_inline())
    return;
  snprintf(g_gpu_vendor, sizeof(g_gpu_vendor), "%s", vendor ? vendor : "");
  snprintf(g_gpu_renderer, sizeof(g_gpu_renderer), "%s", renderer ? renderer : "");
  if (!g_gpu_vendor[0] && !g_gpu_renderer[0])
    return;
  void* gles_v2 = dlopen("libGLESv2.so", RTLD_NOW);
  if (gles_v2)
    hook_gl_library(gles_v2, "libGLESv2.so", &g_gl_v2_hooked);
  void* mali = dlopen("libGLES_mali.so", RTLD_NOW);
  if (!mali)
    mali = dlopen("/vendor/lib64/egl/libGLES_mali.so", RTLD_NOW);
  if (mali)
    hook_gl_library(mali, "libGLES_mali.so", &g_gl_mali_hooked);
}

void profile_install_sysconf_hook(int cores, int memory_mb) {
  if (!target_profile_fp_inline())
    return;
  if (cores < 1 && memory_mb < 1)
    return;
  if (g_sysconf_hooked)
    return;
  g_hook_cores = cores < 1 ? 0 : cores;
  g_hook_memory_mb = memory_mb < 1 ? 0 : memory_mb;
  const long pagesize = sysconf(0x27);
  if (pagesize > 0)
    g_hook_pagesize = pagesize;
  hook_symbol("sysconf", reinterpret_cast<void*>(&hook_sysconf),
              reinterpret_cast<void**>(&g_sysconf_orig));
  g_sysconf_hooked = g_sysconf_orig != nullptr;
}

void profile_install_statfs_hook(long total_mb, long free_mb) {
  if (!target_profile_fp_inline())
    return;
  if (total_mb < 1 && free_mb < 1)
    return;
  if (g_statfs_hooked)
    return;
  g_storage_total_mb = total_mb < 1 ? 0 : total_mb;
  g_storage_free_mb = free_mb < 1 ? 0 : free_mb;
  hook_symbol("statfs", reinterpret_cast<void*>(&hook_statfs),
              reinterpret_cast<void**>(&g_statfs_orig));
  hook_symbol("statvfs", reinterpret_cast<void*>(&hook_statvfs),
              reinterpret_cast<void**>(&g_statvfs_orig));
  hook_symbol("fstatfs", reinterpret_cast<void*>(&hook_fstatfs),
              reinterpret_cast<void**>(&g_fstatfs_orig));
  hook_symbol("fstatvfs", reinterpret_cast<void*>(&hook_fstatvfs),
              reinterpret_cast<void**>(&g_fstatvfs_orig));
  g_statfs_hooked = g_statfs_orig != nullptr;
}

}  // namespace desk
