#include "android_game/platform/native_platform.h"

#include <atomic>
#include <cstdlib>
#include <memory>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "common/log.h"
#include "common/meta/store.h"
#include "common/paths.h"
#include "cpu/native_entry.h"
#include "hle/ovrplatform/asset_service.h"
#include "hle/ovrplatform/hle.h"
#include "hle/ovrplatform/local_store.h"
#include "hle/ovrplatform/offline_provider.h"

namespace venture::ovrplatform {
namespace {
constexpr const char* kLibrary = "libovrplatformloader.so";

void missing(hle::CallContext& ctx) {
  static std::mutex mutex;
  static std::set<hle::FunctionId> logged;
  {
    std::lock_guard lock(mutex);
    if (logged.insert(ctx.info().id).second)
      log::warn("ovrplatform", "{} is not implemented; the game gets 0", ctx.info().name);
  }
  ctx.return_x(0);
}

ErrorCode error_code(const Json& reply) {
  const auto& value = field(reply, "error");
  if (!value.is_number_integer()) return ErrorCode::invalid_response;
  return static_cast<ErrorCode>(value.get<std::int32_t>());
}

// The game's asset catalog in its OBB folder (plan.json). Store installs run
// downloads through the launcher (the broker's asset.* ops reach its download
// manager); files already in the OBB folder are installed. Local imports ship
// every file they list in the folder and keep the local "always installed"
// answer instead.
std::shared_ptr<AssetService> obb_asset_service(const AppIdentity& app, const NativePlatformConfig& config,
                                                const BrokerCall& broker) {
  if (config.obb_dir.empty() || !config.broker) return {};
  try {
    const auto plan = meta::parse_plan(paths::read_json(config.obb_dir / "plan.json"));
    if (plan.local) return {};
    // Entitlement and purchases are answered locally (local_store.cpp), so the
    // catalog's add-on SKUs are treated as owned here too; the CDN still
    // decides whether a download is actually served.
    auto skus = std::make_shared<std::set<std::string>>();
    for (const auto& f : plan.files)
      if (f.kind == "asset" && !f.sku.empty()) skus->insert(f.sku);
    AssetOwnershipReader ownership = [skus](std::stop_token) {
      AssetOwnership owned;
      owned.skus = *skus;
      return owned;
    };
    AssetLauncherCall call = [broker](const Json& request) { return broker(request); };
    auto service = std::make_shared<AssetService>(app, config.obb_dir, config.obb_dir.string(),
                                                  std::move(ownership), std::move(call),
                                                  config.language_state);
    log::info("ovrplatform", "serving {} asset files from the OBB catalog ({} add-on SKUs)", plan.files.size(),
              skus->size());
    return service;
  } catch (const std::exception& e) {
    log::warn("ovrplatform", "asset catalog is unusable: {}", e.what());
    return {};
  }
}

bool credential_fallback_error(Error error) {
  return error.code == ErrorCode::unavailable || error.code == ErrorCode::unauthenticated ||
         error.code == ErrorCode::not_entitled;
}

// A signed-in launch normally uses the Meta account's application credentials.
// When Meta refuses them for the app id the game declares (a local import with
// an app id Meta does not issue tokens for, or a server error), the game still
// starts on the offline viewer instead of failing platform initialization.
class OfflineFallbackProvider final : public Provider {
 public:
  OfflineFallbackProvider(std::shared_ptr<Provider> online, std::shared_ptr<Provider> offline)
      : online_(std::move(online)), offline_(std::move(offline)) {}

  Error prepare() override {
    Error error;
    try {
      error = online_->prepare();
    } catch (...) {
      error = failure(ErrorCode::unavailable);
    }
    if (!error) {
      // The broker relayed an identity error with the credentials packet
      // (-20003 for an app id Meta will not issue a token for); asking for
      // the viewer detects it before the guest initializes.
      try {
        error = online_->logged_in_user({}).error;
      } catch (...) {
        error = failure(ErrorCode::unavailable);
      }
    }
    if (error && credential_fallback_error(error)) {
      use_offline(error);
      return {};
    }
    return error;
  }
  void declare_app_id(std::string_view id) override {
    online_->declare_app_id(id);
    offline_->declare_app_id(id);
  }
  Result entitlement(std::stop_token stop) override {
    return with_fallback([&] { return online_->entitlement(stop); },
                         [&] { return offline_->entitlement(stop); });
  }
  Result logged_in_user(std::stop_token stop) override {
    return with_fallback([&] { return online_->logged_in_user(stop); },
                         [&] { return offline_->logged_in_user(stop); });
  }
  Result access_token(std::stop_token stop) override {
    return with_fallback([&] { return online_->access_token(stop); },
                         [&] { return offline_->access_token(stop); });
  }
  Result user_proof(std::stop_token stop) override {
    return with_fallback([&] { return online_->user_proof(stop); },
                         [&] { return offline_->user_proof(stop); });
  }
  Result heartbeat(std::string_view options, std::stop_token stop) override {
    if (offline()) return offline_->heartbeat(options, stop);
    try {
      return online_->heartbeat(options, stop);
    } catch (...) {
      return {failure(ErrorCode::unavailable)};
    }
  }
  Result service(std::string_view name, const RequestArgs& args, std::stop_token stop) override {
    return with_fallback([&] { return online_->service(name, args, stop); },
                         [&] { return offline_->service(name, args, stop); });
  }
  HttpResponse graph_request(HttpRequest request, std::stop_token stop) override {
    if (offline()) return offline_->graph_request(HttpRequest{}, stop);
    HttpResponse response;
    try {
      response = online_->graph_request(std::move(request), stop);
    } catch (...) {
      response = HttpResponse{0, {}, failure(ErrorCode::unavailable)};
    }
    if (response.error && credential_fallback_error(response.error)) {
      use_offline(response.error);
      return offline_->graph_request(HttpRequest{}, stop);
    }
    return response;
  }

 private:
  bool offline() const { return offline_active_.load(std::memory_order_acquire); }
  void use_offline(Error error) {
    if (!offline_active_.exchange(true, std::memory_order_acq_rel))
      log::warn("ovrplatform",
                "Meta credentials unavailable for this game (error {}); continuing with the offline platform",
                static_cast<int>(error.code));
  }
  template <class Online, class Offline>
  Result with_fallback(Online online, Offline offline_call) {
    if (offline()) return offline_call();
    Result result;
    try {
      result = online();
    } catch (...) {
      result.error = failure(ErrorCode::unavailable);
    }
    if (result.error && credential_fallback_error(result.error)) {
      use_offline(result.error);
      return offline_call();
    }
    return result;
  }

  std::shared_ptr<Provider> online_;
  std::shared_ptr<Provider> offline_;
  std::atomic_bool offline_active_{false};
};
}  // namespace

BrokerIdentity broker_identity(const BrokerCall& broker) {
  BrokerIdentity result;
  if (!broker) {
    result.error = ErrorCode::unavailable;
    return result;
  }
  try {
    const auto reply = broker(Json{{"op", "identity"}});
    if (auto code = error_code(reply); code != ErrorCode::none) {
      if (code == ErrorCode::identity_mismatch) {
        // Only report known local stages. Never log arbitrary Binder data.
        const auto stage = str(reply, "localStage");
        if (stage == "session" || stage == "signer" || stage == "registry")
          log::warn("ovrplatform", "identity refused locally stage={} application_exchange=not_started", stage);
      }
      result.error = code;
      return result;
    }
    result.app = {str(reply, "appId"), str(reply, "package"), str(reply, "binaryId"),
                  static_cast<std::int64_t>(number(reply, "versionCode")), str(reply, "versionName")};
    result.account = str(reply, "account");
  } catch (const std::exception&) {
    log::warn("ovrplatform", "the Venture app's broker could not be reached");
    result = {};
    result.error = ErrorCode::unavailable;
  }
  return result;
}

NativePlatform::NativePlatform(std::span<const char* const> names, std::function<NativePlatformConfig()> configure)
    : names_(names), configure_(std::move(configure)) {}

NativePlatform::~NativePlatform() {
  if (session_) session_->shutdown();
}

void NativePlatform::start() {
  auto config = configure_();
  // Guest and host share the address space: handles are ordinary allocations.
  Memory memory{
      [](std::size_t size) { return static_cast<Handle>(reinterpret_cast<std::uintptr_t>(std::calloc(1, size))); },
      [](Handle address) { std::free(reinterpret_cast<void*>(static_cast<std::uintptr_t>(address))); },
  };
  identity_ = broker_identity(config.broker);
  if (identity_.error != ErrorCode::none)
    log::warn("ovrplatform", "the Venture app did not identify this game (error {}); Platform calls will fail",
              static_cast<int>(identity_.error));
  const bool signed_in = identity_.error == ErrorCode::none && !identity_.account.empty() &&
                         identity_.account != "local";
  if (identity_.error == ErrorCode::none)
    log::info("ovrplatform", "serving {} (app {}) account_selected={}", identity_.app.package, identity_.app.app_id,
              signed_in);
  BrokerCall broker = config.broker;
  if (!broker || identity_.error != ErrorCode::none) {
    const auto error = identity_.error == ErrorCode::none ? ErrorCode::unavailable : identity_.error;
    broker = [error](const Json&) { return Json{{"error", static_cast<int>(error)}}; };
  }
  // With a signed-in Meta account, identity, user proof and access token come
  // from that account through the broker; if Meta refuses the app's
  // credentials the provider falls back to the offline viewer. A signed-out
  // launch uses the offline viewer directly. Store-side answers (entitlement,
  // IAP, assets, achievements, leaderboards) stay on the local arctrl logic.
  std::shared_ptr<Provider> provider;
  if (signed_in)
    provider = std::make_shared<OfflineFallbackProvider>(
        brokered_provider(identity_.app, identity_.account, broker, config.http), offline_provider());
  else
    provider = offline_provider();
  session_ = std::make_unique<Session>(identity_.app, provider, std::move(memory));
  if (!config.obb_dir.empty()) seed_local_store_from_plan(*session_, config.obb_dir / "plan.json");
  register_offline_handlers(*session_, config.obb_dir.string());
  if (signed_in) {
    if (auto assets = obb_asset_service(identity_.app, config, broker))
      register_asset_handlers(*session_, std::move(assets));
  }
  if (!config.cloud_dir.empty())
    register_cloud_storage_handler(*session_, config.cloud_dir.string(), config.cloud_dir);

  std::unordered_map<std::string_view, hle::Handler> handlers;
  for (const auto& entry : exports()) handlers.emplace(entry.name, entry.handler);
  for (const auto& entry : config.extra_exports) handlers.insert_or_assign(entry.name, entry.handler);
  functions_.resize(names_.size());
  for (std::size_t id = 1; id < names_.size(); ++id) {
    auto& info = functions_[id];
    const auto found = handlers.find(names_[id]);
    info.handler = found != handlers.end() ? found->second : missing;
    implemented_ += found != handlers.end();
    info.user = session_.get();
    info.library = kLibrary;
    info.name = names_[id];
    info.id = static_cast<hle::FunctionId>(id);
  }
  log::info("ovrplatform", "{} of {} exports implemented", implemented_, names_.size() - 1);
}

Session& NativePlatform::ensure_session() {
  std::call_once(started_, [this] { start(); });
  return *session_;
}

std::uint32_t NativePlatform::dispatch(NativeContext& context) noexcept {
  const auto id = context.x[16];
  if (id == 0 || id >= names_.size()) {
    context.x[0] = 0;
    return VENTURE_NATIVE_EXIT_NONE;
  }
  try {
    ensure_session();
    NativeContextCpu cpu(context);
    hle::CallContext call(cpu, functions_[id], hle::Registers(context.x));
    functions_[id].handler(call);
#ifdef VENTURE_TEST_FIXED_POSE
    // Only API names and whether a call returned zero. Never
    // inspect or log a payload, user ID, request handle or token.
    const std::string_view name = names_[id];
    if (name.starts_with("ovr_")) {
      static std::atomic<unsigned> calls{0};
      if (calls.fetch_add(1, std::memory_order_relaxed) < 128)
        log::info("ovrplatform", "Test SDK {} nonzero={} ready={}", name, context.x[0] != 0, session_->initialized());
    }
#endif
  } catch (const std::exception& e) {
    log::error("ovrplatform", "{} failed: {}", names_[id], e.what());
    context.x[0] = 0;
  } catch (...) {
    log::error("ovrplatform", "{} failed", names_[id]);
    context.x[0] = 0;
  }
  return VENTURE_NATIVE_EXIT_NONE;
}
}  // namespace venture::ovrplatform
