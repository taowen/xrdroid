#include "context.h"
#include "engine_internal.h"
#include "framework_bridge.h"
#include "instrumentation.h"
#include "jni_support.h"

#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>

namespace desk::host {

struct LibArtPhdrInfo {
  uintptr_t base = 0;
  const ElfW(Phdr)* phdr = nullptr;
  size_t phnum = 0;
};

int find_libart_phdr(struct dl_phdr_info* info, size_t, void* data) {
  if (info->dlpi_name && strstr(info->dlpi_name, "libart.so")) {
    auto* out = static_cast<LibArtPhdrInfo*>(data);
    out->base = static_cast<uintptr_t>(info->dlpi_addr);
    out->phdr = info->dlpi_phdr;
    out->phnum = info->dlpi_phnum;
    return 1;
  }
  return 0;
}

uintptr_t normalize_dyn_ptr(uintptr_t base, uintptr_t value) {
  return value < base ? base + value : value;
}

bool find_libart_symbol(const char* name, uintptr_t* out) {
  LibArtPhdrInfo info;
  dl_iterate_phdr(find_libart_phdr, &info);
  if (!info.base || !info.phdr)
    return false;
  const ElfW(Dyn)* dyn = nullptr;
  for (size_t i = 0; i < info.phnum; i++) {
    if (info.phdr[i].p_type == PT_DYNAMIC) {
      dyn = reinterpret_cast<const ElfW(Dyn)*>(info.base +
                                               info.phdr[i].p_vaddr);
      break;
    }
  }
  if (!dyn)
    return false;
  const char* strtab = nullptr;
  const ElfW(Sym)* symtab = nullptr;
  const uint32_t* sysv_hash = nullptr;
  const uint32_t* gnu_hash = nullptr;
  for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
    switch (d->d_tag) {
      case DT_STRTAB:
        strtab = reinterpret_cast<const char*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_SYMTAB:
        symtab = reinterpret_cast<const ElfW(Sym)*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_HASH:
        sysv_hash = reinterpret_cast<const uint32_t*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_GNU_HASH:
        gnu_hash = reinterpret_cast<const uint32_t*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      default:
        break;
    }
  }
  if (!strtab || !symtab)
    return false;
  if (sysv_hash) {
    uint32_t nchain = sysv_hash[1];
    for (uint32_t i = 0; i < nchain; i++) {
      const ElfW(Sym)& sym = symtab[i];
      if (sym.st_name && strcmp(strtab + sym.st_name, name) == 0) {
        *out = info.base + sym.st_value;
        return true;
      }
    }
  }
  if (gnu_hash) {
    uint32_t nbuckets = gnu_hash[0];
    uint32_t symoffset = gnu_hash[1];
    uint32_t bloom_size = gnu_hash[2];
    const uint8_t* gnu_bytes = reinterpret_cast<const uint8_t*>(gnu_hash + 4);
    const ElfW(Xword)* bloom =
        reinterpret_cast<const ElfW(Xword)*>(gnu_bytes);
    const uint32_t* buckets =
        reinterpret_cast<const uint32_t*>(bloom + bloom_size);
    const uint32_t* chains = buckets + nbuckets;
    uint32_t hash = 5381;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name);
         *p; ++p) {
      hash = hash * 33 + *p;
    }
    uint32_t bucket = buckets[hash % nbuckets];
    if (bucket >= symoffset) {
      const uint32_t* chain = chains + (bucket - symoffset);
      for (uint32_t idx = bucket;; ++idx, ++chain) {
        if ((*chain | 1u) == (hash | 1u)) {
          const ElfW(Sym)& sym = symtab[idx];
          if (sym.st_name && strcmp(strtab + sym.st_name, name) == 0) {
            *out = info.base + sym.st_value;
            return true;
          }
        }
        if (*chain & 1u)
          break;
      }
    }
  }
  return false;
}

void patch_hidden_api_checks() {
  static bool done = false;
  if (done)
    return;
  done = true;
  static const char* kSymbols[] = {
      "_ZN3art9hiddenapi6detail28ShouldDenyAccessToMemberImplINS_8ArtFieldEEEbPT_NS0_7ApiListENS0_12AccessMethodE",
      "_ZN3art9hiddenapi6detail28ShouldDenyAccessToMemberImplINS_9ArtMethodEEEbPT_NS0_7ApiListENS0_12AccessMethodE"};
  for (const char* name : kSymbols) {
    uintptr_t addr = 0;
    if (!find_libart_symbol(name, &addr)) {
      host_log("hiddenapi patch: symbol missing");
      continue;
    }
    uintptr_t page = addr & ~static_cast<uintptr_t>(0xfff);
    if (mprotect(reinterpret_cast<void*>(page), 0x1000,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
      host_log("hiddenapi patch: mprotect failed errno=%d", errno);
      continue;
    }
    uint32_t* code = reinterpret_cast<uint32_t*>(addr);
    code[0] = 0x52800000u;  // mov w0, #0
    code[1] = 0xd65f03c0u;  // ret
    __builtin___clear_cache(reinterpret_cast<char*>(addr),
                            reinterpret_cast<char*>(addr) + 8);
    mprotect(reinterpret_cast<void*>(page), 0x1000, PROT_READ | PROT_EXEC);
    host_log("hiddenapi patch installed");
  }
}

void ensure_java_debuggable() {
  static bool attempted = false;
  if (attempted)
    return;
  attempted = true;
  uintptr_t instance_addr = 0;
  uintptr_t setter_addr = 0;
  if (!find_libart_symbol("_ZN3art7Runtime9instance_E", &instance_addr) ||
      !find_libart_symbol("_ZN3art7Runtime17SetJavaDebuggableEb",
                          &setter_addr)) {
    host_log("java debuggable: libart symbols not found");
    return;
  }
  void* runtime = *reinterpret_cast<void**>(instance_addr);
  if (!runtime) {
    host_log("java debuggable: runtime null");
    return;
  }
  auto set_java_debuggable =
      reinterpret_cast<void (*)(void*, bool)>(setter_addr);
  set_java_debuggable(runtime, true);
  host_log("java debuggable enabled");
}

void install_activity_client_proxy(JNIEnv* env, jobject host) {
  static bool installed = false;
  if (installed || !env || !host)
    return;
  jclass ac_cls = nullptr, singleton_cls = nullptr, handler_cls = nullptr;
  jclass iface_cls = nullptr, class_cls = nullptr, proxy_cls = nullptr;
  jobject singleton = nullptr, real = nullptr;
  jobject handler = nullptr, proxy = nullptr, loader = nullptr;
  jobjectArray ifaces = nullptr;
  jfieldID singleton_fid = nullptr, known_fid = nullptr, inst_fid = nullptr;
  bool ok = false;
  ac_cls = env->FindClass("android/app/ActivityClient");
  if (!ac_cls) {
    clear_exception(env, "ActivityClient class");
    goto done;
  }
  singleton_fid = env->GetStaticFieldID(
      ac_cls, "INTERFACE_SINGLETON",
      "Landroid/app/ActivityClient$ActivityClientControllerSingleton;");
  if (!singleton_fid || env->ExceptionCheck()) {
    clear_exception(env, "ActivityClient.INTERFACE_SINGLETON");
    goto done;
  }
  singleton = env->GetStaticObjectField(ac_cls, singleton_fid);
  if (env->ExceptionCheck() || !singleton) {
    clear_exception(env, "ActivityClient singleton");
    goto done;
  }
  singleton_cls = env->GetObjectClass(singleton);
  if (!singleton_cls)
    goto done;
  known_fid = env->GetFieldID(singleton_cls, "mKnownInstance",
                              "Landroid/app/IActivityClientController;");
  if (!known_fid || env->ExceptionCheck()) {
    clear_exception(env, "mKnownInstance lookup");
    known_fid = nullptr;
  }
  inst_fid = env->GetFieldID(singleton_cls, "mInstance", "Ljava/lang/Object;");
  if (!inst_fid || env->ExceptionCheck()) {
    clear_exception(env, "mInstance lookup");
    inst_fid = nullptr;
  }
  if (known_fid) {
    real = env->GetObjectField(singleton, known_fid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "mKnownInstance get");
      real = nullptr;
    }
  }
  if (!real && inst_fid) {
    real = env->GetObjectField(singleton, inst_fid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "mInstance get");
      real = nullptr;
    }
  }
  if (!real) {
    jmethodID get_mid =
        env->GetMethodID(singleton_cls, "get", "()Ljava/lang/Object;");
    if (get_mid && !env->ExceptionCheck()) {
      real = env->CallObjectMethod(singleton, get_mid);
      if (env->ExceptionCheck()) {
        clear_exception(env, "Singleton.get");
        real = nullptr;
      }
    } else {
      clear_exception(env, "Singleton.get lookup");
    }
  }
  if (!real) {
    host_log("activity client proxy: no controller instance");
    goto done;
  }
  handler_cls =
      helper_load_class(env, host, "com.sanbuff.stub.HostActivityClientProxy");
  if (!handler_cls) {
    host_log("activity client proxy class load failed");
    goto done;
  }
  {
    JNINativeMethod methods[] = {
        {const_cast<char*>("nativeFinishActivity"),
         const_cast<char*>("(Landroid/os/IBinder;ILandroid/content/Intent;I)I"),
         reinterpret_cast<void*>(host_ac_finish)},
        {const_cast<char*>("nativeBackPressedOnTaskRoot"),
         const_cast<char*>("(Landroid/os/IBinder;)I"),
         reinterpret_cast<void*>(host_ac_back_root)}};
    if (env->RegisterNatives(handler_cls, methods, 2) != JNI_OK)
      clear_exception(env, "HostActivityClientProxy.RegisterNatives");
  }
  {
    jmethodID ctor =
        env->GetMethodID(handler_cls, "<init>", "(Ljava/lang/Object;)V");
    if (ctor) {
      handler = env->NewObject(handler_cls, ctor, real);
      if (env->ExceptionCheck()) {
        clear_exception(env, "HostActivityClientProxy ctor");
        handler = nullptr;
      }
    } else {
      clear_exception(env, "HostActivityClientProxy ctor lookup");
    }
  }
  if (!handler)
    goto done;
  iface_cls = env->FindClass("android/app/IActivityClientController");
  class_cls = env->FindClass("java/lang/Class");
  if (!iface_cls || !class_cls) {
    clear_exception(env, "IActivityClientController class");
    goto done;
  }
  ifaces = env->NewObjectArray(1, class_cls, nullptr);
  if (ifaces)
    env->SetObjectArrayElement(ifaces, 0, iface_cls);
  if (env->ExceptionCheck() || !ifaces) {
    clear_exception(env, "proxy interfaces");
    goto done;
  }
  loader = call_obj(env, handler_cls, class_cls, "getClassLoader",
                    "()Ljava/lang/ClassLoader;");
  proxy_cls = env->FindClass("java/lang/reflect/Proxy");
  if (!proxy_cls) {
    clear_exception(env, "Proxy class");
    goto done;
  }
  {
    jmethodID new_proxy = env->GetStaticMethodID(
        proxy_cls, "newProxyInstance",
        "(Ljava/lang/ClassLoader;[Ljava/lang/Class;Ljava/lang/reflect/InvocationHandler;)Ljava/lang/Object;");
    if (new_proxy) {
      proxy = env->CallStaticObjectMethod(proxy_cls, new_proxy, loader, ifaces,
                                          handler);
      if (env->ExceptionCheck()) {
        clear_exception(env, "Proxy.newProxyInstance");
        proxy = nullptr;
      }
    } else {
      clear_exception(env, "newProxyInstance lookup");
    }
  }
  if (!proxy) {
    host_log("activity client proxy create failed");
    goto done;
  }
  if (known_fid) {
    env->SetObjectField(singleton, known_fid, proxy);
    if (env->ExceptionCheck())
      clear_exception(env, "set mKnownInstance");
    else
      ok = true;
  }
  if (inst_fid) {
    env->SetObjectField(singleton, inst_fid, proxy);
    if (env->ExceptionCheck())
      clear_exception(env, "set mInstance");
    else
      ok = true;
  }
  if (ok)
    installed = true;
  host_log("activity client proxy installed known=%d inst=%d",
           known_fid ? 1 : 0, inst_fid ? 1 : 0);
done:
  if (proxy)
    env->DeleteLocalRef(proxy);
  if (handler)
    env->DeleteLocalRef(handler);
  if (loader)
    env->DeleteLocalRef(loader);
  if (ifaces)
    env->DeleteLocalRef(ifaces);
  if (proxy_cls)
    env->DeleteLocalRef(proxy_cls);
  if (class_cls)
    env->DeleteLocalRef(class_cls);
  if (iface_cls)
    env->DeleteLocalRef(iface_cls);
  if (handler_cls)
    env->DeleteLocalRef(handler_cls);
  if (real)
    env->DeleteLocalRef(real);
  if (singleton)
    env->DeleteLocalRef(singleton);
  if (singleton_cls)
    env->DeleteLocalRef(singleton_cls);
  if (ac_cls)
    env->DeleteLocalRef(ac_cls);
}

}  // namespace desk::host
