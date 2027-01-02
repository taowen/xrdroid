// SPDX-License-Identifier: GPL-3.0-or-later
// Read the data-only translation pack from the sandbox. Called on UnityMain.
// Use exported IL2CPP APIs only. No game binary changes or third-party script.
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <cstdint>
#include <cstring>
#include <string>

namespace {
using Obj = void*;
using Method = const void*;
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "XRTranslation", __VA_ARGS__)
struct Unity {
  void* lib = nullptr;
  Obj (*domain_get)();
  Obj (*domain_assembly_open)(Obj, const char*);
  Obj (*assembly_get_image)(Obj);
  Obj (*class_from_name)(Obj, const char*, const char*);
  Obj (*class_get_type)(Obj);
  Obj (*type_get_object)(Obj);
  Method (*class_get_method_from_name)(Obj, const char*, int);
  Obj (*runtime_invoke)(Method, Obj, void**, Obj*);
  Obj (*string_new)(const char*);
  const jchar* (*string_chars)(Obj);
  int (*string_length)(Obj);
  uintptr_t (*array_length)(Obj);
  uint32_t (*gchandle_new)(Obj, bool);
  Obj (*gchandle_get_target)(uint32_t);
  bool bind() {
    lib = dlopen("libil2cpp.so", RTLD_NOW | RTLD_NOLOAD);
    if (!lib) return false;
#define API(n) n = reinterpret_cast<decltype(n)>(dlsym(lib, "il2cpp_" #n)); if (!n) {LOG("Missing " #n); return false;}
    API(domain_get) API(domain_assembly_open) API(assembly_get_image) API(class_from_name)
    API(class_get_type) API(type_get_object) API(class_get_method_from_name) API(runtime_invoke)
    API(string_new) API(string_chars) API(string_length) API(array_length)
    API(gchandle_new) API(gchandle_get_target)
#undef API
    return true;
  }
  Obj klass(const char* assembly, const char* ns, const char* name) {
    auto a = domain_assembly_open(domain_get(), assembly);
    auto k = a ? class_from_name(assembly_get_image(a), ns, name) : nullptr;
    if (!k) LOG("Missing class %s", name);
    return k;
  }
  Method method(Obj k, const char* name, int count) {
    auto m = k ? class_get_method_from_name(k, name, count) : nullptr;
    if (!m) LOG("Missing method %s/%d", name, count);
    return m;
  }
  Obj call(Method m, Obj target, Obj first = nullptr, Obj second = nullptr) {
    Obj args[] = {first, second}, error = nullptr;
    auto result = runtime_invoke(m, target, args, &error);
    if (error) { LOG("Unity invocation failed"); return nullptr; }
    return result;
  }
  Method find{}, get_text{}, set_text{}, set_font{};
  uint32_t font{}, type{}, bundle{};
  jmethodID translate{};
  bool init(JNIEnv* env, jobject job, jstring path) {
    if (!bind() || !domain_get()) {LOG("IL2CPP unavailable"); return false;}
    auto assets = klass("UnityEngine.AssetBundleModule", "UnityEngine", "AssetBundle");
    auto text = klass("Unity.TextMeshPro", "TMPro", "TMP_Text");
    auto face = klass("Unity.TextMeshPro", "TMPro", "TMP_FontAsset");
    auto object = klass("UnityEngine.CoreModule", "UnityEngine", "Object");
    auto load = method(assets, "LoadFromFile", 1);
    auto read = method(assets, "LoadAsset", 2);
    find = method(object, "FindObjectsOfType", 1);
    get_text = method(text, "get_text", 0);
    set_text = method(text, "set_text", 1);
    set_font = method(text, "set_font", 1);
    translate = env->GetMethodID(env->GetObjectClass(job), "translate", "(Ljava/lang/String;)Ljava/lang/String;");
    if (!load || !read || !find || !face || !get_text || !set_text || !set_font || !translate) return false;
    const char* file = env->GetStringUTFChars(path, nullptr);
    if (!file) return false;
    Obj source = call(load, nullptr, string_new(file));
    env->ReleaseStringUTFChars(path, file);
    if (!source) {LOG("Font bundle unavailable"); return false;}
    auto face_type = type_get_object(class_get_type(face));
    Obj asset = call(read, source, string_new("ARIALUNI SDF"), face_type);
    if (!asset) {LOG("Font asset unavailable"); return false;}
    // Session lifetime: keep only the bundle, font and type, never scene objects.
    bundle = gchandle_new(source, false);
    font = gchandle_new(asset, false);
    type = gchandle_new(type_get_object(class_get_type(text)), false);
    LOG("Font ready");
    return true;
  }
  int update(JNIEnv* env, jobject job) {
    // ARM64 Il2CppArray: object header, bounds pointer and max_length before elements.
    struct Array { Obj klass, monitor, bounds; uintptr_t length; Obj elements[1]; };
    auto objects = static_cast<Array*>(call(find, nullptr, gchandle_get_target(type)));
    if (!objects || array_length(objects) > 4096) return -1;
    int changed = 0;
    for (uintptr_t i = 0; i < array_length(objects); ++i) {
      auto label = objects->elements[i];
      auto value = label ? call(get_text, label) : nullptr;
      if (!value || string_length(value) <= 0 || string_length(value) > 4096) continue;
      auto key = env->NewString(string_chars(value), string_length(value));
      auto translated = static_cast<jstring>(env->CallObjectMethod(job, translate, key));
      env->DeleteLocalRef(key);
      if (env->ExceptionCheck()) return -1;
      if (!translated) continue;
      const char* utf = env->GetStringUTFChars(translated, nullptr);
      if (!utf) return -1;
      auto replacement = string_new(utf);
      env->ReleaseStringUTFChars(translated, utf);
      env->DeleteLocalRef(translated);
      call(set_font, label, gchandle_get_target(font));
      call(set_text, label, replacement);
      ++changed;
    }
    if (changed) LOG("Updated %d/%zu labels", changed, size_t(array_length(objects)));
    return 0;
  }
};
}
#undef LOG
extern "C" JNIEXPORT jint JNICALL Java_com_xrdroid_sandbox_UnityTranslation_tick(
    JNIEnv* env, jobject job, jstring font) {
  static Unity unity;
  if (!unity.font && !unity.init(env, job, font)) return -1;
  return unity.update(env, job);
}
