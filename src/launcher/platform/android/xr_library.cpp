// SPDX-License-Identifier: GPL-3.0-or-later
#include "xr_library.h"
#include "common/android/archive.h"
#include "common/android/dex.h"
#include "common/android/elf.h"
#include <algorithm>
#include "common/android/game_adapter.h"
#include "launcher/headset_play.h"
#include "common/platform/android/jni.h"
#include "common/library/import.h"
#include "common/log.h"
#include "common/digest.h"
#include <fcntl.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <fstream>
#include <optional>
#include <unordered_set>
#include <unordered_map>

namespace venture::xr_library {
namespace {
fs::path library() { return android::app().data.parent_path() / "xrdroid"; }

// Guests from modded stores may bundle Frida Gadget under libfrda*.so and
// load it unconditionally from a static initializer.  Never extract or map
// those libraries; write an inert host-built placeholder under the same leaf
// so System.loadLibrary() succeeds without starting the gadget.
bool is_guest_frida_library(std::string_view leaf) {
  return leaf.starts_with("libfrda") || leaf.starts_with("libfrida");
}

std::vector<std::uint8_t> read_frida_stub() {
  android::Archive host(android::app().apk);
  constexpr std::string_view kStub =
      "assets/game/lib/arm64-v8a/libxr_frida_stub.so";
  const auto* entry = host.find(kStub);
  if (!entry)
    throw std::runtime_error("Host APK lacks Frida substitute library");
  auto bytes = host.read(*entry, 1 << 20);
  if (bytes.empty())
    throw std::runtime_error("Empty Frida substitute library");
  return bytes;
}

std::unordered_set<std::string> host_bundled_libraries(const std::string& abi) {
  android::Archive host(android::app().apk);
  std::unordered_set<std::string> result;
  const std::string prefix = "lib/" + abi + "/";
  for (const auto& entry : host.entries())
    if (entry.name.starts_with(prefix) && entry.name.ends_with(".so"))
      result.insert(entry.name.substr(prefix.size()));
  return result;
}

// Report DT_NEEDED entries that do not resolve from the guest image, the host
// APK's bundled libraries (visible through the host native library directory),
// or the public NDK/system libraries.  This is diagnostic only: Android
// resolves DT_NEEDED lazily when a library is actually loaded, and many APKs
// ship optional/devtool libraries (for example V8 or unicorn bridges) whose
// dependencies are intentionally absent on device.  Rejecting the image here
// would block apps that never load those libraries; a genuinely required
// library still fails loudly at System.loadLibrary time.
void verify_guest_libraries(const fs::path& stage, const std::string& abi,
                            const std::unordered_set<std::string>& guest_libs) {
  const auto host_libs = host_bundled_libraries(abi);
  static const std::unordered_set<std::string> kSystemLibs = {
      "libandroid.so", "libaaudio.so", "libamidi.so", "libbinder_ndk.so",
      "libc.so", "libcamera2ndk.so", "libdl.so", "libEGL.so",
      "libGLESv1_CM.so", "libGLESv2.so", "libGLESv3.so", "libjnigraphics.so",
      "liblog.so", "libm.so", "libmediandk.so", "libnativewindow.so",
      "libneuralnetworks.so", "libOpenMAXAL.so", "libOpenSLES.so",
      "libstdc++.so", "libsync.so", "libvulkan.so", "libz.so",
      "libinput.so", "libsqlite.so", "libc++abi.so",
      "libunwindstack.so", "libbase.so", "libcutils.so", "libutils.so",
      "libhidlbase.so", "libhardware.so", "libhwbinder.so", "libbinder.so",
      "libui.so", "libgui.so", "libsensor.so", "libharfbuzz_ng.so"};
  std::vector<std::string> unresolved;
  for (const auto& leaf : guest_libs) {
    std::ifstream in(stage / "lib" / leaf, std::ios::binary | std::ios::ate);
    if (!in) continue;
    const auto size = static_cast<std::size_t>(in.tellg());
    in.seekg(0);
    std::vector<std::uint8_t> bytes(size);
    if (!size || !in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(size)))
      continue;
    for (const auto& dep : android::elf::needed(bytes))
      if (!guest_libs.contains(dep) && !host_libs.contains(dep) &&
          !kSystemLibs.contains(dep))
        unresolved.push_back(dep + " (needed by " + leaf + ")");
  }
  if (!unresolved.empty()) {
    std::string list;
    for (const auto& item : unresolved) {
      if (!list.empty()) list += ", ";
      list += item;
    }
    log::warn("xrdroid", "Unresolved optional native dependencies (not blocking): {}",
              list);
  }
  log::info("xrdroid", "Native libraries {} scanned (host bundled {})",
            guest_libs.size(), host_libs.size());
}

// Both launchers can import. Serialize their writers and publish an entire
// version at once, including its expansion files. Saves live outside this tree.
struct DirectoryLock {
  int fd;
  explicit DirectoryLock(const fs::path& root, int mode = LOCK_EX) : fd(open((root / ".lock").c_str(), O_CREAT|O_RDWR|O_CLOEXEC, 0600)) {
    if (fd < 0 || flock(fd, mode|LOCK_NB)) {
      if (fd >= 0) close(fd);
      throw std::runtime_error("XRDroid library is busy or unavailable");
    }
  }
  ~DirectoryLock() { close(fd); }
  DirectoryLock(const DirectoryLock&) = delete;
};
void copy_file(const import::Source& source, const import::SourceFile& file, const fs::path& path,
               std::stop_token stop) {
  if (fs::exists(path)) throw std::runtime_error("Duplicate game file");
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open(path, std::ios::binary);
  source.read(file, [&](std::span<const uint8_t> bytes) {
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  }, stop);
  out.close();
  if (fs::file_size(path) != file.size) throw std::runtime_error("Incomplete game file");
}
// Keep the previous tree available until the replacement is fully prepared.
// Both directories are on the same volume and the caller holds the writer lock.
void publish_directory(const fs::path& stage, const fs::path& dest) {
  if (!fs::exists(dest)) return fs::rename(stage, dest);
  if (syscall(SYS_renameat2, AT_FDCWD, stage.c_str(), AT_FDCWD, dest.c_str(), RENAME_EXCHANGE))
    throw std::system_error(errno, std::generic_category(), "Cannot publish XRDroid directory");
  std::error_code ec;
  fs::remove_all(stage, ec);
}

std::string hash_file(const fs::path& file) {
  std::ifstream stream(file, std::ios::binary);
  if (!stream) throw std::runtime_error("Cannot hash " + file.filename().string());
  return digest::sha256(stream);
}

// The presence of base.apk is the commit point for both removal and restore.
// Keep OBB in place, including subdirectories written by the guest. An import
// must not silently attach that data to a different APK with the same name.
bool retained(const fs::path& game) {
  return !fs::exists(game / "base.apk") && fs::is_regular_file(game / "retained.json");
}

void restore_retained(const import::Source& source, const fs::path& stage,
                      const fs::path& dest, std::stop_token stop) {
  const auto marker = dest / "retained.json";
  const auto apk = stage / "base.apk";
  if (!source.data.empty() || paths::read_json(marker).at("source") != hash_file(apk))
    throw std::runtime_error("已有保留的数据包。请只导入原 APK，或先在「保留的数据包」中删除旧数据。");
  if (stop.stop_requested()) throw std::runtime_error("Import cancelled");
  fs::rename(apk, dest / "base.apk");
  std::error_code cleanup;
  fs::remove(marker, cleanup);
  fs::remove_all(stage, cleanup);
  log::info("xrdroid", "Restored {} with retained expansion data", source.manifest.package);
}

void install(const import::Source& source, std::stop_token stop) {
  const auto& name = source.manifest.package;
  if (!paths::safe_package(name)) throw std::runtime_error("Invalid package");
  auto root = library();
  fs::create_directories(root);
  DirectoryLock lock(root);
  const auto stage = root / ".incoming", dest = root / name;
  std::optional<DirectoryLock> version;
  if (fs::exists(dest)) version.emplace(dest);
  fs::remove_all(stage);
  fs::create_directories(stage / "obb");
  try {
    copy_file(source, source.apk, stage / "base.apk", stop);
    auto manifest = android::read_apk(stage / "base.apk");
    if (manifest.package != name || manifest.version_code != source.manifest.version_code)
      throw std::runtime_error("APK changed during import");
    if (retained(dest)) {
      restore_retained(source, stage, dest, stop);
      return;
    }
    for (const auto& file : source.data) {
      if (!paths::safe_name(file.name) || file.name == "." || file.name == "..")
        throw std::runtime_error("Invalid expansion filename");
      copy_file(source, file, stage / "obb" / file.name, stop);
    }
    if (stop.stop_requested()) throw std::runtime_error("Import cancelled");
    publish_directory(stage, dest);
  } catch (...) {
    std::error_code ec;
    fs::remove_all(stage, ec);
    throw;
  }
  log::info("xrdroid", "Imported {} version {} into private library", name, source.manifest.version_code);
}
}
namespace {
Json image_key(const fs::path& source, jlong version, const android::native_host::Plan& plan) {
  Json replacements = Json::array();
  for (const auto& item : plan.replace)
    replacements.push_back({item.library, static_cast<int>(item.with)});
  return {{"format", 1}, {"source", hash_file(source)}, {"version", version},
          {"host", hash_file(android::app().apk)}, {"abi", plan.abi},
          {"replace", replacements}, {"layer", plan.quest_layer}, {"extensions", plan.layer_extensions},
          {"target", plan.raise_target_sdk}, {"meta", plan.meta_java}, {"broker", plan.platform_broker},
          {"lowerApi", plan.lower_api_version}, {"native", plan.native_libraries},
          {"permissions", plan.xr_permissions}, {"categories", plan.add_categories}, {"metadata", plan.set_metadata},
          {"frida", 1}};
}
Json image_hashes(const fs::path& runtime) {
  Json result{{"game.apk", hash_file(runtime / "game.apk")}};
  for (const auto& file : fs::directory_iterator(runtime / "lib"))
    result["lib/" + file.path().filename().string()] = hash_file(file.path());
  return result;
}
bool reusable(const fs::path& runtime, const Json& key) {
  if (!fs::exists(runtime / "image.json")) return false;
  try {
    auto stamp = paths::read_json(runtime / "image.json");
    return stamp.at("inputs") == key && stamp.at("outputs") == image_hashes(runtime);
  } catch (const std::exception&) { return false; }
}
}  // namespace

LaunchTarget resolve_entry(const android::Manifest& manifest) {
  for (std::string_view category : {"org.khronos.openxr.intent.category.IMMERSIVE_HMD",
                                    "com.picovr.intent.category.VR", "com.oculus.intent.category.VR",
                                    "android.intent.category.LAUNCHER", "android.intent.category.INFO"}) {
    const android::Manifest::LaunchFilter* best = nullptr;
    for (const auto& filter : manifest.launch_filters) {
      if (!filter.exported || filter.activity.empty() || std::ranges::find(filter.categories, category) == filter.categories.end())
        continue;
      if (filter.alias && filter.target.empty()) continue;
      if (!best || filter.priority > best->priority) best = &filter;
    }
    if (best) {
      auto qualify = [&](const std::string& name) {
        if (name.front() == '.') return manifest.package + name;
        if (name.find('.') == std::string::npos) return manifest.package + "." + name;
        return name;
      };
      auto declared = qualify(best->activity);
      auto actual = best->alias ? qualify(best->target) : declared;
      const bool panel = !manifest.vr_only && !best->immersive && actual != "android.app.NativeActivity";
      return {std::move(declared), panel, std::move(actual), std::string(category)};
    }
  }
  throw std::runtime_error("No launcher Activity");
}

// Only the private image participates in component binding. Keep original
// manifests and method bodies intact. Only the framework overrides
// emitted by the engine component helpers may need a method access change.
using android::dex::ComponentKind;
using android::dex::ComponentTypes;

static ComponentTypes component_descriptors(JNIEnv* env, jstring application, jobjectArray activities,
                                            jobjectArray receivers, jobjectArray services) {
  ComponentTypes descriptors;
  auto add = [&](jstring item, ComponentKind kind) {
    if (!item) throw std::runtime_error("Missing private component name");
    auto name = android::utf8(env, item);
    if (env->ExceptionCheck()) throw std::runtime_error("Cannot read component name");
    std::ranges::replace(name, '.', '/');
    auto [it, inserted] = descriptors.emplace("L" + name + ";", kind);
    if (!inserted && it->second != kind) throw std::runtime_error("Conflicting component types: " + name);
  };
  auto group = [&](jobjectArray names, ComponentKind kind) {
    const auto count = env->GetArrayLength(names);
    for (jsize i = 0; i < count; ++i) {
      android::LocalFrame frame(env);
      add(static_cast<jstring>(env->GetObjectArrayElement(names, i)), kind);
    }
  };
  if (application) add(application, ComponentKind::application);
  group(activities, ComponentKind::activity);
  group(receivers, ComponentKind::receiver);
  group(services, ComponentKind::service);
  return descriptors;
}

static void bind_components(JNIEnv* env, jclass owner, const ComponentTypes& descriptors, const fs::path& source,
                            const fs::path& parts, android::ApkEdit& edit) {
  const auto update = env->GetStaticMethodID(owner, "updateDexHeader", "(Ljava/nio/ByteBuffer;)V");
  if (!update) throw std::runtime_error("DEX header writer unavailable");
  android::Archive archive(source);
  // A manifest component may inherit a final framework callback from a
  // base in another DEX. Index first, then reopen only the relevant members.
  struct Definition {
    std::string parent;
    const android::Archive::Entry* entry;
  };
  std::unordered_map<std::string, Definition> definitions;
  for (const auto& item : archive.entries()) {
    const auto& name = item.name;
    if (!name.starts_with("classes") || !name.ends_with(".dex") || name.size() < 11 ||
        name.find_first_not_of("0123456789", 7) != name.size() - 4 ||
        edit.bytes.contains(name) || edit.files.contains(name)) continue;
    for (auto& [type, parent] : android::dex::class_parents(archive.read(item, 128 << 20)))
      definitions.try_emplace(std::move(type), Definition{std::move(parent), &item});
  }
  ComponentTypes hierarchy;
  std::unordered_set<const android::Archive::Entry*> members;
  for (const auto& [component, kind] : descriptors) {
    auto it = definitions.find(component);
    while (it != definitions.end()) {
      const auto [parent, added] = hierarchy.emplace(it->first, kind);
      if (!added) {
        if (parent->second != kind) throw std::runtime_error("Incompatible component base: " + it->first);
        break;
      }
      members.insert(it->second.entry);
      it = definitions.find(it->second.parent);
    }
  }
  definitions.clear();
  for (const auto* member : members) {
    const auto& name = member->name;
    auto bytes = archive.read(*member, 128 << 20);
    const auto changed = android::dex::allow_component_subclasses(bytes, descriptors, hierarchy);
    if (!changed) continue;
    android::LocalFrame frame(env);
    auto buffer = env->NewDirectByteBuffer(bytes.data(), bytes.size());
    if (!buffer) throw std::runtime_error("DEX buffer unavailable");
    env->CallStaticVoidMethod(owner, update, buffer);
    if (auto error = android::take_exception(env); !error.empty()) throw std::runtime_error(error);
    fs::create_directories(parts);
    auto path = parts / name;
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    out.close();
    edit.files.emplace(name, path);
  }
}

// Prepare a disposable, read-only runtime image using the same adaptation as
// system installs. It never passes through PackageInstaller or signs an APK.
// The verified stamp binds the source, adaptation inputs and all published
// outputs. Workers only need to check its identity under the directory lock.
static std::string image_id(const fs::path& runtime) {
  return hash_file(runtime / "image.json");
}

// Distinguish an Android media scanner marker from expansion content.
// Do not traverse guest subdirectories or expose filenames in diagnostics.
static const char* expansion_state(const fs::path& path) {
  std::error_code ec;
  fs::directory_iterator item(path, ec);
  if (ec) return "unavailable";
  if (item == fs::directory_iterator{}) return "empty";
  if (item->path().filename() == ".nomedia" && fs::is_regular_file(item->symlink_status(ec)) &&
      item->file_size(ec) == 0 && !ec) {
    item.increment(ec);
    if (ec) return "unavailable";
    if (item == fs::directory_iterator{}) return "marker-only";
  }
  return "present";
}

static std::string prepare(JNIEnv* env, jclass owner, const ComponentTypes& descriptors,
                           const std::string& name, jlong version, bool panel) {
  namespace nh = android::native_host;
  if (!paths::safe_package(name)) throw std::runtime_error("Invalid package");
  const auto root = library();
  DirectoryLock lock(root);
  const auto folder = root / name, source = folder / "base.apk";
  const auto manifest = android::read_apk(source);
  if (manifest.package != name || manifest.version_code != version)
    throw std::runtime_error("Package changed. Refresh the library first.");
  const auto runtime = folder / ".runtime";
  const auto stage = root / ".incoming";
  const auto plan = panel ? nh::Plan{} : nh::plan(nh::profile(source), launcher::headset::host());
  if (!plan.blockers.empty()) throw std::runtime_error(plan.blockers.front());
  if (!panel && (plan.execution != nh::Execution::native || (!plan.abi.empty() && plan.abi != "arm64-v8a")))
    throw std::runtime_error("XRDroid requires an ARM64 game");
  auto key = image_key(source, version, plan);
  key["components"] = descriptors;
  key["panel"] = panel;
  const bool cached = reusable(runtime, key);
  const auto ready = [&] {
    auto id = image_id(runtime);
    log::info("xrdroid", "Private image {} version={} source={} obb={} cache={} image={}", name, version,
              key.at("source").get<std::string>(), expansion_state(folder / "obb"),
              cached ? "hit" : "miss", id.substr(0, 12));
    return id;
  };
  if (cached) return ready();
  DirectoryLock pin(folder);
  fs::remove_all(stage);
  try {
    fs::create_directories(stage / "lib");
    const auto apk = stage / "game.apk";
    const auto parts = stage / "parts";
    auto edit = panel ? android::ApkEdit{} : android::adapt_game(source, plan, android::app().apk, parts);
    bind_components(env, owner, descriptors, source, parts, edit);
    if (edit.files.empty() && edit.bytes.empty()) fs::copy_file(source, apk);
    else android::rewrite_apk(source, edit, apk);
    fs::remove_all(parts);
    fs::permissions(apk, fs::perms::owner_read);
    android::Archive archive(apk);
    std::vector<std::uint8_t> frida_stub;
    constexpr std::string_view prefix = "lib/arm64-v8a/";
    bool has_native = false, has_arm64 = false;
    int neutralized_frida = 0;
    std::unordered_set<std::string> guest_libs;
    for (const auto& item : archive.entries()) {
      if (item.name.starts_with("lib/") && item.name.ends_with(".so")) has_native = true;
      if (!item.name.starts_with(prefix) || !item.name.ends_with(".so")) continue;
      has_arm64 = true;
      const auto leaf = item.name.substr(prefix.size());
      if (!paths::safe_name(leaf)) throw std::runtime_error("Invalid library name");
      const auto dest = stage / "lib" / leaf;
      if (fs::exists(dest)) throw std::runtime_error("Duplicate native library");
      std::ofstream out;
      out.exceptions(std::ios::failbit | std::ios::badbit);
      out.open(dest, std::ios::binary);
      if (is_guest_frida_library(leaf)) {
        if (frida_stub.empty()) frida_stub = read_frida_stub();
        out.write(reinterpret_cast<const char*>(frida_stub.data()), frida_stub.size());
        ++neutralized_frida;
      } else {
        archive.extract(item, [&](std::span<const uint8_t> data) {
          out.write(reinterpret_cast<const char*>(data.data()), data.size());
        });
      }
      out.close();
      fs::permissions(dest, fs::perms::owner_read | fs::perms::owner_exec);
      guest_libs.insert(leaf);
    }
    if (panel && has_native && !has_arm64)
      throw std::runtime_error("This app contains native libraries but none for arm64-v8a");
    if (neutralized_frida > 0)
      log::info("xrdroid", "Neutralized guest Frida libraries: {}", neutralized_frida);

    verify_guest_libraries(stage, plan.abi, guest_libs);
    std::ofstream stamp;
    stamp.exceptions(std::ios::failbit | std::ios::badbit);
    stamp.open(stage / "image.json");
    stamp << Json{{"inputs", key}, {"outputs", image_hashes(stage)}};
    stamp.close();
    publish_directory(stage, runtime);
  } catch (...) {
    std::error_code ec;
    fs::remove_all(stage, ec);
    throw;
  }
  log::info("xrdroid", "Prepared {} {} layer={} replacements={}", name, version, plan.quest_layer, plan.replace.size());
  return ready();
}

extern "C" JNIEXPORT jstring JNICALL Java_com_xrdroid_venture_XrPrivateLibrary_prepareGame(
    JNIEnv* env, jclass owner, jstring package, jlong version, jstring application,
    jobjectArray activities, jobjectArray receivers, jobjectArray services, jboolean panel) {
  try {
    const auto components = component_descriptors(env, application, activities, receivers, services);
    const auto name = android::utf8(env, package);
    if (env->ExceptionCheck()) return nullptr;
    const auto id = prepare(env, owner, components, name, version, panel);
    return env->ExceptionCheck() ? nullptr : android::java_string(env, id);
  } catch (const std::exception& e) {
    if (!env->ExceptionCheck()) env->ThrowNew(env->FindClass("java/io/IOException"), e.what());
  }
  return nullptr;
}

// Held until the dedicated game process exits. A private import/update or
// removal must never invalidate the image backing a live class loader.
extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrComponentFactory_pinGame(
    JNIEnv* env, jclass, jstring path, jstring expected) {
  try {
    const auto folder = paths::from_utf8(android::utf8(env, path));
    if (env->ExceptionCheck()) return;
    const auto id = android::utf8(env, expected);
    if (env->ExceptionCheck()) return;
    // Publish the process pin only after validation. A throwing initializer
    // releases both locks and allows another launch to retry.
    struct ImagePin {
      fs::path folder;
      std::string id;
      DirectoryLock lock;
      ImagePin(const fs::path& path, const std::string& expected)
          : folder(path), id(expected), lock(folder, LOCK_SH) {
        if (id.empty() || image_id(folder / ".runtime") != id)
          throw std::runtime_error("Private application changed. Relaunch from the library.");
      }
    };
    static const ImagePin pin = [&] {
      DirectoryLock library_guard(folder.parent_path(), LOCK_SH);
      return ImagePin(folder, id);
    }();
    if (folder != pin.folder || id != pin.id)
      throw std::runtime_error("Private application changed. Relaunch from the library.");
  } catch (const std::exception& e) {
    if (!env->ExceptionCheck()) env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), e.what());
  }
}

void open_library() {
  auto* env = android::env();
  auto device = android::classes().device;
  const auto open = env->GetStaticMethodID(device, "openXrLibrary", "()V");
  if (open) env->CallStaticVoidMethod(device, open);
  if (auto error = android::take_exception(env); !error.empty()) throw std::runtime_error(error);
}

void import_game(std::string_view spec, std::string_view package, std::stop_token stop) {
  auto source = import::reopen(spec, package, {}, stop);
  install(*source, stop);
}
static void discard_game(const fs::path& game) {
  const auto stage = game.parent_path() / ".incoming";
  fs::remove_all(stage);
  fs::rename(game, stage);
  fs::remove_all(stage);
}

extern "C" JNIEXPORT jstring JNICALL Java_com_xrdroid_venture_XrPrivateLibrary_discardRetained(
    JNIEnv* env, jclass, jstring package) {
  try {
    const auto name = android::utf8(env, package);
    if (!paths::safe_package(name)) throw std::runtime_error("Invalid package");
    const auto root = library();
    DirectoryLock lock(root);
    const auto game = root / name;
    DirectoryLock pin(game);
    if (!retained(game)) throw std::runtime_error("Package changed. Refresh the library first.");
    discard_game(game);
    return nullptr;
  } catch (const std::exception& e) { return android::java_string(env, e.what()); }
}

extern "C" JNIEXPORT jstring JNICALL Java_com_xrdroid_venture_XrPrivateLibrary_removeGame(
    JNIEnv* env, jclass, jstring package, jlong version, jboolean keep_data) {
  try {
    const auto name = android::utf8(env, package);
    if (!paths::safe_package(name)) throw std::runtime_error("Invalid package");
    const auto root = library();
    DirectoryLock lock(root);
    const auto game = root / name;
    DirectoryLock pin(game);
    const auto manifest = android::read_apk(game / "base.apk");
    if (manifest.package != name || manifest.version_code != version)
      throw std::runtime_error("Package changed. Refresh the library first.");
    if (keep_data) {
      const auto apk = game / "base.apk";
      paths::atomic_write(game / "retained.json", Json{{"source", hash_file(apk)}}.dump());
      fs::remove_all(game / ".runtime");
      fs::remove(apk);
    } else {
      discard_game(game);
    }
    return nullptr;
  } catch (const std::exception& e) { return android::java_string(env, e.what()); }
}

extern "C" JNIEXPORT jstring JNICALL Java_com_xrdroid_venture_XrPrivateLibrary_importFiles(
    JNIEnv* env, jclass, jstring pick) {
  try {
    auto items = import::open_local(paths::from_utf8(android::utf8(env, pick)));
    if (items.empty()) throw std::runtime_error("No APK found");
    for (auto& source : items) install(*source, {});
    return nullptr;
  } catch (const std::exception& e) { return android::java_string(env, e.what()); }
}
}  // namespace venture::xr_library
