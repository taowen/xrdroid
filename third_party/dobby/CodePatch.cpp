#include "CodePatch.h"
#include "dobby.h"

#include <android/log.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <linux/mman.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <vector>

namespace {
thread_local void *liveEntry = nullptr;
thread_local bool liveEntryPatched = false;
thread_local bool liveEntryWritten = false;
std::mutex liveHookMutex;

void synchronizeCode(char *start, char *end) {
#if defined(__aarch64__)
    // Android's ARM64-to-x86_64 native bridge owns translated code and observes
    // the executable mapping transition below. ARM DC CVAU can fault in Houdini.
    static const bool translated = [] {
        char isa[PROP_VALUE_MAX]{};
        __system_property_get("ro.dalvik.vm.isa.arm64", isa);
        return std::strcmp(isa, "x86_64") == 0;
    }();
    if (translated) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return;
    }
#endif
    __builtin___clear_cache(start, end);
}

#if defined(__aarch64__)
struct RelayPage {
    uint8_t *base;
    size_t used;
};
std::vector<RelayPage> relayPages;
bool reachable(uintptr_t source, uintptr_t target) {
    constexpr uintptr_t range = (uintptr_t(1) << 27) - 4;
    return source > target ? source - target <= range : target - source <= range;
}
RelayPage *findOrAllocateRelayPage(uintptr_t source) {
    const long configuredPageSize = sysconf(_SC_PAGESIZE);
    if (configuredPageSize <= 0) {
        errno = EINVAL;
        return nullptr;
    }
    const size_t pageSize = size_t(configuredPageSize);
    for (auto &candidate : relayPages) {
        if (candidate.used + 16 <= pageSize &&
            reachable(source, uintptr_t(candidate.base + candidate.used))) {
            return &candidate;
        }
    }
    // A PROT_NONE VMA still belongs to its owner (ART heap / thread stack).
    // Never reuse someone else's VMA or overwrite it with MAP_FIXED.
    uint8_t *memory = nullptr;
    unsigned int gaps = 0;
    unsigned int outOfRange = 0;
    int mappingError = 0;
    int mapsError = 0;
    auto tryMap = [&](uintptr_t hint, int flags) {
        void *mapped = mmap(reinterpret_cast<void *>(hint), pageSize, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | flags, -1, 0);
        if (mapped == MAP_FAILED) {
            mappingError = errno;
            return false;
        }
        if ((!flags || uintptr_t(mapped) == hint) && reachable(source, uintptr_t(mapped))) {
            memory = static_cast<uint8_t *>(mapped);
            return true;
        }
        ++outOfRange;
        munmap(mapped, pageSize);
        return false;
    };
    auto tryGap = [&](uintptr_t begin, uintptr_t end) {
        if (begin >= end || end - begin < pageSize)
            return false;
        ++gaps;
        // A plain hint can be moved outside branch range on OEM kernels.
        // Atomically claim the inspected address without replacing a mapping
        // made after we read /proc/self/maps. Old kernels may ignore the flag.
        if (tryMap(begin, MAP_FIXED_NOREPLACE)) {
            __android_log_print(ANDROID_LOG_DEBUG, "DobbyCodePatch",
                                "Allocated relay in a free gap after %u candidate(s)", gaps);
            return true;
        }
        const uintptr_t last = (end - pageSize) & ~(uintptr_t(pageSize) - 1);
        return tryMap(begin, 0) || (last != begin && tryMap(last, 0));
    };
    if (!tryMap(0, 0)) {
        // Dense Android 17 mappings can leave only a few pages between
        // VMAs. Sampled megabyte hints miss them; inspect actual gaps.
        constexpr uintptr_t range = (uintptr_t(1) << 27) - 4;
        const uintptr_t low = source > range ? source - range : pageSize;
        const uintptr_t high = source < UINTPTR_MAX - range ? source + range : UINTPTR_MAX;
        uintptr_t cursor = (low + pageSize - 1) & ~(uintptr_t(pageSize) - 1);
        FILE *maps = fopen("/proc/self/maps", "re");
        if (maps) {
            char line[4096];
            unsigned long begin, end;
            while (fgets(line, sizeof(line), maps)) {
                if (sscanf(line, "%lx-%lx", &begin, &end) != 2 || end <= cursor)
                    continue;
                uintptr_t limit = uintptr_t(begin) < high ? uintptr_t(begin) : high;
                if (tryGap(cursor, limit))
                    break;
                if (begin >= high) {
                    cursor = high;
                    break;
                }
                if (end > cursor)
                    cursor = end;
            }
            if (ferror(maps))
                mapsError = errno;
            if (!memory && !mapsError)
                tryGap(cursor, high);
            fclose(maps);
        } else {
            mapsError = errno;
        }
    }
    if (!memory) {
        __android_log_print(ANDROID_LOG_ERROR, "DobbyCodePatch",
                            "Relay allocation failed: pageSize=%zu gaps=%u redirected=%u mmapError=%d mapsError=%d",
                            pageSize, gaps, outOfRange, mappingError, mapsError);
        errno = mapsError ? mapsError : (mappingError ? mappingError : ENOMEM);
        return nullptr;
    }
    relayPages.push_back({memory, 0});
    return &relayPages.back();
}

void *reachableReplacement(void *entry, void *replacement) {
    const uintptr_t source = uintptr_t(entry);
    if (reachable(source, uintptr_t(replacement)))
        return replacement;
    RelayPage *page = findOrAllocateRelayPage(source);
    if (!page)
        return nullptr;
    uint8_t *relay = page->base + page->used;
    page->used += 16;
    // ldr x17, [pc, #8]; br x17; replacement. Only unused bytes are written.
    const uint32_t code[] = {0x58000051, 0xd61f0220};
    uint8_t bytes[16];
    memcpy(bytes, code, sizeof(code));
    memcpy(bytes + sizeof(code), &replacement, sizeof(replacement));
    if (CodePatch(relay, bytes, sizeof(bytes)) != kMemoryOperationSuccess)
        return nullptr;
    // Relays live until process exit, including after hook removal: another
    // thread may have fetched the old branch before its entry was restored.
    return relay;
}
#endif
void *entryInstruction(void *address) {
#if defined(__aarch64__)
    // Callers make XOM targets readable before entering the adapter.
    if (address && *static_cast<const uint32_t *>(address) == 0xd503245f)
        return static_cast<uint32_t *>(address) + 1;
#endif
    return address;
}
} // namespace

void DobbyReserveLibcRelayPage() {
#if defined(__aarch64__)
    std::lock_guard<std::mutex> lock(liveHookMutex);
    // The libc entry is imported from the same runtime that installs the hook.
    // Include the offset of the instruction after a possible BTI landing pad.
    const auto source = reinterpret_cast<uintptr_t>(&syscall) + sizeof(uint32_t);
    const auto *page = findOrAllocateRelayPage(source);
    __android_log_print(page ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, "DobbyCodePatch",
                        "Guest bootstrap relay reservation: %s", page ? "ready" : "unavailable");
#endif
}

int DobbyHookSingleInstruction(void *address, void *replacement, void **original) {
#if defined(__aarch64__)
    std::lock_guard<std::mutex> lock(liveHookMutex);
    address = entryInstruction(address);
    void *relay = reachableReplacement(address, replacement);
    if (!relay) {
        __android_log_print(ANDROID_LOG_ERROR, "DobbyCodePatch",
                            "No owned relay near entry=%p replacement=%p errno=%d", address,
                            replacement, errno);
        if (original)
            *original = nullptr;
        return RS_FAILED;
    }
    liveEntry = address;
    liveEntryPatched = false;
    liveEntryWritten = false;
    dobby_enable_near_branch_trampoline();
    int result = DobbyHook(address, relay, original);
    dobby_disable_near_branch_trampoline();
    liveEntry = nullptr;
    // A rejected long fallback must not look installed on a later retry.
    // Keep the original callable if a permission-restore error followed a write.
    if (!liveEntryWritten && original)
        *original = nullptr;
    // This archive does not propagate CodePatch errors from Commit(). Check
    // whether the guarded patch was actually accepted, not just Dobby's status.
    if (result != RS_SUCCESS || !liveEntryPatched) {
        __android_log_print(
            ANDROID_LOG_ERROR, "DobbyCodePatch",
            "Single-instruction hook failed entry=%p relay=%p result=%d written=%d complete=%d",
            address, relay, result, liveEntryWritten, liveEntryPatched);
        return RS_FAILED;
    }
    return RS_SUCCESS;
#else
    return DobbyHook(address, replacement, original);
#endif
}

int DobbyDestroySingleInstruction(void *address) {
    std::lock_guard<std::mutex> lock(liveHookMutex);
    // Use the same post-BTI address that Dobby registered at installation.
    // Its four-byte backup is restored by CodePatch's atomic store too.
    return DobbyDestroy(entryInstruction(address));
}

// Replace the archive's CodePatch object at link time. Its implementation writes
// after a failed mprotect and only makes the first page writable.
MemoryOperationError CodePatch(void *address, uint8_t *buffer, uint32_t buffer_size) {
    if (buffer_size == 0)
        return kMemoryOperationSuccess;
    const long configured_page_size = sysconf(_SC_PAGESIZE);
    const uintptr_t start = reinterpret_cast<uintptr_t>(address);
    if (address == nullptr || buffer == nullptr || configured_page_size <= 0 ||
        buffer_size > UINTPTR_MAX - start) {
        errno = EINVAL;
        return kMemoryOperationError;
    }
#if defined(__aarch64__)
    if (address == liveEntry) {
        uint32_t instruction = 0;
        if (buffer_size == sizeof(instruction))
            memcpy(&instruction, buffer, sizeof(instruction));
        if ((start & 3) || buffer_size != sizeof(instruction) ||
            (instruction & 0xfc000000) != 0x14000000) {
            errno = ENOTSUP;
            return kMemoryOperationError;
        }
    }
#endif
    const uintptr_t page_size = static_cast<uintptr_t>(configured_page_size);
    const uintptr_t first_page = start - start % page_size;
    const uintptr_t last_byte = start + buffer_size - 1;
    const uintptr_t last_page = last_byte - last_byte % page_size;
    if (last_page > UINTPTR_MAX - page_size) {
        errno = EINVAL;
        return kMemoryOperationError;
    }
    const uintptr_t end_page = last_page + page_size;

    auto restore = [page_size](uintptr_t begin, uintptr_t end) {
        bool success = true;
        for (uintptr_t page = begin; page < end; page += page_size) {
            if (mprotect(reinterpret_cast<void *>(page), page_size, PROT_READ | PROT_EXEC) != 0) {
                __android_log_print(ANDROID_LOG_ERROR, "DobbyCodePatch",
                                    "Restoring executable permission failed: errno=%d", errno);
                success = false;
            }
        }
        return success;
    };

    // Use the kernel's page size, including 16 KB kernels. Change one page at a
    // time so a failure can roll back exactly the pages already changed.
    for (uintptr_t page = first_page; page < end_page; page += page_size) {
        if (mprotect(reinterpret_cast<void *>(page), page_size,
                     PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
            const int failure = errno;
            restore(first_page, page);
            __android_log_print(ANDROID_LOG_ERROR, "DobbyCodePatch",
                                "Enabling patch write permission failed: errno=%d", failure);
            errno = failure;
            return kMemoryOperationError;
        }
    }

#if defined(__aarch64__)
    if (buffer_size == sizeof(uint32_t) && !(start & 3)) {
        uint32_t instruction;
        memcpy(&instruction, buffer, sizeof(instruction));
        __atomic_store_n(static_cast<uint32_t *>(address), instruction, __ATOMIC_RELEASE);
    } else
#endif
    {
        memcpy(address, buffer, buffer_size);
    }
    if (address == liveEntry)
        liveEntryWritten = true;
    synchronizeCode(reinterpret_cast<char *>(address), reinterpret_cast<char *>(start + buffer_size));
    if (!restore(first_page, end_page))
        return kMemoryOperationError;
    if (address == liveEntry)
        liveEntryPatched = true;
    return kMemoryOperationSuccess;
}
