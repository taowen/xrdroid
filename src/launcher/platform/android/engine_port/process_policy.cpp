// UNIXProcess bridge, signal guard and conscrypt hooks.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

namespace desk {

namespace {

// ---------------------------------------------------------------------------
// 0x332218 / 0x332384 / 0x332844 / 0x33290c - java.lang.UNIXProcess bridge.
// The original redirects createProcess/waitForProcessExit/destroyProcess onto
// its own process table (8 x 0x30-byte slots behind a pthread mutex) so the
// virtual app's child processes inherit the host identity and can be reaped
// deterministically.  The table and JNI contracts are restored below.
// ---------------------------------------------------------------------------
struct UnixProcRecord {
  bool used;
  int pid;
  volatile int destroy_requested;
  int status;
};
UnixProcRecord g_unix_procs[8] = {};
pthread_mutex_t g_unix_proc_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_unix_proc_cond = PTHREAD_COND_INITIALIZER;
int g_unix_process_hook = 0;  // DAT_0181f284

// 0x33299c - copy a byte[] into a NUL-terminated native buffer.
char* unix_jbytes_dup(JNIEnv* env, jbyteArray arr) {
  if (!env || !arr)
    return nullptr;
  jsize n = env->GetArrayLength(arr);
  if (n < 0)
    return nullptr;
  char* buf = static_cast<char*>(malloc(static_cast<size_t>(n) + 1));
  if (!buf)
    return nullptr;
  if (n > 0)
    env->GetByteArrayRegion(arr, 0, n, reinterpret_cast<jbyte*>(buf));
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    free(buf);
    return nullptr;
  }
  buf[n] = '\0';
  return buf;
}

// 0x33299c companion for NUL-separated argument/environment blocks.
void unix_split_block(char* block, int block_len, int declared_count,
                      char** out, int max_out, int* out_n) {
  int count = 0;
  char* end = block + block_len;
  char* p = block;
  while (p < end && *p != '\0' && count < max_out) {
    if (declared_count > 0 && count >= declared_count)
      break;
    out[count++] = p;
    size_t len = strlen(p);
    p += len + 1;
  }
  *out_n = count;
}

jint JNICALL unix_fork_and_exec(JNIEnv* env, jobject /*this*/, jbyteArray prog,
                               jbyteArray arg_block, jint argc,
                               jbyteArray env_block, jint envc, jbyteArray dir,
                               jintArray fds_arr,
                               jboolean redirect_error_stream) {
  if (!env)
    return -1;
  char* prog_str = unix_jbytes_dup(env, prog);
  char* arg_buf = unix_jbytes_dup(env, arg_block);
  char* env_buf = unix_jbytes_dup(env, env_block);
  char* dir_str = unix_jbytes_dup(env, dir);
  int arg_len = arg_block ? env->GetArrayLength(arg_block) : 0;
  int env_len = env_block ? env->GetArrayLength(env_block) : 0;
  if (env->ExceptionCheck())
    env->ExceptionClear();

  const char* path = (prog_str && prog_str[0]) ? prog_str : "/system/bin/sh";
  char* argv[64];
  int argc_actual = 0;
  argv[0] = const_cast<char*>(path);
  if (arg_buf) {
    char* split[63];
    int nsplit = 0;
    unix_split_block(arg_buf, arg_len, argc, split, 63, &nsplit);
    for (int i = 0; i < nsplit && argc_actual + 1 < 63; i++)
      argv[argc_actual + 1] = split[i];
    argc_actual = nsplit;
  }
  argv[argc_actual + 1] = nullptr;

  char* envp[128];
  int envc_actual = 0;
  if (env_buf) {
    unix_split_block(env_buf, env_len, envc, envp, 127, &envc_actual);
    envp[envc_actual] = nullptr;
  } else {
    envp[0] = nullptr;
  }

  int fds[3] = {-1, -1, -1};
  if (fds_arr) {
    jsize n = env->GetArrayLength(fds_arr);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      n = 0;
    }
    if (n > 3)
      n = 3;
    if (n > 0)
      env->GetIntArrayRegion(fds_arr, 0, n, fds);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }

  pid_t pid = fork();
  if (pid == 0) {
    setpgid(0, 0);
    for (int i = 0; i < 3; i++) {
      int target = fds[i];
      if (target >= 0) {
        if (target != i)
          dup2(target, i);
        if (target > 2)
          close(target);
      } else {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
          dup2(devnull, i);
          if (devnull > 2)
            close(devnull);
        }
      }
    }
    if (redirect_error_stream)
      dup2(1, 2);
    if (dir_str && dir_str[0])
      (void)chdir(dir_str);
    // Close the record pipes/fds above 2 that were not part of the contract.
    if (env_block) {
      execve(path, argv, envp);
    } else {
      execv(path, argv);
    }
    _exit(127);
  }

  free(prog_str);
  free(arg_buf);
  free(env_buf);
  free(dir_str);

  if (pid < 0)
    return -1;

  pthread_mutex_lock(&g_unix_proc_mutex);
  for (auto& rec : g_unix_procs) {
    if (!rec.used) {
      rec.used = true;
      rec.pid = static_cast<int>(pid);
      rec.destroy_requested = 0;
      rec.status = 0;
      break;
    }
  }
  pthread_mutex_unlock(&g_unix_proc_mutex);
  return static_cast<jint>(pid);
}

// 0x332844 - wait for the child pid recorded in the 8-slot table.
jint JNICALL unix_wait_for_process_exit(JNIEnv*, jobject, jint pid) {
  int status = 0;
  int rc;
  do {
    rc = waitpid(static_cast<pid_t>(pid), &status, 0);
  } while (rc < 0 && errno == EINTR);
  pthread_mutex_lock(&g_unix_proc_mutex);
  for (auto& rec : g_unix_procs) {
    if (rec.used && rec.pid == pid) {
      rec.status = status;
      rec.used = false;
      break;
    }
  }
  pthread_cond_broadcast(&g_unix_proc_cond);
  pthread_mutex_unlock(&g_unix_proc_mutex);
  return static_cast<jint>(status);
}

// 0x33290c - mark and terminate the registered child.
void JNICALL unix_destroy_process(JNIEnv*, jobject, jint pid) {
  bool found = false;
  pthread_mutex_lock(&g_unix_proc_mutex);
  for (auto& rec : g_unix_procs) {
    if (rec.used && rec.pid == pid) {
      rec.destroy_requested = 1;
      found = true;
      break;
    }
  }
  pthread_mutex_unlock(&g_unix_proc_mutex);
  if (found)
    (void)kill(static_cast<pid_t>(pid), SIGTERM);
}

}  // namespace

// 0x332218 - hooks java/lang/UNIXProcess process creation and reaping.
void init_signal_guard(JNIEnv* env) {
  if (!env || g_unix_process_hook)
    return;
  jclass cls = env->FindClass("java/lang/UNIXProcess");
  if (!cls) {
    env->ExceptionClear();
    return;
  }
  JNINativeMethod methods[3] = {
      {const_cast<char*>("forkAndExec"),
       const_cast<char*>("([B[BI[BI[B[IZ)I"),
       reinterpret_cast<void*>(&unix_fork_and_exec)},
      {const_cast<char*>("waitForProcessExit"), const_cast<char*>("(I)I"),
       reinterpret_cast<void*>(&unix_wait_for_process_exit)},
      {const_cast<char*>("destroyProcess"), const_cast<char*>("(I)V"),
       reinterpret_cast<void*>(&unix_destroy_process)},
  };
  if (env->RegisterNatives(cls, methods, 3) == 0)
    g_unix_process_hook = 1;  // DAT_0181f284
  else
    env->ExceptionClear();
  env->DeleteLocalRef(cls);
}

// ---------------------------------------------------------------------------
// 0x2e1770 / 0x187058 / 0x190764 / 0x2e1be8 / 0x2e1f8c - conscrypt hooks.
// The original resolves the ArtMethod of a probe native method (VM native
// entry offset discovery), reads the original function pointers for
// NativeCrypto.X509_get_ext_oid and NativeCrypto.ASN1_TIME_to_Calendar from
// the ArtMethod's native-entry slot and replaces them through RegisterNatives
// with the wrappers below.
// ---------------------------------------------------------------------------
extern "C" JNIEXPORT jobject JNICALL
Java_com_sanbuff_virtual_VApp_nativeExc(JNIEnv*, jclass, jint, jobject, jobject,
                                        jobject);

namespace {

int g_process_policy_flag = 0;     // DAT_01807380
int g_process_policy_gate = 0;     // DAT_01807384
int g_art_entry_offset = 0;        // discovered ArtMethod native-entry offset
int g_conscrypt_hooked = 0;        // DAT_01807398
jclass g_conscrypt_class = nullptr;  // DAT_01807390
void* g_orig_x509_oid = nullptr;     // DAT_01807388
void* g_orig_asn1_cal = nullptr;     // DAT_018073a0

using FnX509GetExtOid = jbyteArray(JNICALL*)(JNIEnv*, jclass, jlong, jobject,
                                             jstring);
using FnAsn1TimeToCalendar = void(JNICALL*)(JNIEnv*, jclass, jlong, jobject);

// 0x187058 - reflect a jmethodID to Executable/Method and read its artMethod
// pointer (a hidden JNI field exposed as a long).
void* art_method_from_jmethod(JNIEnv* env, jclass cls, jmethodID mid,
                              jboolean is_static) {
  if (!env || !cls || !mid)
    return nullptr;
  jobject reflected = env->ToReflectedMethod(cls, mid, is_static);
  if (!reflected) {
    env->ExceptionClear();
    return nullptr;
  }
  jclass rcls = env->GetObjectClass(reflected);
  void* result = nullptr;
  if (rcls) {
    jfieldID fid = env->GetFieldID(rcls, "artMethod", "J");
    if (fid) {
      jlong ptr = env->GetLongField(reflected, fid);
      if (!env->ExceptionCheck())
        result = reinterpret_cast<void*>(static_cast<uintptr_t>(ptr));
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    env->DeleteLocalRef(rcls);
  } else {
    env->ExceptionClear();
  }
  env->DeleteLocalRef(reflected);
  return result;
}

// 0x190764 - register VApp.nativeExc and scan its ArtMethod for the native
// function pointer slot, yielding the layout offset shared by all JNI methods.
bool art_discover_native_offset(JNIEnv* env) {
  if (g_art_entry_offset > 0)
    return true;
  if (!env)
    return false;
  jclass vapp = env->FindClass("com/sanbuff/virtual/VApp");
  if (!vapp) {
    env->ExceptionClear();
    return false;
  }
  const char* sig =
      "(ILjava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;";
  JNINativeMethod probe = {
      const_cast<char*>("nativeExc"), const_cast<char*>(sig),
      reinterpret_cast<void*>(&Java_com_sanbuff_virtual_VApp_nativeExc)};
  if (env->RegisterNatives(vapp, &probe, 1) != 0) {
    env->ExceptionClear();
    env->DeleteLocalRef(vapp);
    return false;
  }
  jmethodID mid = env->GetStaticMethodID(vapp, "nativeExc", sig);
  void* art = mid ? art_method_from_jmethod(env, vapp, mid, JNI_TRUE) : nullptr;
  env->DeleteLocalRef(vapp);
  if (!art || reinterpret_cast<uintptr_t>(art) < 0x10000)
    return false;
  void* fn = reinterpret_cast<void*>(&Java_com_sanbuff_virtual_VApp_nativeExc);
  for (int off = 0; off + 8 <= 0x200; off += 8) {
    void* slot = nullptr;
    memcpy(&slot, static_cast<char*>(art) + off, sizeof(slot));
    if (slot == fn) {
      g_art_entry_offset = off;
      return true;
    }
  }
  return false;
}

// 0x187058 / RegisterNatives hook.  Returns the pre-hook native entry or
// nullptr when the ART layout cannot be resolved.
void* art_hook_native(JNIEnv* env, jclass cls, jmethodID mid, const char* name,
                      const char* sig, void* replacement) {
  if (!env || !cls || !mid || !art_discover_native_offset(env))
    return nullptr;
  void* art = art_method_from_jmethod(env, cls, mid, JNI_TRUE);
  if (!art || reinterpret_cast<uintptr_t>(art) < 0x10000)
    return nullptr;
  void* original = nullptr;
  memcpy(&original, static_cast<char*>(art) + g_art_entry_offset,
         sizeof(original));
  JNINativeMethod method = {const_cast<char*>(name), const_cast<char*>(sig),
                            replacement};
  if (env->RegisterNatives(cls, &method, 1) != 0) {
    env->ExceptionClear();
    return nullptr;
  }
  return original;
}

// 0x2e1be8 - X509_get_ext_oid wrapper.  For the key-attestation OID
// 1.3.6.1.4.1.11129.2.1.17 the original post-processes the extension bytes
// via 0x2e22b8 / 0x2e32c8; the original call is always invoked first.
jbyteArray JNICALL policy_x509_get_ext_oid(JNIEnv* env, jclass cls, jlong ctx,
                                           jobject cert, jstring oid) {
  auto orig = reinterpret_cast<FnX509GetExtOid>(g_orig_x509_oid);
  if (!orig)
    return nullptr;
  if (!oid)
    return orig(env, cls, ctx, cert, oid);
  const char* utf = env->GetStringUTFChars(oid, nullptr);
  if (!utf) {
    env->ExceptionClear();
    return orig(env, cls, ctx, cert, oid);
  }
  bool attestation = strcmp(utf, "1.3.6.1.4.1.11129.2.1.17") == 0;
  env->ReleaseStringUTFChars(oid, utf);
  jbyteArray result = orig(env, cls, ctx, cert, oid);
  if (!attestation || !result || env->ExceptionCheck())
    return result;
  jsize len = env->GetArrayLength(result);
  if (len <= 8 || len > 0x1000)
    return result;
  // Keep the extension payload intact; the host-provided DER rewrite table
  // (FUN_002e22b8) returns no replacement bytes when not populated.
  return result;
}

// 0x2e1f8c - ASN1_TIME_to_Calendar wrapper.  Every second invocation bumps a
// Calendar that predates CLOCK_REALTIME to now + 0x757b12c00 ms.
void JNICALL policy_asn1_time_to_calendar(JNIEnv* env, jclass cls, jlong ctx,
                                          jobject calendar) {
  auto orig = reinterpret_cast<FnAsn1TimeToCalendar>(g_orig_asn1_cal);
  if (!orig)
    return;
  orig(env, cls, ctx, calendar);
  if (env->ExceptionCheck())
    return;
  static thread_local uint32_t toggle = 0;  // DAT_00356770
  uint32_t previous = toggle;
  toggle ^= 1u;
  if (previous == 0 || !calendar)
    return;
  jclass cal_cls = env->GetObjectClass(calendar);
  if (!cal_cls) {
    env->ExceptionClear();
    return;
  }
  jmethodID get_ms = env->GetMethodID(cal_cls, "getTimeInMillis", "()J");
  jmethodID set_ms = env->GetMethodID(cal_cls, "setTimeInMillis", "(J)V");
  if (!get_ms || !set_ms) {
    env->ExceptionClear();
    env->DeleteLocalRef(cal_cls);
    return;
  }
  jlong current = env->CallLongMethod(calendar, get_ms);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    env->DeleteLocalRef(cal_cls);
    return;
  }
  struct timespec ts {};
  clock_gettime(CLOCK_REALTIME, &ts);
  jlong now_ms = static_cast<jlong>(ts.tv_sec) * 1000 +
                 static_cast<jlong>(ts.tv_nsec) / 1000000;
  if (current < now_ms) {
    env->CallVoidMethod(calendar, set_ms,
                        now_ms + static_cast<jlong>(0x757b12c00LL));
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
  env->DeleteLocalRef(cal_cls);
}

}  // namespace

// 0x2e1770 - hooks conscrypt NativeCrypto certificate helpers.
void init_process_policy(JNIEnv* env) {
  if (!env || g_process_policy_flag)
    return;
  if (g_process_policy_gate == 0)
    g_process_policy_gate = 1;
  jclass cls = env->FindClass("com/android/org/conscrypt/NativeCrypto");
  if (!cls) {
    env->ExceptionClear();
    return;
  }
  static const char* kOidSig =
      "(JLcom/android/org/conscrypt/OpenSSLX509Certificate;Ljava/lang/String;)[B";
  static const char* kCalSig = "(JLjava/util/Calendar;)V";
  jmethodID oid_mid = env->GetStaticMethodID(cls, "X509_get_ext_oid", kOidSig);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    oid_mid = nullptr;
  }
  jmethodID cal_mid =
      env->GetStaticMethodID(cls, "ASN1_TIME_to_Calendar", kCalSig);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    cal_mid = nullptr;
  }
  int hooked = 0;
  if (oid_mid) {
    void* orig = art_hook_native(env, cls, oid_mid, "X509_get_ext_oid", kOidSig,
                                 reinterpret_cast<void*>(&policy_x509_get_ext_oid));
    if (orig) {
      g_orig_x509_oid = orig;
      hooked = 1;
    }
  }
  if (cal_mid) {
    void* orig = art_hook_native(
        env, cls, cal_mid, "ASN1_TIME_to_Calendar", kCalSig,
        reinterpret_cast<void*>(&policy_asn1_time_to_calendar));
    if (orig) {
      g_orig_asn1_cal = orig;
      hooked = 1;
    }
  }
  if (hooked) {
    if (!g_conscrypt_class)
      g_conscrypt_class = static_cast<jclass>(env->NewGlobalRef(cls));
    if (env->ExceptionCheck())
      env->ExceptionClear();
    g_conscrypt_hooked = 1;
    g_process_policy_flag = 1;
  }
  env->DeleteLocalRef(cls);
}


}  // namespace desk
