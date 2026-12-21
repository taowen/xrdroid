#include "common/android/dex.h"

#include <cstring>
#include <stdexcept>

namespace venture::android::dex {
namespace {
[[noreturn]] void malformed() { throw std::runtime_error("Not a dex file."); }
struct Reader {
  std::span<const std::uint8_t> bytes;
  std::uint32_t u32(std::uint64_t at) const {
    if (at + 4 > bytes.size()) malformed();
    std::uint32_t value;
    std::memcpy(&value, bytes.data() + at, 4);
    return value;
  }
  std::uint16_t u16(std::uint64_t at) const {
    if (at + 2 > bytes.size()) malformed();
    std::uint16_t value;
    std::memcpy(&value, bytes.data() + at, 2);
    return value;
  }
  std::uint32_t uleb(std::size_t& pos) const {
    std::uint32_t value = 0;
    for (unsigned shift = 0; shift <= 28; shift += 7) {
      if (pos >= bytes.size()) malformed();
      const unsigned byte = bytes[pos++];
      if (shift == 28 && byte > 15) malformed();
      value |= (byte & 127) << shift;
      if (!(byte & 128)) return value;
    }
    malformed();
  }
  // A string_data_item: ULEB128 UTF-16 length, then MUTF-8 bytes up to NUL.
  std::string string(std::uint32_t index, std::uint32_t ids, std::uint32_t count) const {
    if (index >= count) malformed();
    std::size_t at = u32(ids + std::uint64_t(index) * 4);
    uleb(at);
    if (at >= bytes.size()) malformed();
    const auto *begin = reinterpret_cast<const char *>(bytes.data() + at);
    const auto length = strnlen(begin, bytes.size() - at);
    if (length == bytes.size() - at) malformed();
    // DEX uses two three-byte surrogate units for supplementary characters.
    // Manifest and JNI names use UTF-8 scalars. Normalize both class and
    // superclass names here, before the cross-DEX hierarchy is indexed.
    std::string result(begin, length);
    if (result.find('\xed') == std::string::npos) return result;
    std::size_t dst = 0;
    for (std::size_t src = 0; src < length;) {
      const auto* p = bytes.data() + at + src;
      if (length - src >= 6 && p[0] == 0xed && (p[1] & 0xf0) == 0xa0 && (p[2] & 0xc0) == 0x80 &&
          p[3] == 0xed && (p[4] & 0xf0) == 0xb0 && (p[5] & 0xc0) == 0x80) {
        const auto cp = 0x10000u + ((p[1] & 15u) << 16) + ((p[2] & 63u) << 10) +
                        ((p[4] & 15u) << 6) + (p[5] & 63u);
        result[dst++] = char(0xf0 | (cp >> 18));
        result[dst++] = char(0x80 | ((cp >> 12) & 63));
        result[dst++] = char(0x80 | ((cp >> 6) & 63));
        result[dst++] = char(0x80 | (cp & 63));
        src += 6;
      } else {
        result[dst++] = begin[src++];
      }
    }
    result.resize(dst);
    return result;
  }
  std::string type(std::uint32_t index) const {
    if (index >= u32(0x40)) malformed();
    return string(u32(u32(0x44) + std::uint64_t(index) * 4), u32(0x3c), u32(0x38));
  }
  // Match only callbacks actually overridden by XrComponentLoader. Never
  // change overloads with the same name, direct methods, or bytecode.
  bool callback(ComponentKind kind, std::uint32_t owner, std::uint32_t method) const {
    const auto id = u32(0x5c) + std::uint64_t(method) * 8;
    if (u16(id) != owner) malformed();
    const auto name = string(u32(id + 4), u32(0x3c), u32(0x38));
    switch (kind) {
      case ComponentKind::application:
        if (name != "getBaseContext" && name != "attachBaseContext") return false;
        break;
      case ComponentKind::activity:
        if (name != "startActivityForResult" && name != "onNewIntent" && name != "attachBaseContext") return false;
        break;
      case ComponentKind::receiver:
        if (name != "onReceive") return false;
        break;
      case ComponentKind::service:
        if (name != "attachBaseContext" && name != "onStartCommand" && name != "onBind" &&
            name != "onUnbind" && name != "onRebind" && name != "onTaskRemoved") return false;
        break;
    }
    const auto index = u16(id + 2);
    if (index >= u32(0x48)) malformed();
    const auto proto = u32(0x4c) + std::uint64_t(index) * 12;
    const std::uint64_t params = u32(proto + 8);
    if (name == "getBaseContext")
      return !params && type(u32(proto + 4)) == "Landroid/content/Context;";
    if (!params) return false;
    const auto result = type(u32(proto + 4));
    if (name == "onStartCommand")
      return result == "I" && u32(params) == 3 && type(u16(params + 4)) == "Landroid/content/Intent;" &&
             type(u16(params + 6)) == "I" && type(u16(params + 8)) == "I";
    if (name == "onBind" || name == "onUnbind" || name == "onRebind" || name == "onTaskRemoved")
      return result == (name == "onBind" ? "Landroid/os/IBinder;" : name == "onUnbind" ? "Z" : "V") &&
             u32(params) == 1 && type(u16(params + 4)) == "Landroid/content/Intent;";
    if (result != "V") return false;
    if (name == "onReceive")
      return u32(params) == 2 && type(u16(params + 4)) == "Landroid/content/Context;" &&
             type(u16(params + 6)) == "Landroid/content/Intent;";
    if (name == "attachBaseContext")
      return u32(params) == 1 && type(u16(params + 4)) == "Landroid/content/Context;";
    if (name == "onNewIntent")
      return (u32(params) == 1 || (u32(params) == 2 && type(u16(params + 6)) == "Landroid/app/ComponentCaller;")) &&
             type(u16(params + 4)) == "Landroid/content/Intent;";
    return u32(params) == 3 && type(u16(params + 4)) == "Landroid/content/Intent;" &&
           type(u16(params + 6)) == "I" && type(u16(params + 8)) == "Landroid/os/Bundle;";
  }
};

std::size_t allow_callbacks(const Reader& r, std::span<std::uint8_t> bytes,
                            ComponentKind kind, std::uint32_t owner, std::size_t pos) {
  if (!pos) return 0;
  const auto statics = r.uleb(pos);
  const auto fields = r.uleb(pos);
  const auto direct = r.uleb(pos);
  const auto methods = r.uleb(pos);
  if (std::uint64_t(statics) + fields > r.u32(0x50) ||
      std::uint64_t(direct) + methods > r.u32(0x58)) malformed();
  for (std::uint64_t i = 0; i < std::uint64_t(statics) + fields; ++i) {
    r.uleb(pos);
    r.uleb(pos);
  }
  for (std::uint32_t i = 0; i < direct; ++i) {
    r.uleb(pos);
    r.uleb(pos);
    r.uleb(pos);
  }
  std::uint64_t index = 0;
  std::size_t changed = 0;
  for (std::uint32_t i = 0; i < methods; ++i) {
    index += r.uleb(pos);
    if (index >= r.u32(0x58)) malformed();
    const auto access = pos;
    const auto flags = r.uleb(pos);
    r.uleb(pos);  // code_off
    if ((flags & 0x10) && r.callback(kind, owner, static_cast<std::uint32_t>(index))) {
      bytes[access] &= ~0x10;  // ACC_FINAL is in the first byte, ULEB width unchanged.
      ++changed;
    }
  }
  return changed;
}
}  // namespace

std::size_t allow_component_subclasses(std::span<std::uint8_t> bytes,
                                        const ComponentTypes& descriptors,
                                        const ComponentTypes& hierarchy) {
  const Reader r{bytes};
  // Only the classic standalone DEX layout. Never edit a container or compact dex.
  if (bytes.size() < 0x70 || std::memcmp(bytes.data(), "dex\n", 4) ||
      r.u32(0x24) != 0x70 || r.u32(0x20) != bytes.size() || r.u32(0x28) != 0x12345678) return 0;
  const auto count = r.u32(0x60), defs = r.u32(0x64);
  if (defs < 0x70 || defs > bytes.size() || count > (bytes.size() - defs) / 32) malformed();
  std::size_t changed = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto item = defs + std::uint64_t(i) * 32;
    constexpr unsigned kFinal = 0x10;
    const auto owner = r.u32(item);
    const auto type = r.type(owner);
    auto it = hierarchy.find(type);
    if (it == hierarchy.end()) continue;
    if ((r.u32(item + 4) & kFinal) && descriptors.contains(type)) {
      bytes[item + 4] &= ~kFinal;
      ++changed;
    }
    changed += allow_callbacks(r, bytes, it->second, owner, r.u32(item + 24));
  }
  return changed;
}

std::vector<std::pair<std::string, std::string>> class_parents(std::span<const std::uint8_t> dex) {
  const Reader r{dex};
  if (dex.size() < 0x70 || std::memcmp(dex.data(), "dex\n", 4) != 0) malformed();
  const auto string_count = r.u32(0x38), string_ids = r.u32(0x3c);
  const auto type_count = r.u32(0x40), type_ids = r.u32(0x44);
  const auto class_count = r.u32(0x60), class_defs = r.u32(0x64);
  if (class_defs > dex.size() || class_count > (dex.size() - class_defs) / 32) malformed();
  auto type_name = [&](std::uint32_t type) {
    if (type >= type_count) malformed();
    return r.string(r.u32(type_ids + std::uint64_t(type) * 4), string_ids, string_count);
  };
  std::vector<std::pair<std::string, std::string>> out;
  out.reserve(class_count);
  for (std::uint32_t i = 0; i < class_count; ++i) {
    const auto item = class_defs + std::uint64_t(i) * 32;  // class_def_item: class_idx, access_flags, superclass_idx
    const auto parent = r.u32(item + 8);
    out.emplace_back(type_name(r.u32(item)), parent == 0xffffffffu ? std::string() : type_name(parent));
  }
  return out;
}

std::vector<std::string> classes(std::span<const std::uint8_t> dex) {
  std::vector<std::string> out;
  for (auto& entry : class_parents(dex)) out.push_back(std::move(entry.first));
  return out;
}
}  // namespace venture::android::dex
