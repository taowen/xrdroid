#include "hle/ovrplatform/local_store.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif
#if defined(__linux__)
#include <dlfcn.h>
#endif

#include "common/environment.h"
#include "common/log.h"
#include "common/meta/store.h"
#include "common/paths.h"
#include "hle/ovrplatform/session.h"

// The Quest platform store half of the HLE: entitlements, products, purchases
// and the SKU inventory that backs them. Only local answers are created here,
// so the signed-in Meta account is still used for identity and User Proof.
namespace venture::ovrplatform {
namespace {
constexpr std::uint64_t kGrantTime = 1600000000;      // 2020-09-13
constexpr std::uint64_t kExpirationTime = 4102444800; // 2100-01-01
constexpr std::int32_t kDurable = 1;                  // ovrProductType_Durable
constexpr std::size_t kMaxSkusPerRequest = 4096;

std::string setting(const char* property, const char* environment_name) {
#ifdef __ANDROID__
  char value[PROP_VALUE_MAX] = {};
  if (__system_property_get(property, value) > 0) return value;
#endif
  if (const char* value = environment::getenv(environment_name); value && *value)
    return value;
  return {};
}

// A title that only inspects viewer purchases without ever naming its SKUs can
// be served without a rebuild by pinning the list:
//   adb shell setprop debug.arctrl.quest.owned_skus "sku_a,sku_b"
std::vector<std::string> configured_skus() {
  std::vector<std::string> skus;
  const auto value = setting("debug.arctrl.quest.owned_skus",
                             "VENTURE_QUEST_OWNED_SKUS");
  std::string current;
  for (const char c : value) {
    if (c == ',') {
      if (!current.empty()) {
        skus.push_back(std::move(current));
        current.clear();
      }
    } else if (c != ' ' && c != '\t') {
      current.push_back(c);
    }
  }
  if (!current.empty()) skus.push_back(std::move(current));
  return skus;
}

std::uint64_t hash64(std::string_view value) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char c : value) {
    hash ^= c;
    hash *= 1099511628211ULL;
  }
  return hash;
}

Model product_model(const std::string& sku) {
  Model price{"Price",
              {{"AmountInHundredths", std::uint32_t{0}},
               {"Currency", std::string{"USD"}},
               {"Formatted", std::string{"$0.00"}}}};
  return {"Product",
          {{"SKU", sku},
           {"Name", sku},
           {"Description", sku},
           {"ShortDescription", std::string{}},
           {"FormattedPrice", std::string{"$0.00"}},
           {"Price", std::make_shared<const Model>(std::move(price))},
           {"IconUrl", std::string{}},
           {"CoverUrl", std::string{}},
           {"Type", kDurable}}};
}

Model purchase_model(const std::string& sku) {
  const auto raw = hash64(sku);
  const auto id = std::to_string(raw);
  return {"Purchase",
          {{"PurchaseID", raw},
           {"PurchaseStrID", id},
           {"GrantTime", kGrantTime},
           {"ExpirationTime", kExpirationTime},
           {"DeveloperPayload", std::string{}},
           {"ReportingId", id},
           {"SKU", sku},
           {"Type", kDurable}}};
}

// ---------------------------------------------------------------------------
// Store-item discovery.
//
// Some titles never hand their catalogue to GetProductsBySKU: they ask with
// count=0 and then compare the SKUs they read back from GetViewerPurchases
// against names baked into their own native library. With no store to ask, the
// only source of truth left is the guest binary itself. Only libraries that
// actually talk to the platform are inspected (they reference ovr_IAP_*), only
// plausible item names are harvested, and this only runs when the app has
// declared no SKU of its own.
// ---------------------------------------------------------------------------
#if defined(__linux__)
constexpr std::size_t kMinSkuLength = 6;
constexpr std::size_t kMaxSkuLength = 48;
constexpr std::size_t kMaxScanFileBytes = 32u * 1024u * 1024u;
constexpr std::size_t kMaxScanFiles = 8;
constexpr std::size_t kMaxDiscoveredSkus = 32;

bool sku_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

bool looks_like_sku(const std::string& value) {
  if (value.find('_') == std::string::npos ||
      value.find("__") != std::string::npos)
    return false;
  if (value.front() == '_' || value.back() == '_') return false;
  bool has_letter = false;
  for (const char c : value)
    if (c >= 'a' && c <= 'z') {
      has_letter = true;
      break;
    }
  if (!has_letter) return false;
  static const char* const prefixes[] = {
      "android_", "java_",   "jni_",    "native_", "lib_",    "gl_",     "egl_",
      "vk_",      "xr_",     "ovr_",    "malloc_", "pthread_", "png_",   "clock_",
      "inet_",    "swr_",    "av_",     "avcodec_", "ff_",    "sys_",    "std_",
  };
  for (const char* prefix : prefixes)
    if (value.rfind(prefix, 0) == 0) return false;
  return true;
}

// A real store item normally carries the title's own branding, so a candidate
// with a segment that also appears in the guest package name is far more
// trustworthy than a linker symbol that happened to look alike.
bool relates_to_package(const std::string& candidate,
                        const std::string& package_name) {
  if (package_name.empty()) return false;
  std::string haystack = package_name;
  for (char& c : haystack)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  std::size_t begin = 0;
  while (begin < candidate.size()) {
    std::size_t end = candidate.find('_', begin);
    if (end == std::string::npos) end = candidate.size();
    const std::size_t length = end - begin;
    if (length >= 3 &&
        haystack.find(candidate.substr(begin, length)) != std::string::npos)
      return true;
    begin = end + 1;
  }
  return false;
}

void harvest_skus(const std::string& data, std::map<std::string, int>& counts) {
  const std::size_t size = data.size();
  std::size_t index = 0;
  while (index < size) {
    if (!sku_char(static_cast<unsigned char>(data[index]))) {
      ++index;
      continue;
    }
    const std::size_t begin = index;
    while (index < size && sku_char(static_cast<unsigned char>(data[index])))
      ++index;
    const std::size_t length = index - begin;
    if (length < kMinSkuLength || length > kMaxSkuLength) continue;
    auto candidate = data.substr(begin, length);
    if (looks_like_sku(candidate)) ++counts[candidate];
  }
}

std::string read_file(const std::string& path, std::size_t limit) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return {};
  const auto end = file.tellg();
  if (end <= 0 || static_cast<std::uintmax_t>(end) > limit) return {};
  std::string data(static_cast<std::size_t>(end), '\0');
  file.seekg(0);
  if (!file.read(data.data(), static_cast<std::streamsize>(data.size())))
    return {};
  return data;
}

// Every game shared object currently mapped into this process, minus system
// libraries, Venture's own libraries, and the OVR loader forwarding shim.
std::vector<std::string> guest_libraries() {
  std::vector<std::string> paths;
  std::string self_path;
  Dl_info self{};
  if (dladdr(reinterpret_cast<void*>(&guest_libraries), &self) != 0 &&
      self.dli_fname != nullptr)
    self_path = self.dli_fname;
  std::ifstream maps("/proc/self/maps");
  std::string line;
  while (std::getline(maps, line)) {
    const auto start = line.find('/');
    if (start == std::string::npos) continue;
    std::string path = line.substr(start);
    while (!path.empty() &&
           (path.back() == ' ' || path.back() == '\r' || path.back() == '\n'))
      path.pop_back();
    static constexpr std::string_view kDeleted = " (deleted)";
    if (path.size() > kDeleted.size() &&
        path.compare(path.size() - kDeleted.size(), kDeleted.size(), kDeleted) ==
            0)
      path.resize(path.size() - kDeleted.size());
    if (path.size() <= 3 || path.compare(path.size() - 3, 3, ".so") != 0)
      continue;
    if (path.starts_with("/system/") || path.starts_with("/apex/") ||
        path.starts_with("/vendor/") || path.starts_with("/product/") ||
        path.starts_with("/system_ext/"))
      continue;
    if (!self_path.empty() && path == self_path) continue;
    const auto slash = path.rfind('/');
    const std::string name =
        slash == std::string::npos ? path : path.substr(slash + 1);
    if (name == "libovrplatformloader.so" || name.starts_with("libventure"))
      continue;
    if (std::find(paths.begin(), paths.end(), path) == paths.end())
      paths.push_back(std::move(path));
  }
  return paths;
}

struct Discovery {
  std::vector<std::string> skus;
  std::size_t libraries = 0;
};

Discovery discover_guest_skus(const std::string& package) {
  std::map<std::string, int> counts;
  std::size_t scanned = 0;
  for (const auto& path : guest_libraries()) {
    if (scanned >= kMaxScanFiles) break;
    auto data = read_file(path, kMaxScanFileBytes);
    if (data.empty()) continue;
    if (data.find("ovr_IAP_") == std::string::npos &&
        data.find("ovr_Entitlement_") == std::string::npos)
      continue;
    ++scanned;
    harvest_skus(data, counts);
  }
  std::vector<std::pair<std::string, int>> ranked(counts.begin(), counts.end());
  std::sort(ranked.begin(), ranked.end(),
            [](const auto& left, const auto& right) {
              if (left.second != right.second)
                return left.second > right.second;
              return left.first < right.first;
            });
  bool has_correlated = false;
  for (const auto& item : ranked)
    if (relates_to_package(item.first, package)) {
      has_correlated = true;
      break;
    }
  Discovery result;
  result.libraries = scanned;
  for (const auto& item : ranked) {
    if (result.skus.size() >= kMaxDiscoveredSkus) break;
    if (has_correlated && !relates_to_package(item.first, package)) continue;
    result.skus.push_back(item.first);
  }
  return result;
}
#endif

Result answer(Model model) { return {{}, {}, {}, std::move(model)}; }

template <class T>
const T* argument(const RequestArgs& args, std::size_t index) {
  return index < args.values.size() ? std::get_if<T>(&args.values[index])
                                    : nullptr;
}

class LocalStore {
 public:
  explicit LocalStore(AppIdentity app) : app_(std::move(app)) {}

  std::vector<std::string> owned() {
    std::lock_guard lock(mutex_);
    seed_locked();
    if (owned_.empty()) discover_locked();
    return owned_;
  }

  void own(std::string_view sku) {
    if (sku.empty()) return;
    std::lock_guard lock(mutex_);
    seed_locked();
    add_locked(std::string(sku));
  }

  // Consumables leave the owned set once the app consumes them, matching the
  // store semantics a title expects when it re-queries GetViewerPurchases.
  void forget(std::string_view sku) {
    if (sku.empty()) return;
    std::lock_guard lock(mutex_);
    seed_locked();
    std::erase(owned_, sku);
  }

 private:
  void seed_locked() {
    if (seeded_) return;
    seeded_ = true;
    for (const auto& sku : configured_skus()) add_locked(sku);
  }

  void add_locked(std::string sku) {
    if (sku.empty()) return;
    if (std::find(owned_.begin(), owned_.end(), sku) != owned_.end()) return;
    owned_.push_back(std::move(sku));
  }

  void discover_locked() {
    if (discovered_) return;
    discovered_ = true;
    if (setting("debug.arctrl.quest.scan_skus", "VENTURE_QUEST_SCAN_SKUS") ==
        "0")
      return;
#if defined(__linux__)
    auto found = discover_guest_skus(app_.package);
    std::size_t added = 0;
    for (auto& sku : found.skus) {
      const auto before = owned_.size();
      add_locked(std::move(sku));
      if (owned_.size() != before) ++added;
    }
    if (added)
      log::info("ovrplatform",
                "discovered {} local store SKUs from {} libraries", added,
                found.libraries);
#endif
  }

  const AppIdentity app_;
  std::mutex mutex_;
  std::vector<std::string> owned_;
  bool seeded_ = false;
  bool discovered_ = false;
};

Result products_by_sku(LocalStore& store, const RequestArgs& args) {
  const auto* skus = argument<std::vector<std::string>>(args, 0);
  if (!skus || skus->size() > kMaxSkusPerRequest)
    return {failure(ErrorCode::invalid_argument)};
  Model array{"ProductArray"};
  array.elements.reserve(skus->size());
  for (const auto& sku : *skus) {
    array.elements.push_back(product_model(sku));
    store.own(sku);
  }
  return answer(std::move(array));
}

Result viewer_purchases(LocalStore& store, const RequestArgs&) {
  Model array{"PurchaseArray"};
  for (const auto& sku : store.owned())
    array.elements.push_back(purchase_model(sku));
  return answer(std::move(array));
}

Result next_product_page(LocalStore&, const RequestArgs&) {
  return answer(Model{"ProductArray"});
}

Result next_purchase_page(LocalStore&, const RequestArgs&) {
  return answer(Model{"PurchaseArray"});
}

Result launch_checkout(LocalStore& store, const RequestArgs& args) {
  const auto* sku = argument<std::string>(args, 0);
  if (!sku) return {failure(ErrorCode::invalid_argument)};
  store.own(*sku);
  return answer(purchase_model(*sku));
}

Result consume_purchase(LocalStore& store, const RequestArgs& args) {
  const auto* sku = argument<std::string>(args, 0);
  if (!sku) return {failure(ErrorCode::invalid_argument)};
  store.forget(*sku);
  return answer(purchase_model(*sku));
}

HandlerSpec store_handler(std::shared_ptr<LocalStore> store,
                          std::string payload_kind,
                          Result (*handle)(LocalStore&, const RequestArgs&)) {
  return {[store = std::move(store), handle](
              Provider&, const RequestArgs& args, std::stop_token) -> Result {
            if (args.error) return {args.error};
            return handle(*store, args);
          },
          std::move(payload_kind)};
}

// The local store each session registered, so a plan.json catalog can grant
// its add-on SKUs before the game names any of them. Weak: the handlers own
// the store for as long as the session lives.
std::mutex g_stores_mutex;
std::map<const Session*, std::weak_ptr<LocalStore>> g_stores;
}  // namespace

void register_local_store_handlers(Session& session, const AppIdentity& app) {
  auto store = std::make_shared<LocalStore>(app);
  {
    std::lock_guard lock(g_stores_mutex);
    for (auto it = g_stores.begin(); it != g_stores.end();) {
      if (it->second.expired())
        it = g_stores.erase(it);
      else
        ++it;
    }
    g_stores[&session] = store;
  }
  // Grant viewer entitlement locally while keeping Meta account identity.
  session.register_handler("ovr_Entitlement_GetIsViewerEntitled",
                           {[](Provider&, const RequestArgs& args,
                               std::stop_token) -> Result {
                              if (args.error) return {args.error};
                              return {};
                            },
                            ""});
  session.register_handler(
      "ovr_IAP_GetProductsBySKU",
      store_handler(store, "ProductArray", products_by_sku));
  session.register_handler(
      "ovr_IAP_GetViewerPurchases",
      store_handler(store, "PurchaseArray", viewer_purchases));
  session.register_handler(
      "ovr_IAP_GetViewerPurchasesDurableCache",
      store_handler(store, "PurchaseArray", viewer_purchases));
  session.register_handler(
      "ovr_IAP_GetNextProductArrayPage",
      store_handler(store, "ProductArray", next_product_page));
  session.register_handler(
      "ovr_IAP_GetNextPurchaseArrayPage",
      store_handler(store, "PurchaseArray", next_purchase_page));
  session.register_handler(
      "ovr_IAP_LaunchCheckoutFlow",
      store_handler(store, "Purchase", launch_checkout));
  session.register_handler(
      "ovr_IAP_ConsumePurchase",
      store_handler(store, "Purchase", consume_purchase));
}

void seed_local_store_from_plan(Session& session,
                                const std::filesystem::path& plan_path) {
  std::shared_ptr<LocalStore> store;
  {
    std::lock_guard lock(g_stores_mutex);
    auto it = g_stores.find(&session);
    if (it != g_stores.end()) store = it->second.lock();
  }
  if (!store) return;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(plan_path, ec)) return;
  try {
    const auto plan = meta::parse_plan(paths::read_json(plan_path));
    std::size_t seeded = 0;
    for (const auto& file : plan.files)
      if (file.kind == "asset" && !file.sku.empty()) {
        store->own(file.sku);
        ++seeded;
      }
    log::info("ovrplatform", "local store seeded with {} SKUs from {}", seeded, paths::utf8(plan_path.filename()));
  } catch (const std::exception& e) {
    log::warn("ovrplatform", "could not seed the local store from plan.json: {}", e.what());
  }
}
}  // namespace venture::ovrplatform
