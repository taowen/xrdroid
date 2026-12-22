// Binary AndroidManifest.xml (AXML) attribute extraction for the zygote
// preload helper (0x19a7e8 parses the APK's AndroidManifest.xml; 0x19ca40
// returns the parsed zygotePreloadName field).

#include "manifest_parse.h"

#include <zlib.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace desk {
namespace {

uint16_t rd16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
uint32_t rd32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

bool inflate_raw(const uint8_t* src, size_t src_len, size_t expected,
                 uint8_t** out, size_t* out_len) {
  if (expected > 32 * 1024 * 1024)
    return false;
  size_t cap = expected ? expected : src_len * 4 + 256;
  if (cap > 32 * 1024 * 1024)
    cap = 32 * 1024 * 1024;
  uint8_t* dst = static_cast<uint8_t*>(malloc(cap));
  if (!dst)
    return false;
  z_stream zs {};
  if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
    free(dst);
    return false;
  }
  zs.next_in = const_cast<uint8_t*>(src);
  zs.avail_in = static_cast<uInt>(src_len);
  zs.next_out = dst;
  zs.avail_out = static_cast<uInt>(cap);
  int rc = inflate(&zs, Z_FINISH);
  inflateEnd(&zs);
  if (rc != Z_STREAM_END && rc != Z_OK && rc != Z_BUF_ERROR) {
    free(dst);
    return false;
  }
  *out = dst;
  *out_len = cap - zs.avail_out;
  return true;
}

struct StringPool {
  const uint8_t* data = nullptr;
  size_t size = 0;
  uint32_t count = 0;
  uint32_t strings_start = 0;
  bool utf8 = false;
};

bool pool_string(const StringPool& pool, uint32_t idx, char* out,
                 size_t out_size) {
  if (out_size == 0)
    return false;
  out[0] = 0;
  if (idx >= pool.count)
    return false;
  const uint8_t* off_ptr = pool.data + 28 + idx * 4;
  if (off_ptr + 4 > pool.data + pool.size)
    return false;
  uint32_t off = rd32(off_ptr);
  size_t p = pool.strings_start + off;
  if (p >= pool.size)
    return false;
  const uint8_t* base = pool.data;
  size_t limit = pool.size;
  if (pool.utf8) {
    // UTF-8 string: u8/u16 utf16 length (possibly 2 bytes), then u8/u16
    // utf8 length, then the bytes.
    size_t q = p;
    if (q >= limit)
      return false;
    if (base[q] & 0x80) {
      if (q + 1 >= limit)
        return false;
      q += 2;
    } else {
      q += 1;
    }
    if (q >= limit)
      return false;
    uint32_t len = base[q];
    if (len & 0x80) {
      if (q + 1 >= limit)
        return false;
      len = ((len & 0x7f) << 8) | base[q + 1];
      q += 2;
    } else {
      q += 1;
    }
    if (q + len > limit)
      len = static_cast<uint32_t>(limit - q);
    if (len >= out_size)
      len = static_cast<uint32_t>(out_size - 1);
    memcpy(out, base + q, len);
    out[len] = 0;
    return true;
  }
  // UTF-16LE string: u16 length (possibly 2 units), then UTF-16 chars.
  if (p + 2 > limit)
    return false;
  uint32_t len = rd16(base + p);
  p += 2;
  if (len & 0x8000) {
    if (p + 2 > limit)
      return false;
    len = ((len & 0x7fff) << 16) | rd16(base + p);
    p += 2;
  }
  size_t o = 0;
  for (uint32_t i = 0; i < len && p + 1 + i * 2 + 1 < limit; i++) {
    uint16_t ch = rd16(base + p + i * 2);
    uint32_t cp = ch;
    if (ch >= 0xd800 && ch <= 0xdbff && i + 1 < len &&
        p + 1 + (i + 1) * 2 + 1 < limit) {
      uint16_t low = rd16(base + p + (i + 1) * 2);
      if (low >= 0xdc00 && low <= 0xdfff) {
        cp = 0x10000 + ((static_cast<uint32_t>(ch) - 0xd800) << 10) +
             (static_cast<uint32_t>(low) - 0xdc00);
        ++i;
      }
    }
    if (cp < 0x80) {
      if (o + 1 >= out_size)
        break;
      out[o++] = static_cast<char>(cp);
    } else if (cp < 0x800) {
      if (o + 2 >= out_size)
        break;
      out[o++] = static_cast<char>(0xc0 | (cp >> 6));
      out[o++] = static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
      if (o + 3 >= out_size)
        break;
      out[o++] = static_cast<char>(0xe0 | (cp >> 12));
      out[o++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
      out[o++] = static_cast<char>(0x80 | (cp & 0x3f));
    } else {
      if (o + 4 >= out_size)
        break;
      out[o++] = static_cast<char>(0xf0 | (cp >> 18));
      out[o++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
      out[o++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
      out[o++] = static_cast<char>(0x80 | (cp & 0x3f));
    }
  }
  out[o] = 0;
  return true;
}

// Walk start-element chunks looking for <application attr="value">.
bool find_application_attr(const uint8_t* xml, size_t size, const char* attr,
                           char* out, size_t out_size) {
  if (size < 8 || rd16(xml) != 0x0003)
    return false;
  size_t pos = rd16(xml + 2);
  StringPool pool {};
  bool have_pool = false;
  while (pos + 8 <= size) {
    uint16_t type = rd16(xml + pos);
    uint16_t hdr_size = rd16(xml + pos + 2);
    uint32_t chunk_size = rd32(xml + pos + 4);
    if (chunk_size < 8 || pos + chunk_size > size)
      break;
    if (type == 0x0001) {  // RES_STRING_POOL_TYPE
      pool.data = xml + pos;
      pool.size = chunk_size;
      pool.count = rd32(xml + pos + 8);
      pool.utf8 = (rd32(xml + pos + 16) & 0x100) != 0;
      pool.strings_start = rd32(xml + pos + 20);
      have_pool = true;
    } else if (type == 0x0102 && have_pool) {  // START_ELEMENT
      // Node header: chunk header(8) + lineNumber(4) + comment(4) = 16.
      // ResXMLTree_attrExt at ext: ns(4), name(4), attributeStart(2),
      // attributeSize(2), attributeCount(2), idIndex(2), classIndex(2),
      // styleIndex(2).
      size_t ext = pos + hdr_size;
      if (ext + 20 > pos + chunk_size)
        break;
      uint32_t name_idx = rd32(xml + ext + 4);
      char elem[128];
      pool_string(pool, name_idx, elem, sizeof(elem));
      uint16_t attr_start = rd16(xml + ext + 8);
      uint16_t attr_size = rd16(xml + ext + 10);
      uint16_t attr_count = rd16(xml + ext + 12);
      if (memcmp(elem, "application", 11) == 0 && elem[11] == 0) {
        size_t ap = ext + attr_start;
        for (uint16_t i = 0; i < attr_count; i++) {
          size_t a = ap + static_cast<size_t>(i) * attr_size;
          if (a + 20 > pos + chunk_size)
            break;
          uint32_t aname_idx = rd32(xml + a + 4);
          uint32_t raw_idx = rd32(xml + a + 8);
          uint8_t data_type = xml[a + 15];
          uint32_t data_val = rd32(xml + a + 16);
          char aname[128];
          pool_string(pool, aname_idx, aname, sizeof(aname));
          const char* local = aname;
          const char* colon = strrchr(aname, ':');
          if (colon)
            local = colon + 1;
          if (strcmp(local, attr) == 0) {
            if (raw_idx != 0xffffffff) {
              return pool_string(pool, raw_idx, out, out_size);
            }
            if (data_type == 0x03) {  // TYPE_STRING
              return pool_string(pool, data_val, out, out_size);
            }
            return false;
          }
        }
      }
    }
    pos += chunk_size;
  }
  return false;
}

// Stream only the ZIP end record, central directory entry and manifest
// payload so APKs larger than the old whole-file 128 MiB limit still work.
uint8_t* extract_manifest_stream(const char* path, size_t* out_len) {
  FILE* fp = fopen(path, "rb");
  if (!fp)
    return nullptr;
  if (fseeko(fp, 0, SEEK_END) != 0) {
    fclose(fp);
    return nullptr;
  }
  off_t file_size = ftello(fp);
  if (file_size < 22) {
    fclose(fp);
    return nullptr;
  }
  const size_t kTail = 0x10000 + 22;
  size_t tail = static_cast<size_t>(file_size) < kTail
                    ? static_cast<size_t>(file_size)
                    : kTail;
  uint8_t* tail_buf = static_cast<uint8_t*>(malloc(tail));
  if (!tail_buf) {
    fclose(fp);
    return nullptr;
  }
  if (fseeko(fp, static_cast<off_t>(file_size - tail), SEEK_SET) != 0 ||
      fread(tail_buf, 1, tail, fp) != tail) {
    free(tail_buf);
    fclose(fp);
    return nullptr;
  }
  size_t eocd = 0;
  bool found = false;
  for (size_t i = tail >= 22 ? tail - 22 + 1 : 0; i-- > 0;) {
    if (rd32(tail_buf + i) == 0x06054b50) {
      eocd = i;
      found = true;
      break;
    }
  }
  if (!found) {
    free(tail_buf);
    fclose(fp);
    return nullptr;
  }
  uint32_t cd_count = rd16(tail_buf + eocd + 10);
  uint32_t cd_size = rd32(tail_buf + eocd + 12);
  uint32_t cd_off = rd32(tail_buf + eocd + 16);
  free(tail_buf);
  uint64_t fsize = static_cast<uint64_t>(file_size);
  if (static_cast<uint64_t>(cd_off) + cd_size > fsize ||
      fseeko(fp, static_cast<off_t>(cd_off), SEEK_SET) != 0) {
    fclose(fp);
    return nullptr;
  }
  const char* target = "AndroidManifest.xml";
  size_t tlen = strlen(target);
  uint8_t header[46];
  for (uint32_t i = 0; i < cd_count; ++i) {
    if (fread(header, 1, sizeof(header), fp) != sizeof(header) ||
        rd32(header) != 0x02014b50)
      break;
    uint16_t method = rd16(header + 10);
    uint32_t comp_size = rd32(header + 20);
    uint32_t uncomp_size = rd32(header + 24);
    uint16_t name_len = rd16(header + 28);
    uint16_t extra_len = rd16(header + 30);
    uint16_t comment_len = rd16(header + 32);
    uint32_t local_off = rd32(header + 42);
    if (name_len > 4096) {
      fseeko(fp, static_cast<off_t>(name_len) + extra_len + comment_len,
             SEEK_CUR);
      continue;
    }
    char name[4097];
    if (fread(name, 1, name_len, fp) != name_len)
      break;
    name[name_len] = 0;
    if (name_len == tlen && memcmp(name, target, tlen) == 0) {
      if (uncomp_size > 32 * 1024 * 1024 || comp_size > 32 * 1024 * 1024) {
        fclose(fp);
        return nullptr;
      }
      off_t pos = static_cast<off_t>(local_off);
      if (pos < 0 || static_cast<uint64_t>(pos) + 30 > fsize)
        break;
      if (fseeko(fp, pos, SEEK_SET) != 0)
        break;
      uint8_t lh[30];
      if (fread(lh, 1, sizeof(lh), fp) != sizeof(lh) ||
          rd32(lh) != 0x04034b50)
        break;
      uint16_t l_name = rd16(lh + 26);
      uint16_t l_extra = rd16(lh + 28);
      uint64_t data_off = static_cast<uint64_t>(pos) + 30 + l_name + l_extra;
      if (data_off + comp_size > fsize)
        break;
      if (method == 0) {
        uint8_t* out = static_cast<uint8_t*>(malloc(uncomp_size ? uncomp_size : 1));
        if (!out) {
          fclose(fp);
          return nullptr;
        }
        if (fseeko(fp, static_cast<off_t>(data_off), SEEK_SET) != 0 ||
            fread(out, 1, uncomp_size, fp) != uncomp_size) {
          free(out);
          fclose(fp);
          return nullptr;
        }
        *out_len = uncomp_size;
        fclose(fp);
        return out;
      }
      if (method == 8) {
        uint8_t* comp = static_cast<uint8_t*>(malloc(comp_size ? comp_size : 1));
        if (!comp) {
          fclose(fp);
          return nullptr;
        }
        if (fseeko(fp, static_cast<off_t>(data_off), SEEK_SET) != 0 ||
            fread(comp, 1, comp_size, fp) != comp_size) {
          free(comp);
          fclose(fp);
          return nullptr;
        }
        uint8_t* dst = nullptr;
        size_t dlen = 0;
        bool ok = inflate_raw(comp, comp_size, uncomp_size, &dst, &dlen);
        free(comp);
        fclose(fp);
        if (!ok)
          return nullptr;
        *out_len = dlen;
        return dst;
      }
      break;
    }
    if (fseeko(fp, static_cast<off_t>(extra_len) + comment_len, SEEK_CUR) != 0)
      break;
  }
  fclose(fp);
  return nullptr;
}
}  // namespace

bool apex_manifest_application_attr(const char* apk_path, const char* attr_name,
                                    char* out, size_t out_size) {
  if (out && out_size > 0)
    out[0] = 0;
  if (!apk_path || !*apk_path || !attr_name)
    return false;
  size_t xml_size = 0;
  uint8_t* xml = extract_manifest_stream(apk_path, &xml_size);
  if (!xml)
    return false;
  bool ok = find_application_attr(xml, xml_size, attr_name, out, out_size);
  free(xml);
  return ok;
}

}  // namespace desk
