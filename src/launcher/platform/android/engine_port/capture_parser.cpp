// Capture stream protocol parser for CaptureDecoder.nativeFeed (0xdb9c8).
//
// The original libnative embeds an nghttp2-derived HTTP/2 HPACK inflater and
// an HTTP/1.x + chunked + gzip parser (see
// ../decompiled/libnative/001db9c8_FUN_001db9c8.c and helpers
// 001dbfcc/001dc380/001dc594/001dcf4c/001de358...).  This file restores the
// same observable behaviour in portable C++:
//   * input direction 0 (client->server), 1 (server->client) or 0x7f (raw
//     HTTP/2 frames; direction derived from the frame header),
//   * per-timestamp decoder slots (16 slots keyed like 0x1dbfcc),
//   * HTTP/2 connection preface sniffing, frame reassembly (HEADERS,
//     CONTINUATION, DATA, RST_STREAM, ...) and full HPACK decoding (static
//     table, dynamic table, Huffman literals per RFC 7541),
//   * HTTP/1.x request/response line, headers, Content-Length / chunked
//     bodies and header-driven content-type / content-encoding capture,
//   * gzip response decompression (0x1de640),
//   * output framing: u32 json_len | json | u32 body_len | body with the
//     JSON fields p/m/path/s/ct/e/sid/rq/rs/bl (0x1de358).

#include "capture_parser.h"
#include "hpack_huffman_table.h"

#include <zlib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace desk {
namespace {

// ---------------------------------------------------------------------------
// Growable byte buffer
// ---------------------------------------------------------------------------
struct Buffer {
  uint8_t* data = nullptr;
  size_t len = 0;
  size_t cap = 0;
};

void buf_free(Buffer* b) {
  free(b->data);
  b->data = nullptr;
  b->len = b->cap = 0;
}

bool buf_reserve(Buffer* b, size_t extra) {
  if (b->len + extra <= b->cap)
    return true;
  size_t nc = b->cap ? b->cap * 2 : 256;
  while (nc < b->len + extra)
    nc *= 2;
  void* p = realloc(b->data, nc);
  if (!p)
    return false;
  b->data = static_cast<uint8_t*>(p);
  b->cap = nc;
  return true;
}

bool buf_append(Buffer* b, const void* src, size_t n) {
  if (n == 0)
    return true;
  if (!buf_reserve(b, n))
    return false;
  memcpy(b->data + b->len, src, n);
  b->len += n;
  return true;
}

void buf_consume(Buffer* b, size_t n) {
  if (n >= b->len) {
    b->len = 0;
    return;
  }
  memmove(b->data, b->data + n, b->len - n);
  b->len -= n;
}

constexpr size_t kMaxBody = 0x40000;  // 1dea40 caps accumulated bodies

void body_append(Buffer* b, const void* src, size_t n) {
  if (b->len >= kMaxBody)
    return;
  size_t take = kMaxBody - b->len;
  if (n < take)
    take = n;
  buf_append(b, src, take);
}

// ---------------------------------------------------------------------------
// Feed output framing
// ---------------------------------------------------------------------------
void out_append(FeedOutput* out, const void* src, size_t n) {
  if (n == 0)
    return;
  size_t need = out->length + n;
  if (need > out->capacity) {
    uint32_t nc = out->capacity ? out->capacity : 0x1000;
    while (nc < need)
      nc *= 2;
    void* p = realloc(out->data, nc);
    if (!p)
      return;
    out->data = p;
    out->capacity = nc;
  }
  memcpy(static_cast<uint8_t*>(out->data) + out->length, src, n);
  out->length = static_cast<uint32_t>(need);
}

// 0x1de934: ensure room (4-byte length framing helper)
void out_u32(FeedOutput* out, uint32_t v) {
  out_append(out, &v, 4);
}

// 0x1de640 - gzip inflate (windowBits 0x1f, 2 MiB cap).
uint8_t* gzip_inflate(const uint8_t* src, size_t len, uint32_t* out_len) {
  *out_len = 0;
  if (len < 2 || src[0] != 0x1f || src[1] != 0x8b)
    return nullptr;
  uint8_t* dst = static_cast<uint8_t*>(malloc(0x200000));
  if (!dst)
    return nullptr;
  z_stream zs {};
  if (inflateInit2(&zs, 0x1f) != Z_OK) {
    free(dst);
    return nullptr;
  }
  zs.next_in = const_cast<uint8_t*>(src);
  zs.avail_in = static_cast<uInt>(len);
  zs.next_out = dst;
  zs.avail_out = 0x200000;
  int rc = inflate(&zs, Z_FINISH);
  inflateEnd(&zs);
  if (rc == Z_STREAM_END || rc == Z_OK || rc == Z_BUF_ERROR) {
    *out_len = 0x200000 - zs.avail_out;
    return dst;
  }
  free(dst);
  return nullptr;
}

// ---------------------------------------------------------------------------
// HPACK (RFC 7541)
// ---------------------------------------------------------------------------
struct HpackDynEntry {
  char* name;
  char* value;
};

struct HpackCtx {
  HpackDynEntry dyn[128];
  int count = 0;
  size_t size = 0;
};

const char* const kStaticNames[61] = {
    ":authority", ":method", ":method", ":path", ":path", ":scheme",
    ":scheme", ":status", ":status", ":status", ":status", ":status",
    ":status", ":status", "accept-charset", "accept-encoding",
    "accept-language", "accept-ranges", "accept", "access-control-allow-origin",
    "age", "allow", "authorization", "cache-control", "content-disposition",
    "content-encoding", "content-language", "content-length", "content-location",
    "content-range", "content-type", "cookie", "date", "etag", "expect",
    "expires", "from", "host", "if-match", "if-modified-since",
    "if-none-match", "if-range", "if-unmodified-since", "last-modified", "link",
    "location", "max-forwards", "proxy-authenticate", "proxy-authorization",
    "range", "referer", "refresh", "retry-after", "server", "set-cookie",
    "strict-transport-security", "transfer-encoding", "user-agent", "vary",
    "via", "www-authenticate"};

const char* const kStaticValues[61] = {
    "", "GET", "POST", "/", "/index.html", "http", "https", "200", "204",
    "206", "304", "400", "404", "500", "", "gzip, deflate", "", "", "", "",
    "", "", "", "", "", "", "", "", "", "", "", "", "", "", "", "", "", "",
    "", "", "", "", "", "", "", "", "", "", "", "", "", "", "", "", "", "",
    "", "", "", "", ""};

void hpack_ctx_free(HpackCtx* c) {
  for (int i = 0; i < c->count; i++) {
    free(c->dyn[i].name);
    free(c->dyn[i].value);
  }
  c->count = 0;
  c->size = 0;
}

void hpack_add(HpackCtx* c, const char* name, size_t nlen, const char* value,
               size_t vlen) {
  size_t entry_size = nlen + vlen + 32;
  if (entry_size > 4096)
    return;
  while (c->count > 0 && c->size + entry_size > 4096) {
    c->count--;
    c->size -= strlen(c->dyn[c->count].name) + strlen(c->dyn[c->count].value) + 32;
    free(c->dyn[c->count].name);
    free(c->dyn[c->count].value);
  }
  if (c->count >= 128)
    return;
  char* n = static_cast<char*>(malloc(nlen + 1));
  char* v = static_cast<char*>(malloc(vlen + 1));
  if (!n || !v) {
    free(n);
    free(v);
    return;
  }
  memcpy(n, name, nlen);
  n[nlen] = 0;
  memcpy(v, value, vlen);
  v[vlen] = 0;
  memmove(&c->dyn[1], &c->dyn[0], sizeof(HpackDynEntry) * c->count);
  c->dyn[0].name = n;
  c->dyn[0].value = v;
  c->count++;
  c->size += entry_size;
}

// Look up index (1-based static table then dynamic table). Returns pointers
// valid until the next dynamic table modification.
bool hpack_lookup(HpackCtx* c, uint32_t idx, const char** name,
                  size_t* nlen, const char** value, size_t* vlen) {
  if (idx == 0)
    return false;
  if (idx <= 61) {
    *name = kStaticNames[idx - 1];
    *nlen = strlen(*name);
    *value = kStaticValues[idx - 1];
    *vlen = strlen(*value);
    return true;
  }
  int di = static_cast<int>(idx - 62);
  if (di < 0 || di >= c->count)
    return false;
  *name = c->dyn[di].name;
  *nlen = strlen(*name);
  *value = c->dyn[di].value;
  *vlen = strlen(*value);
  return true;
}

bool hpack_read_int(const uint8_t* p, size_t len, size_t* pos, int prefix_bits,
                    uint32_t* out) {
  if (*pos >= len)
    return false;
  uint32_t mask = (1u << prefix_bits) - 1;
  uint32_t v = p[(*pos)++] & mask;
  if (v < mask) {
    *out = v;
    return true;
  }
  int shift = 0;
  while (*pos < len) {
    uint8_t b = p[(*pos)++];
    v += static_cast<uint32_t>(b & 0x7f) << shift;
    if ((b & 0x80) == 0) {
      *out = v;
      return true;
    }
    shift += 7;
    if (shift > 28)
      return false;
  }
  return false;
}

bool hpack_read_string(const uint8_t* p, size_t len, size_t* pos,
                       Buffer* out) {
  if (*pos >= len)
    return false;
  bool huff = (p[*pos] & 0x80) != 0;
  uint32_t slen = 0;
  if (!hpack_read_int(p, len, pos, 7, &slen))
    return false;
  if (*pos + slen > len)
    return false;
  const uint8_t* sp = p + *pos;
  *pos += slen;
  if (!huff) {
    buf_append(out, sp, slen);
    return true;
  }
  uint32_t cur = 0;
  int cbits = 0;
  for (uint32_t i = 0; i < slen; i++) {
    uint8_t byte = sp[i];
    for (int b = 7; b >= 0; b--) {
      cur = (cur << 1) | ((byte >> b) & 1);
      cbits++;
      if (cbits > 30)
        return false;
      for (int s = 0; s < 257; s++) {
        if (kHpackHuffTable[s].bits == cbits &&
            kHpackHuffTable[s].code == cur) {
          if (s == 256)
            return false;  // EOS in literal
          uint8_t ch = static_cast<uint8_t>(s);
          buf_append(out, &ch, 1);
          cur = 0;
          cbits = 0;
          break;
        }
      }
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Capture stream state
// ---------------------------------------------------------------------------
struct Stream {
  bool used = false;
  uint32_t id = 0;
  int proto = 0;  // 1 = h1, 2 = h2
  char method[16] = "GET";
  char path[512] = "/";
  int status = 0;
  char ct[96] = {};
  char enc[24] = {};
  int64_t req_clen = -1;
  int64_t resp_clen = -1;
  bool req_chunked = false;
  bool resp_chunked = false;
  bool req_headers_done = false;
  bool resp_headers_done = false;
  bool req_done = false;
  bool resp_done = false;
  bool emitted = false;
  bool streaming_resp = false;
  Buffer req_body;
  Buffer resp_body;
  Buffer hdr_block;  // HTTP/2 header block (HEADERS + CONTINUATION)
  bool hdr_trailer = false;
};

struct H1State {
  int phase = 0;  // 0 start-line, 1 headers, 2 body, 3 chunk-size,
                  // 4 chunk-data, 5 chunk-crlf, 6 chunk-trailers
  int cur_stream = -1;
  int64_t remain = 0;
  Buffer buf;
};

struct SlotState {
  uint64_t key = 0;
  bool valid = false;
  int mode = 0;  // 0 unknown, 1 h1, 2 h2
  HpackCtx hpack[2];
  Stream streams[64];
  H1State h1[2];
  // Direction-separated HTTP/2 reassembly buffers so interleaved client and
  // server fragments never share parser state.
  Buffer h2_pending[2];
  // DIR_H2HDR (0x7f) internal capture records: 6-byte header
  // { u32 stream_id; u8 direction; u8 flags } followed by a header-block
  // fragment.  Fragments accumulate per direction until flag bit 2
  // (END_HEADERS) is seen, matching 0x1dc380 / 0x1dda04.
  Buffer record_pending[2];
  uint32_t record_sid[2] = {};
  uint8_t record_flags[2] = {};
  bool h2_preface_done = false;
  int h2_preface_match = 0;
  uint32_t next_h1_id = 0;
};

const char kH2Preface[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
constexpr int kH2PrefaceLen = 24;

Stream* find_stream(SlotState* s, int proto, uint32_t id) {
  for (auto& st : s->streams) {
    if (st.used && st.proto == proto && st.id == id)
      return &st;
  }
  return nullptr;
}

Stream* alloc_stream(SlotState* s, int proto, uint32_t id) {
  Stream* st = find_stream(s, proto, id);
  if (st)
    return st;
  for (auto& cand : s->streams) {
    if (!cand.used) {
      cand.used = true;
      cand.proto = proto;
      cand.id = id;
      return &cand;
    }
  }
  return nullptr;
}

void stream_reset(Stream* st) {
  buf_free(&st->req_body);
  buf_free(&st->resp_body);
  buf_free(&st->hdr_block);
  *st = Stream {};
}

void slot_reset(SlotState* s) {
  for (auto& st : s->streams) {
    if (st.used)
      stream_reset(&st);
  }
  for (int i = 0; i < 2; i++) {
    hpack_ctx_free(&s->hpack[i]);
    buf_free(&s->h1[i].buf);
  }
  buf_free(&s->h2_pending[0]);
  buf_free(&s->h2_pending[1]);
  buf_free(&s->record_pending[0]);
  buf_free(&s->record_pending[1]);
  s->record_sid[0] = s->record_sid[1] = 0;
  s->record_flags[0] = s->record_flags[1] = 0;
  *s = SlotState {};
}

// ---------------------------------------------------------------------------
// Emission: 0x1de358 JSON framing
// ---------------------------------------------------------------------------
void emit_stream(Stream* st, const char* proto, FeedOutput* out) {
  if (!st || !out || st->emitted)
    return;
  st->emitted = true;

  const uint8_t* body = st->resp_body.data;
  size_t body_len = st->resp_body.len;
  uint8_t* inflated = nullptr;
  uint32_t inflated_len = 0;

  // 0x1de358: gzip/deflate content-encoding + gzip magic -> inflate.
  if ((strstr(st->enc, "gzip") || strstr(st->enc, "deflate")) &&
      st->resp_body.len >= 2) {
    inflated = gzip_inflate(st->resp_body.data, st->resp_body.len, &inflated_len);
    if (inflated) {
      body = inflated;
      body_len = inflated_len;
    }
  }

  const char* method = st->method[0] ? st->method : "-";
  const char* path = st->path[0] ? st->path : "-";
  const char* ct = st->ct;
  const char* enc = st->enc;
  char json[2048];
  int jl = snprintf(
      json, sizeof(json),
      "{\"p\":\"%s\",\"m\":\"%s\",\"path\":\"%s\",\"s\":%d,\"ct\":\"%s\","
      "\"e\":\"%s\",\"sid\":%u,\"rq\":%d,\"rs\":%d,\"bl\":%d}",
      proto, method, path, st->status, ct, enc, st->id,
      static_cast<int>(st->req_body.len), static_cast<int>(st->resp_body.len),
      static_cast<int>(body_len));
  if (jl < 0)
    jl = 0;
  if (jl > 0x3ff)
    jl = 0x3ff;

  out_u32(out, static_cast<uint32_t>(jl));
  out_append(out, json, static_cast<size_t>(jl));
  out_u32(out, static_cast<uint32_t>(body_len));
  out_append(out, body, body_len);

  free(inflated);
}

void maybe_emit(Stream* st, const char* proto, FeedOutput* out) {
  if (!st || !st->used || st->emitted)
    return;
  if (!st->resp_headers_done)
    return;
  if (!st->req_done)
    return;
  if (!st->resp_done && !st->streaming_resp)
    return;
  emit_stream(st, proto, out);
  // Keep the stream object for possible trailers/H2 bookkeeping but free
  // bulky bodies.
  size_t rq = st->req_body.len, rs = st->resp_body.len;
  (void)rq;
  (void)rs;
}

// ---------------------------------------------------------------------------
// Header field application
// ---------------------------------------------------------------------------
bool ieq(const char* a, size_t alen, const char* b) {
  size_t bl = strlen(b);
  if (alen != bl)
    return false;
  for (size_t i = 0; i < alen; i++) {
    char ca = a[i], cb = b[i];
    if (ca >= 'A' && ca <= 'Z')
      ca += 32;
    if (cb >= 'A' && cb <= 'Z')
      cb += 32;
    if (ca != cb)
      return false;
  }
  return true;
}

void copy_cstr(char* dst, size_t cap, const char* src, size_t len) {
  if (cap == 0)
    return;
  if (len >= cap)
    len = cap - 1;
  memcpy(dst, src, len);
  dst[len] = 0;
}

// apply one header; returns nothing. dir: 0 request side, 1 response side.
void apply_header(Stream* st, int dir, const char* name, size_t nlen,
                  const char* value, size_t vlen) {
  char vbuf[1024];
  copy_cstr(vbuf, sizeof(vbuf), value, vlen);
  if (nlen == 7 && memcmp(name, ":method", 7) == 0) {
    copy_cstr(st->method, sizeof(st->method), value, vlen);
  } else if (nlen == 5 && memcmp(name, ":path", 5) == 0) {
    copy_cstr(st->path, sizeof(st->path), value, vlen);
  } else if (nlen == 7 && memcmp(name, ":status", 7) == 0) {
    st->status = atoi(vbuf);
  } else if (ieq(name, nlen, "content-type")) {
    copy_cstr(st->ct, sizeof(st->ct), value, vlen);
  } else if (ieq(name, nlen, "content-encoding")) {
    copy_cstr(st->enc, sizeof(st->enc), value, vlen);
  } else if (ieq(name, nlen, "content-length")) {
    int64_t cl = atoll(vbuf);
    if (cl < 0)
      cl = 0;
    if (dir == 0)
      st->req_clen = cl;
    else
      st->resp_clen = cl;
  } else if (ieq(name, nlen, "transfer-encoding")) {
    if (strstr(vbuf, "chunked") || strstr(vbuf, "Chunked")) {
      if (dir == 0)
        st->req_chunked = true;
      else
        st->resp_chunked = true;
    }
  }
}

bool hpack_decode_block(SlotState* s, int dir, Stream* st,
                        const uint8_t* p, size_t len) {
  size_t pos = 0;
  HpackCtx* ctx = &s->hpack[dir];
  while (pos < len) {
    uint8_t b = p[pos];
    if (b & 0x80) {
      // Indexed header field
      uint32_t idx = 0;
      if (!hpack_read_int(p, len, &pos, 7, &idx))
        return false;
      const char* name;
      const char* value;
      size_t nlen, vlen;
      if (hpack_lookup(ctx, idx, &name, &nlen, &value, &vlen))
        apply_header(st, dir, name, nlen, value, vlen);
    } else if (b & 0x40) {
      // Literal with incremental indexing
      uint32_t idx = 0;
      if (!hpack_read_int(p, len, &pos, 6, &idx))
        return false;
      Buffer name_buf {}, val_buf {};
      const char* name = nullptr;
      size_t nlen = 0;
      if (idx > 0) {
        const char* value;
        size_t vlen;
        if (!hpack_lookup(ctx, idx, &name, &nlen, &value, &vlen))
          return false;
      } else {
        if (!hpack_read_string(p, len, &pos, &name_buf))
          return false;
        name = reinterpret_cast<const char*>(name_buf.data);
        nlen = name_buf.len;
      }
      if (!hpack_read_string(p, len, &pos, &val_buf)) {
        buf_free(&name_buf);
        return false;
      }
      const char* value = reinterpret_cast<const char*>(val_buf.data);
      size_t vlen = val_buf.len;
      char name_copy[256];
      copy_cstr(name_copy, sizeof(name_copy), name, nlen);
      char val_copy[1024];
      copy_cstr(val_copy, sizeof(val_copy), value, vlen);
      hpack_add(ctx, name_copy, strlen(name_copy), val_copy, strlen(val_copy));
      apply_header(st, dir, name_copy, strlen(name_copy), val_copy,
                   strlen(val_copy));
      buf_free(&name_buf);
      buf_free(&val_buf);
      // apply_header used pointers into buffers; already copied above.
    } else if ((b & 0xe0) == 0x20) {
      // Dynamic table size update
      uint32_t sz = 0;
      if (!hpack_read_int(p, len, &pos, 5, &sz))
        return false;
    } else {
      // Literal without indexing / never indexed
      uint32_t idx = 0;
      if (!hpack_read_int(p, len, &pos, 4, &idx))
        return false;
      Buffer name_buf {}, val_buf {};
      const char* name = nullptr;
      size_t nlen = 0;
      if (idx > 0) {
        const char* value;
        size_t vlen;
        if (!hpack_lookup(ctx, idx, &name, &nlen, &value, &vlen))
          return false;
      } else {
        if (!hpack_read_string(p, len, &pos, &name_buf))
          return false;
        name = reinterpret_cast<const char*>(name_buf.data);
        nlen = name_buf.len;
      }
      if (!hpack_read_string(p, len, &pos, &val_buf)) {
        buf_free(&name_buf);
        return false;
      }
      apply_header(st, dir, name, nlen,
                   reinterpret_cast<const char*>(val_buf.data), val_buf.len);
      buf_free(&name_buf);
      buf_free(&val_buf);
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// HTTP/2 frame handling
// ---------------------------------------------------------------------------
void h2_on_headers(SlotState* s, int dir, Stream* st, const uint8_t* payload,
                   size_t plen, uint8_t flags) {
  bool padded = (flags & 0x8) != 0;
  bool priority = (flags & 0x20) != 0;
  size_t off = 0;
  uint8_t pad_len = 0;
  if (padded) {
    if (plen < 1)
      return;
    pad_len = payload[0];
    off = 1;
  }
  if (priority) {
    if (plen < off + 5)
      return;
    off += 5;
  }
  if (off > plen)
    return;
  size_t end = plen;
  if (padded) {
    if (pad_len > plen - off)
      pad_len = static_cast<uint8_t>(plen - off);
    end = plen - pad_len;
  }
  buf_append(&st->hdr_block, payload + off, end - off);

  if (flags & 0x4) {  // END_HEADERS
    bool trailer = st->hdr_trailer;
    if (dir == 0 ? st->req_headers_done : st->resp_headers_done)
      trailer = true;
    hpack_decode_block(s, dir, st, st->hdr_block.data, st->hdr_block.len);
    st->hdr_block.len = 0;
    if (!trailer) {
      if (dir == 0) {
        st->req_headers_done = true;
        if (st->req_clen == 0 || (st->req_clen < 0 && !st->req_chunked)) {
          if (flags & 0x1)
            st->req_done = true;
          else if (st->req_clen == 0)
            st->req_done = true;
          else if (!st->req_chunked) {
            // Requests without body framing usually have END_STREAM; if not,
            // assume no body after headers.
            st->req_done = true;
          }
        }
      } else {
        st->resp_headers_done = true;
        if (st->status >= 100 && st->status < 200)
          st->resp_headers_done = false;  // informational; keep waiting
        bool no_body = (st->status == 204 || st->status == 304 ||
                        strcmp(st->method, "HEAD") == 0);
        if (no_body) {
          st->resp_done = true;
        } else if (st->resp_clen >= 0) {
          if (st->resp_clen == 0)
            st->resp_done = true;
        } else if (!st->resp_chunked) {
          st->streaming_resp = true;
        }
      }
    }
    if (flags & 0x1) {
      if (dir == 0)
        st->req_done = true;
      else
        st->resp_done = true;
    }
  }
}

void h2_on_data(SlotState* s, int dir, Stream* st, const uint8_t* payload,
                size_t plen, uint8_t flags, FeedOutput* out) {
  (void)s;
  bool padded = (flags & 0x8) != 0;
  size_t off = 0;
  size_t end = plen;
  if (padded) {
    if (plen < 1)
      return;
    uint8_t pad = payload[0];
    off = 1;
    if (pad > plen - off)
      pad = static_cast<uint8_t>(plen - off);
    end = plen - pad;
  }
  if (off > end)
    return;
  Buffer* body = dir == 0 ? &st->req_body : &st->resp_body;
  body_append(body, payload + off, end - off);
  if (flags & 0x1)
    (dir == 0 ? st->req_done : st->resp_done) = true;
  if (dir == 1 && st->resp_clen >= 0 &&
      static_cast<int64_t>(st->resp_body.len) >= st->resp_clen)
    st->resp_done = true;
  if (dir == 0 && st->req_clen >= 0 &&
      static_cast<int64_t>(st->req_body.len) >= st->req_clen)
    st->req_done = true;
  if (dir == 1 && st->streaming_resp && st->req_done)
    emit_stream(st, "h2", out);
}

void h2_parse_pending(SlotState* s, int dir, FeedOutput* out) {
  if (dir != 0 && dir != 1)
    dir = 0;
  Buffer* pend = &s->h2_pending[dir];
  while (pend->len >= 9) {
    const uint8_t* h = pend->data;
    uint32_t flen = (static_cast<uint32_t>(h[0]) << 16) |
                    (static_cast<uint32_t>(h[1]) << 8) | h[2];
    uint8_t type = h[3];
    uint8_t flags = h[4];
    uint32_t sid = (static_cast<uint32_t>(h[5] & 0x7f) << 24) |
                   (static_cast<uint32_t>(h[6]) << 16) |
                   (static_cast<uint32_t>(h[7]) << 8) | h[8];
    if (pend->len < 9 + flen)
      break;
    const uint8_t* payload = h + 9;
    if (type == 1 || type == 9) {  // HEADERS / CONTINUATION
      Stream* st = find_stream(s, 2, sid);
      if (!st)
        st = alloc_stream(s, 2, sid);
      if (st)
        h2_on_headers(s, dir, st, payload, flen, flags);
      if (st)
        maybe_emit(st, "h2", out);
    } else if (type == 0) {  // DATA
      Stream* st = find_stream(s, 2, sid);
      if (st)
        h2_on_data(s, dir, st, payload, flen, flags, out);
      if (st)
        maybe_emit(st, "h2", out);
    } else if (type == 3) {  // RST_STREAM
      Stream* st = find_stream(s, 2, sid);
      if (st)
        st->resp_done = st->req_done = true;
    } else if (type == 4) {  // SETTINGS - ignore
    } else if (type == 6) {  // PING - ignore
    } else if (type == 7) {  // GOAWAY
    }
    buf_consume(pend, 9 + flen);
  }
}

// 0x1dc380 - consume a DIR_H2HDR internal capture record:
//   u32 stream_id (LE) | u8 direction (0 client, 1 server) | u8 flags
//   | header-block fragment bytes
// Fragments are accumulated per direction (up to 0x2000 bytes); flag bit 2
// marks the final fragment of the header block, flag bit 0 marks END_STREAM.
// On completion the block is decoded with the direction's HPACK context just
// like a complete HEADERS frame and the accumulator is reset (0x1dda04).
void h2_record_feed(SlotState* s, int fallback_dir, const uint8_t* data,
                    int len, FeedOutput* out) {
  if (!s || !data || len < 6)
    return;
  uint32_t sid = static_cast<uint32_t>(data[0]) |
                 (static_cast<uint32_t>(data[1]) << 8) |
                 (static_cast<uint32_t>(data[2]) << 16) |
                 (static_cast<uint32_t>(data[3]) << 24);
  int dir = data[4] != 0 ? 1 : 0;
  if (fallback_dir != 0 && fallback_dir != 1)
    fallback_dir = dir;
  uint8_t flags = data[5];
  const uint8_t* payload = data + 6;
  size_t plen = static_cast<size_t>(len - 6);
  Buffer* acc = &s->record_pending[dir];
  if (acc->len == 0) {
    s->record_sid[dir] = sid;
    s->record_flags[dir] = 0;
  } else if (s->record_sid[dir] != sid) {
    // New stream before the previous block completed: drop the stale block.
    acc->len = 0;
    s->record_sid[dir] = sid;
    s->record_flags[dir] = 0;
  }
  s->record_flags[dir] |= flags;
  size_t room = 0x2000 - acc->len;
  size_t take = plen < room ? plen : room;
  buf_append(acc, payload, take);
  if ((s->record_flags[dir] & 0x4) != 0) {
    uint32_t block_sid = s->record_sid[dir];
    Stream* st = find_stream(s, 2, block_sid);
    if (!st)
      st = alloc_stream(s, 2, block_sid);
    if (st) {
      h2_on_headers(s, dir, st, acc->data, acc->len,
                    static_cast<uint8_t>((s->record_flags[dir] & 0x1) | 0x4));
      maybe_emit(st, "h2", out);
    }
    acc->len = 0;
    s->record_sid[dir] = 0;
    s->record_flags[dir] = 0;
  }
}

// ---------------------------------------------------------------------------
// HTTP/1.x parser
// ---------------------------------------------------------------------------
Stream* h1_bind_request(SlotState* s) {
  Stream* st = alloc_stream(s, 1, ++s->next_h1_id);
  return st;
}

Stream* h1_find_response_stream(SlotState* s) {
  for (auto& st : s->streams) {
    if (st.used && st.proto == 1 && !st.resp_headers_done)
      return &st;
  }
  return nullptr;
}

void h1_parse_headers(Stream* st, int dir, const char* block, size_t len) {
  size_t pos = 0;
  while (pos < len) {
    size_t end = pos;
    while (end < len && block[end] != '\n')
      end++;
    size_t line_len = end - pos;
    if (line_len > 0 && block[end - 1] == '\r')
      line_len--;
    const char* line = block + pos;
    const char* colon = static_cast<const char*>(
        memchr(line, ':', line_len));
    if (colon) {
      const char* name = line;
      size_t nlen = static_cast<size_t>(colon - line);
      const char* val = colon + 1;
      size_t vlen = line_len - nlen - 1;
      while (vlen > 0 && (*val == ' ' || *val == '\t')) {
        val++;
        vlen--;
      }
      while (vlen > 0 && (val[vlen - 1] == ' ' || val[vlen - 1] == '\t'))
        vlen--;
      apply_header(st, dir, name, nlen, val, vlen);
    }
    pos = (end < len) ? end + 1 : len;
  }
}

void h1_process(SlotState* s, int dir, FeedOutput* out) {
  H1State* h = &s->h1[dir];
  for (;;) {
    if (h->buf.len == 0)
      return;
    if (h->phase == 0) {
      // find end of start line
      const uint8_t* nl = static_cast<const uint8_t*>(
          memchr(h->buf.data, '\n', h->buf.len));
      if (!nl)
        return;
      size_t line_len = static_cast<size_t>(nl - h->buf.data);
      if (line_len > 0 && h->buf.data[line_len - 1] == '\r')
        line_len--;
      char line[1024];
      copy_cstr(line, sizeof(line),
                reinterpret_cast<const char*>(h->buf.data), line_len);
      buf_consume(&h->buf, static_cast<size_t>(nl - h->buf.data) + 1);
      if (line[0] == '\0')
        continue;  // stray CRLF
      Stream* st = nullptr;
      if (dir == 0) {
        char method[16] = "GET", path[512] = "/";
        const char* sp1 = strchr(line, ' ');
        if (sp1) {
          copy_cstr(method, sizeof(method), line,
                    static_cast<size_t>(sp1 - line));
          const char* p = sp1 + 1;
          const char* sp2 = strchr(p, ' ');
          size_t plen = sp2 ? static_cast<size_t>(sp2 - p) : strlen(p);
          copy_cstr(path, sizeof(path), p, plen);
        }
        st = h1_bind_request(s);
        if (!st)
          return;
        copy_cstr(st->method, sizeof(st->method), method, strlen(method));
        copy_cstr(st->path, sizeof(st->path), path, strlen(path));
        st->id = s->next_h1_id;
      } else {
        if (strncmp(line, "HTTP/", 5) == 0) {
          const char* sp = strchr(line, ' ');
          int status = sp ? atoi(sp + 1) : 0;
          st = h1_find_response_stream(s);
          if (!st)
            st = alloc_stream(s, 1, s->next_h1_id + 1);
          if (!st)
            return;
          if (st->status == 0)
            st->status = status;
        } else {
          // Not a response line; drop the line.
          continue;
        }
      }
      h->cur_stream = static_cast<int>(st - s->streams);
      h->phase = 1;
      continue;
    }
    if (h->phase == 1) {
      // locate \r\n\r\n or \n\n
      size_t hdr_end = 0;
      bool found = false;
      for (size_t i = 0; i + 1 < h->buf.len; i++) {
        if (h->buf.data[i] == '\n') {
          if (h->buf.data[i + 1] == '\n') {
            hdr_end = i + 2;
            found = true;
            break;
          }
          if (i + 2 < h->buf.len && h->buf.data[i + 1] == '\r' &&
              h->buf.data[i + 2] == '\n') {
            hdr_end = i + 3;
            found = true;
            break;
          }
        }
      }
      if (!found)
        return;
      Stream* st = &s->streams[h->cur_stream];
      // header block excludes the terminating empty line
      size_t body_off = hdr_end;
      size_t hdr_len = hdr_end;
      while (hdr_len > 0 && (h->buf.data[hdr_len - 1] == '\n' ||
                             h->buf.data[hdr_len - 1] == '\r'))
        hdr_len--;
      h1_parse_headers(st, dir, reinterpret_cast<const char*>(h->buf.data),
                       hdr_len);
      buf_consume(&h->buf, body_off);
      if (dir == 0) {
        st->req_headers_done = true;
        if (st->req_chunked) {
          h->phase = 3;
        } else if (st->req_clen >= 0) {
          h->remain = st->req_clen;
          if (h->remain == 0) {
            st->req_done = true;
            h->phase = 0;
          } else {
            h->phase = 2;
          }
        } else {
          st->req_done = true;
          h->phase = 0;
        }
      } else {
        st->resp_headers_done = true;
        bool no_body = (st->status >= 100 && st->status < 200) ||
                       st->status == 204 || st->status == 304 ||
                       strcmp(st->method, "HEAD") == 0;
        if (no_body) {
          st->resp_done = true;
          h->phase = 0;
        } else if (st->resp_chunked) {
          h->phase = 3;
        } else if (st->resp_clen >= 0) {
          h->remain = st->resp_clen;
          if (h->remain == 0) {
            st->resp_done = true;
            h->phase = 0;
          } else {
            h->phase = 2;
          }
        } else {
          st->streaming_resp = true;
          h->phase = 2;
        }
        maybe_emit(st, "h1", out);
      }
      continue;
    }
    Stream* st = &s->streams[h->cur_stream];
    if (h->phase == 2) {
      Buffer* body = dir == 0 ? &st->req_body : &st->resp_body;
      int64_t clen = dir == 0 ? st->req_clen : st->resp_clen;
      if (clen >= 0) {
        if (h->remain < 0)
          h->remain = clen - static_cast<int64_t>(body->len);
        size_t take = h->buf.len;
        if (static_cast<int64_t>(take) > h->remain)
          take = static_cast<size_t>(h->remain);
        body_append(body, h->buf.data, take);
        buf_consume(&h->buf, take);
        h->remain -= static_cast<int64_t>(take);
        if (h->remain <= 0) {
          if (dir == 0)
            st->req_done = true;
          else
            st->resp_done = true;
          h->phase = 0;
          maybe_emit(st, "h1", out);
        }
        continue;
      }
      if (st->streaming_resp && dir == 1) {
        body_append(body, h->buf.data, h->buf.len);
        buf_consume(&h->buf, h->buf.len);
        if (st->req_done)
          emit_stream(st, "h1", out);
        return;
      }
      // no framed body: consume what is present
      if (dir == 0)
        st->req_done = true;
      else
        st->resp_done = true;
      body_append(body, h->buf.data, h->buf.len);
      buf_consume(&h->buf, h->buf.len);
      h->phase = 0;
      maybe_emit(st, "h1", out);
      continue;
    }
    if (h->phase == 3) {
      // chunk size line
      const uint8_t* nl = static_cast<const uint8_t*>(
          memchr(h->buf.data, '\n', h->buf.len));
      if (!nl)
        return;
      size_t line_len = static_cast<size_t>(nl - h->buf.data);
      if (line_len > 0 && h->buf.data[line_len - 1] == '\r')
        line_len--;
      char line[64];
      copy_cstr(line, sizeof(line),
                reinterpret_cast<const char*>(h->buf.data), line_len);
      buf_consume(&h->buf, static_cast<size_t>(nl - h->buf.data) + 1);
      char* semi = strchr(line, ';');
      if (semi)
        *semi = 0;
      long chunk = strtol(line, nullptr, 16);
      if (chunk <= 0) {
        h->phase = 6;  // trailers until blank line
      } else {
        h->remain = chunk;
        h->phase = 4;
      }
      continue;
    }
    if (h->phase == 4) {
      if (h->buf.len == 0)
        return;
      Buffer* body = dir == 0 ? &st->req_body : &st->resp_body;
      size_t take = h->buf.len;
      if (static_cast<int64_t>(take) > h->remain)
        take = static_cast<size_t>(h->remain);
      body_append(body, h->buf.data, take);
      buf_consume(&h->buf, take);
      h->remain -= static_cast<int64_t>(take);
      if (h->remain <= 0)
        h->phase = 5;
      continue;
    }
    if (h->phase == 5) {
      if (h->buf.len < 2) {
        if (h->buf.len == 1 && h->buf.data[0] != '\n')
          return;
        if (h->buf.len == 0)
          return;
      }
      if (h->buf.len >= 2 && h->buf.data[0] == '\r' &&
          h->buf.data[1] == '\n') {
        buf_consume(&h->buf, 2);
      } else if (h->buf.len >= 1 && h->buf.data[0] == '\n') {
        buf_consume(&h->buf, 1);
      } else if (h->buf.len < 2) {
        return;
      } else {
        buf_consume(&h->buf, 1);  // tolerate malformed terminator
      }
      h->phase = 3;
      continue;
    }
    if (h->phase == 6) {
      // trailers terminated by empty line
      const uint8_t* nl = static_cast<const uint8_t*>(
          memchr(h->buf.data, '\n', h->buf.len));
      if (!nl)
        return;
      size_t line_len = static_cast<size_t>(nl - h->buf.data);
      bool empty = line_len <= 1;
      buf_consume(&h->buf, static_cast<size_t>(nl - h->buf.data) + 1);
      if (empty) {
        if (dir == 0)
          st->req_done = true;
        else
          st->resp_done = true;
        h->phase = 0;
        maybe_emit(st, "h1", out);
      }
      continue;
    }
  }
}

// ---------------------------------------------------------------------------
// Slot dispatch (0x1dbfcc selects one of 16 slots by session key)
// ---------------------------------------------------------------------------
SlotState* slot_state(DecoderSlot* slot) {
  SlotState* s = nullptr;
  memcpy(&s, slot->raw, sizeof(s));
  return s;
}

void slot_set_state(DecoderSlot* slot, SlotState* s) {
  memset(slot->raw, 0, sizeof(slot->raw));
  memcpy(slot->raw, &s, sizeof(s));
}

SlotState* get_slot_for_key(DecoderSlot* slots, uint64_t key) {
  int free_idx = -1;
  for (int i = 0; i < 16; i++) {
    SlotState* s = slot_state(&slots[i]);
    if (s && s->key == key && s->valid)
      return s;
    if (!s && free_idx < 0)
      free_idx = i;
  }
  if (free_idx < 0) {
    // All 16 slots busy: recycle the first one.
    free_idx = 0;
    SlotState* old = slot_state(&slots[0]);
    if (old)
      slot_reset(old);
  }
  SlotState* s = static_cast<SlotState*>(calloc(1, sizeof(SlotState)));
  if (!s)
    return nullptr;
  s->key = key;
  s->valid = true;
  slot_set_state(&slots[free_idx], s);
  return s;
}

}  // namespace

void decoder_slot_release(DecoderSlot* slot) {
  if (!slot)
    return;
  SlotState* s = slot_state(slot);
  if (s) {
    slot_reset(s);
    free(s);
  }
  memset(slot->raw, 0, sizeof(slot->raw));
}

void decoder_feed_impl(CaptureDecoder* decoder, uint64_t session_key,
                       int direction, const uint8_t* data, int len,
                       uint64_t extra, FeedOutput* out) {
  (void)extra;
  if (!out)
    return;
  if (!decoder || !decoder->slots || !data || len < 1)
    return;

  SlotState* s = get_slot_for_key(decoder->slots, session_key);
  if (!s)
    return;

  if (direction == 0x7f) {
    // DIR_H2HDR internal capture records: 6-byte record header + HPACK block
    // fragment (0x1dc380), accumulated per direction until END_HEADERS.
    h2_record_feed(s, 0x7f, data, len, out);
    return;
  }
  if (direction != 0 && direction != 1)
    return;

  // Sniff protocol on first client bytes: accumulate until the 24-byte
  // HTTP/2 connection preface either matches fully or diverges.
  if (direction == 0 && s->mode == 0) {
    Buffer* pend = &s->h2_pending[0];
    buf_append(pend, data, static_cast<size_t>(len));
    size_t n = pend->len;
    if (n > static_cast<size_t>(kH2PrefaceLen))
      n = kH2PrefaceLen;
    bool match = memcmp(pend->data, kH2Preface, n) == 0;
    if (match && pend->len >= static_cast<size_t>(kH2PrefaceLen)) {
      s->mode = 2;
      s->h2_preface_done = true;
      buf_consume(pend, kH2PrefaceLen);
      h2_parse_pending(s, direction, out);
      return;
    }
    if (match)
      return;  // still could be a split preface
    // Not HTTP/2: replay the accumulated bytes through the HTTP/1 parser.
    s->mode = 1;
    buf_append(&s->h1[0].buf, pend->data, pend->len);
    pend->len = 0;
    h1_process(s, 0, out);
    return;
  }

  if (s->mode == 2) {
    buf_append(&s->h2_pending[direction], data, static_cast<size_t>(len));
    h2_parse_pending(s, direction, out);
    return;
  }

  if (s->mode == 0) {
    // Server bytes before any client bytes: HTTP/1 response line, or an
    // HTTP/2 frame when no preface was observed.
    if (len >= 9 && strncmp(reinterpret_cast<const char*>(data), "HTTP/", 5) != 0) {
      uint32_t flen = (static_cast<uint32_t>(data[0]) << 16) |
                      (static_cast<uint32_t>(data[1]) << 8) | data[2];
      if (data[3] <= 9 && flen < 0x100000) {
        s->mode = 2;
        s->h2_preface_done = true;
        buf_append(&s->h2_pending[direction], data, static_cast<size_t>(len));
        h2_parse_pending(s, direction, out);
        return;
      }
    }
    s->mode = 1;
  }

  // HTTP/1.x
  if (s->mode == 1) {
    buf_append(&s->h1[direction].buf, data, static_cast<size_t>(len));
    h1_process(s, direction, out);
  }
}

}  // namespace desk
