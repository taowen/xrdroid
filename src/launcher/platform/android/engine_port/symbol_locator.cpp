// ELF/zip symbol locator for Chromium BoringSSL exports.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

namespace desk {

// ---------------------------------------------------------------------------
// ELF / zip symbol locator (0x1d4314 / 0x1d458c / 0x1d2424)
// ---------------------------------------------------------------------------
struct MappedRegion {
  const uint8_t* data = nullptr;
  size_t size = 0;
  int fd = -1;
};

bool map_whole_file(const char* path, MappedRegion* region, char* error,
                    size_t error_size) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    if (error && error_size)
      snprintf(error, error_size, "open %s: %s", path, strerror(errno));
    return false;
  }
  struct stat st {};
  if (fstat(fd, &st) != 0) {
    if (error && error_size)
      snprintf(error, error_size, "fstat: %s", strerror(errno));
    close(fd);
    return false;
  }
  void* p = mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ,
                 MAP_PRIVATE, fd, 0);
  close(fd);
  if (p == MAP_FAILED) {
    if (error && error_size)
      snprintf(error, error_size, "mmap: %s", strerror(errno));
    return false;
  }
  region->data = static_cast<const uint8_t*>(p);
  region->size = static_cast<size_t>(st.st_size);
  return true;
}

void unmap_region(MappedRegion* region) {
  if (region->data)
    munmap(const_cast<uint8_t*>(region->data), region->size);
  region->data = nullptr;
  region->size = 0;
}

uint16_t le16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

struct ZipBuffer {
  const uint8_t* data = nullptr;
  size_t size = 0;
  uint8_t* owned = nullptr;
};

// Extracts `entry` from an in-memory zip.  Stored entries are referenced in
// place; deflated entries are inflated into a heap buffer (freed by caller).
bool zip_extract_entry(const uint8_t* zip, size_t zip_size, const char* entry,
                       ZipBuffer* out, char* error, size_t error_size) {
  if (zip_size < 22) {
    if (error && error_size)
      snprintf(error, error_size, "zip: too small");
    return false;
  }
  const size_t max_back = 22 + 0xffff;
  size_t start = zip_size > max_back ? zip_size - max_back : 0;
  const uint8_t* eocd = nullptr;
  for (size_t i = zip_size - 22;; --i) {
    if (zip[i] == 0x50 && zip[i + 1] == 0x4b && zip[i + 2] == 0x05 &&
        zip[i + 3] == 0x06) {
      eocd = zip + i;
      break;
    }
    if (i == start)
      break;
  }
  if (!eocd) {
    if (error && error_size)
      snprintf(error, error_size, "zip entry not found: %s", entry);
    return false;
  }

  uint32_t cd_offset = le32(eocd + 16);
  uint16_t cd_count = le16(eocd + 10);
  const uint8_t* p = zip + cd_offset;
  const uint8_t* end = zip + zip_size;
  size_t entry_len = strlen(entry);

  for (uint16_t i = 0; i < cd_count && p + 46 <= end; ++i) {
    if (p[0] != 0x50 || p[1] != 0x4b || p[2] != 0x01 || p[3] != 0x02)
      break;
    uint16_t method = le16(p + 10);
    uint32_t csize = le32(p + 20);
    uint32_t usize = le32(p + 24);
    uint16_t nlen = le16(p + 28);
    uint16_t elen = le16(p + 30);
    uint16_t clen = le16(p + 32);
    uint32_t local_off = le32(p + 42);
    if (p + 46 + nlen + elen + clen > end)
      break;
    const char* name = reinterpret_cast<const char*>(p + 46);
    if (nlen == entry_len && memcmp(name, entry, entry_len) == 0) {
      if (static_cast<size_t>(local_off) + 30 > zip_size)
        break;
      const uint8_t* lh = zip + local_off;
      if (lh[0] != 0x50 || lh[1] != 0x4b || lh[2] != 0x03 ||
          lh[3] != 0x04) {
        break;
      }
      uint16_t lnlen = le16(lh + 26);
      uint16_t lelen = le16(lh + 28);
      size_t data_off =
          static_cast<size_t>(local_off) + 30 + lnlen + lelen;
      if (data_off + csize > zip_size)
        break;
      if (method == 0) {
        out->data = zip + data_off;
        out->size = csize;
        out->owned = nullptr;
        return true;
      }
      if (method == 8) {
        size_t cap = usize ? usize : static_cast<size_t>(csize) * 4 + 0x1000;
        uint8_t* buf = static_cast<uint8_t*>(malloc(cap));
        if (!buf)
          break;
        z_stream strm {};
        if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) {
          free(buf);
          break;
        }
        strm.next_in = const_cast<Bytef*>(zip + data_off);
        strm.avail_in = csize;
        strm.next_out = buf;
        strm.avail_out = static_cast<uInt>(cap);
        int rc = inflate(&strm, Z_FINISH);
        size_t produced = strm.total_out;
        inflateEnd(&strm);
        if (rc != Z_STREAM_END) {
          free(buf);
          if (error && error_size)
            snprintf(error, error_size, "inflate %s: %d", entry, rc);
          return false;
        }
        out->data = buf;
        out->size = produced;
        out->owned = buf;
        return true;
      }
      if (error && error_size)
        snprintf(error, error_size, "zip method %u unsupported", method);
      return false;
    }
    p += 46 + nlen + elen + clen;
  }
  if (error && error_size)
    snprintf(error, error_size, "zip entry not found: %s", entry);
  return false;
}

bool elf_symbol_matches(const char* name, const char* needle, size_t nlen,
                        bool exact_only) {
  if (exact_only)
    return strcmp(name, needle) == 0;
  if (strcmp(name, needle) == 0)
    return true;
  // C++ mangled names embed the plain identifier (e.g. _ZN...ssl_read_impl...).
  if (name[0] == '_' && strstr(name, needle) != nullptr)
    return true;
  return false;
}

bool elf_find_symbol(const uint8_t* data, size_t size, const char* needle,
                     uint64_t* value) {
  if (!data || size < sizeof(Elf64_Ehdr))
    return false;
  const auto* eh = reinterpret_cast<const Elf64_Ehdr*>(data);
  if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 ||
      eh->e_ident[EI_CLASS] != ELFCLASS64)
    return false;
  if (eh->e_shoff == 0 || eh->e_shnum == 0 ||
      eh->e_shentsize != sizeof(Elf64_Shdr))
    return false;
  if (eh->e_shoff + static_cast<uint64_t>(eh->e_shnum) * sizeof(Elf64_Shdr) >
      size)
    return false;

  size_t nlen = strlen(needle);
  bool found_mangled = false;
  uint64_t mangled_value = 0;

  for (uint16_t i = 0; i < eh->e_shnum; ++i) {
    const auto* sh = reinterpret_cast<const Elf64_Shdr*>(
        data + eh->e_shoff + static_cast<uint64_t>(i) * sizeof(Elf64_Shdr));
    if (sh->sh_type != SHT_DYNSYM && sh->sh_type != SHT_SYMTAB)
      continue;
    if (sh->sh_link >= eh->e_shnum)
      continue;
    const auto* strsh = reinterpret_cast<const Elf64_Shdr*>(
        data + eh->e_shoff + static_cast<uint64_t>(sh->sh_link) *
                                 sizeof(Elf64_Shdr));
    if (sh->sh_offset + sh->sh_size > size ||
        strsh->sh_offset + strsh->sh_size > size)
      continue;
    const char* strtab = reinterpret_cast<const char*>(data + strsh->sh_offset);
    size_t strsize = strsh->sh_size;
    const auto* syms =
        reinterpret_cast<const Elf64_Sym*>(data + sh->sh_offset);
    size_t count = sh->sh_size / sizeof(Elf64_Sym);
    for (size_t s = 0; s < count; ++s) {
      if (syms[s].st_name >= strsize)
        continue;
      const char* name = strtab + syms[s].st_name;
      if (strcmp(name, needle) == 0) {
        *value = syms[s].st_value;
        return true;
      }
      if (!found_mangled && syms[s].st_value != 0 &&
          elf_symbol_matches(name, needle, nlen, false)) {
        found_mangled = true;
        mangled_value = syms[s].st_value;
      }
    }
  }
  if (found_mangled) {
    *value = mangled_value;
    return true;
  }
  return false;
}

const char* const kChromiumSymbolNames[6] = {
    "SSL_write",     "SSL_read",       "SSL_peek",
    "ssl_read_impl", "write_app_data", "open_app_data"};

bool locate_chromium_symbols(const uint8_t* data, size_t size, uint64_t out[6],
                             char* error, size_t error_size) {
  for (int i = 0; i < 6; ++i) {
    out[i] = 0;
    if (!elf_find_symbol(data, size, kChromiumSymbolNames[i], &out[i])) {
      if (error && error_size)
        snprintf(error, error_size, "symbol not found: %s",
                 kChromiumSymbolNames[i]);
      return false;
    }
  }
  return true;
}


// 0xd4314 - locate the six BoringSSL exports in a shared library file.
int engine_locate_symbols(const char* library, uint64_t out[6], char* error,
                          size_t error_size) {
  if (!library || !*library) {
    if (error && error_size)
      snprintf(error, error_size, "empty path");
    return 0;
  }
  MappedRegion region;
  if (!map_whole_file(library, &region, error, error_size))
    return 0;
  bool ok = locate_chromium_symbols(region.data, region.size, out, error,
                                    error_size);
  unmap_region(&region);
  return ok ? 1 : 0;
}

// 0xd458c - same lookup for a shared library stored inside an APK/zip.
int engine_locate_symbols_from_apk(const char* apk, const char* entry,
                                   uint64_t out[6], char* error,
                                   size_t error_size) {
  if (!apk || !*apk) {
    if (error && error_size)
      snprintf(error, error_size, "empty apk path");
    return 0;
  }
  MappedRegion region;
  if (!map_whole_file(apk, &region, error, error_size))
    return 0;
  ZipBuffer buffer;
  bool ok = false;
  if (zip_extract_entry(region.data, region.size, entry ? entry : "", &buffer,
                        error, error_size)) {
    ok = locate_chromium_symbols(buffer.data, buffer.size, out, error,
                                 error_size);
    if (buffer.owned)
      free(buffer.owned);
  }
  unmap_region(&region);
  return ok ? 1 : 0;
}

}  // namespace desk
