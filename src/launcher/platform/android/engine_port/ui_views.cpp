// Agent UI helpers: JNI environment, view tree traversal, dump and screenshots.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"

namespace desk {

// ---------------------------------------------------------------------------
// JNI environment helper for worker/binder threads
// ---------------------------------------------------------------------------
JNIEnv* attach_current_env(bool* attached) {
  if (attached)
    *attached = false;
  if (!g_vm)
    return nullptr;
  JNIEnv* env = nullptr;
  jint rc = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
  if (rc == JNI_OK && env)
    return env;
  // Only a detached thread may be attached; version/other errors must be
  // reported instead of being treated as "needs attach".
  if (rc != JNI_EDETACHED)
    return nullptr;
  if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env)
    return nullptr;
  if (attached)
    *attached = true;
  return env;
}

void detach_current_env(bool attached) {
  if (attached && g_vm)
    g_vm->DetachCurrentThread();
}

void jni_clear_exc(JNIEnv* env) {
  if (env && env->ExceptionCheck())
    env->ExceptionClear();
}

// ---------------------------------------------------------------------------
// Agent UI helpers: Activity / view hierarchy / WebView access
// ---------------------------------------------------------------------------
jobject p_call_object(JNIEnv* env, jobject obj, const char* name,
                      const char* sig) {
  if (!env || !obj)
    return nullptr;
  jclass cls = env->GetObjectClass(obj);
  if (!cls)
    return nullptr;
  jmethodID mid = env->GetMethodID(cls, name, sig);
  jobject result = nullptr;
  if (mid)
    result = env->CallObjectMethod(obj, mid);
  jni_clear_exc(env);
  env->DeleteLocalRef(cls);
  return result;
}

std::string p_jstring(JNIEnv* env, jstring value) {
  std::string out;
  if (!env || !value)
    return out;
  const char* utf = env->GetStringUTFChars(value, nullptr);
  if (utf) {
    out = utf;
    env->ReleaseStringUTFChars(value, utf);
  }
  jni_clear_exc(env);
  return out;
}

std::string p_class_name(JNIEnv* env, jobject obj) {
  if (!env || !obj)
    return {};
  jclass cls = env->GetObjectClass(obj);
  if (!cls)
    return {};
  jclass class_cls = env->FindClass("java/lang/Class");
  std::string name;
  if (class_cls) {
    jmethodID mid = env->GetMethodID(class_cls, "getName",
                                     "()Ljava/lang/String;");
    if (mid) {
      jstring s = static_cast<jstring>(
          env->CallObjectMethod(static_cast<jobject>(cls), mid));
      name = p_jstring(env, s);
      if (s)
        env->DeleteLocalRef(s);
    }
    env->DeleteLocalRef(class_cls);
  }
  jni_clear_exc(env);
  env->DeleteLocalRef(cls);
  return name;
}

std::string p_object_string(JNIEnv* env, jobject obj) {
  if (!env || !obj)
    return {};
  jclass cls = env->GetObjectClass(obj);
  std::string out;
  if (cls) {
    jmethodID mid = env->GetMethodID(cls, "toString",
                                     "()Ljava/lang/String;");
    if (mid) {
      jstring s = static_cast<jstring>(env->CallObjectMethod(obj, mid));
      out = p_jstring(env, s);
      if (s)
        env->DeleteLocalRef(s);
    }
    env->DeleteLocalRef(cls);
  }
  jni_clear_exc(env);
  return out;
}

// 0x1a01a8 / 0x28b8bc / 0x28b15c: walk ActivityThread.mActivities by record
// token.  00256654 maps each record.token to its registry slot; the record
// matching FUN_0028ad70's current slot is preferred, otherwise the first live
// token is used.  0028b244 then resolves that token back through
// ArrayMap.get(token) and 0028b15c reads ActivityClientRecord.activity.
jobject current_stub_activity(JNIEnv* env) {
  if (!env)
    return nullptr;
  jclass at_cls = env->FindClass("android/app/ActivityThread");
  if (!at_cls) {
    jni_clear_exc(env);
    return nullptr;
  }
  jclass map_cls = nullptr;
  jobject map = nullptr;
  jobject selected_token = nullptr;
  jobject first_token = nullptr;
  jmethodID value_mid = nullptr;
  jmethodID get_mid = nullptr;
  jmethodID current_mid = env->GetStaticMethodID(
      at_cls, "currentActivityThread", "()Landroid/app/ActivityThread;");
  if (!current_mid) {
    jni_clear_exc(env);
  } else {
    jobject thread = env->CallStaticObjectMethod(at_cls, current_mid);
    if (env->ExceptionCheck()) {
      jni_clear_exc(env);
      thread = nullptr;
    }
    if (thread) {
      jfieldID acts_fid = env->GetFieldID(at_cls, "mActivities",
                                          "Landroid/util/ArrayMap;");
      if (!acts_fid) {
        jni_clear_exc(env);
      } else {
        map = env->GetObjectField(thread, acts_fid);
        if (env->ExceptionCheck()) {
          jni_clear_exc(env);
          map = nullptr;
        }
      }
      env->DeleteLocalRef(thread);
    }
  }
  int current_slot = engine_stub_lifecycle_index();
  if (map) {
    map_cls = env->GetObjectClass(map);
    jmethodID size_mid =
        map_cls ? env->GetMethodID(map_cls, "size", "()I") : nullptr;
    value_mid = map_cls ? env->GetMethodID(map_cls, "valueAt",
                                           "(I)Ljava/lang/Object;")
                        : nullptr;
    get_mid = map_cls ? env->GetMethodID(map_cls, "get",
                                         "(Ljava/lang/Object;)Ljava/lang/Object;")
                      : nullptr;
    if (env->ExceptionCheck() || !size_mid || !value_mid || !get_mid) {
      jni_clear_exc(env);
      value_mid = nullptr;
      get_mid = nullptr;
    } else {
      jint count = env->CallIntMethod(map, size_mid);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        count = 0;
      }
      for (jint i = 0; i < count && !selected_token; ++i) {
        jobject rec = env->CallObjectMethod(map, value_mid, i);
        if (env->ExceptionCheck()) {
          jni_clear_exc(env);
          if (rec)
            env->DeleteLocalRef(rec);
          continue;
        }
        if (!rec)
          continue;
        jclass rec_cls = env->GetObjectClass(rec);
        jfieldID tok_fid = rec_cls
                               ? env->GetFieldID(rec_cls, "token",
                                                 "Landroid/os/IBinder;")
                               : nullptr;
        if (!tok_fid)
          jni_clear_exc(env);
        jobject token = tok_fid ? env->GetObjectField(rec, tok_fid) : nullptr;
        if (env->ExceptionCheck()) {
          jni_clear_exc(env);
          if (token)
            env->DeleteLocalRef(token);
          token = nullptr;
        }
        if (rec_cls)
          env->DeleteLocalRef(rec_cls);
        env->DeleteLocalRef(rec);
        if (!token)
          continue;
        int slot = engine_stub_slot_of_token(env, token);
        if (slot > 0) {
          if (!first_token)
            first_token = env->NewLocalRef(token);
          if (current_slot > 0 && slot == current_slot)
            selected_token = env->NewLocalRef(token);
        }
        env->DeleteLocalRef(token);
      }
      if (!selected_token && first_token) {
        selected_token = first_token;
        first_token = nullptr;
      }
      if (first_token)
        env->DeleteLocalRef(first_token);
    }
  }
  jobject activity = nullptr;
  if (map && selected_token && get_mid) {
    jobject rec = env->CallObjectMethod(map, get_mid, selected_token);
    if (env->ExceptionCheck()) {
      jni_clear_exc(env);
      rec = nullptr;
    }
    if (rec) {
      jclass rec_cls = env->GetObjectClass(rec);
      jfieldID act_fid =
          rec_cls ? env->GetFieldID(rec_cls, "activity",
                                    "Landroid/app/Activity;")
                  : nullptr;
      if (!act_fid)
        jni_clear_exc(env);
      activity = act_fid ? env->GetObjectField(rec, act_fid) : nullptr;
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        if (activity)
          env->DeleteLocalRef(activity);
        activity = nullptr;
      }
      if (rec_cls)
        env->DeleteLocalRef(rec_cls);
      env->DeleteLocalRef(rec);
    }
  }
  if (selected_token)
    env->DeleteLocalRef(selected_token);
  if (map_cls)
    env->DeleteLocalRef(map_cls);
  if (map)
    env->DeleteLocalRef(map);
  env->DeleteLocalRef(at_cls);
  jni_clear_exc(env);
  return activity;
}

jobject activity_decor_view(JNIEnv* env, jobject activity) {
  if (!env || !activity)
    return nullptr;
  jobject window = p_call_object(env, activity, "getWindow",
                                  "()Landroid/view/Window;");
  if (!window)
    return nullptr;
  jobject decor = p_call_object(env, window, "getDecorView",
                                "()Landroid/view/View;");
  env->DeleteLocalRef(window);
  return decor;
}

// View hierarchy traversal and serialization ported from:
//   001a46cc normal dump, 001a6114 / 001a745c fingerprint dump,
//   001a78b8 / 001a7a80 / 001a7ca0 Compose virtual nodes.
namespace {
constexpr int kMaxSnapshotNodes = 1500;
constexpr int kMaxFingerprintNodes = 600;
constexpr int kComposeMaxVirtualDepth = 0x29;
constexpr int kComposeMaxVirtualNodes = 200;
constexpr size_t kDumpBufferMaxBytes = 2 * 1024 * 1024;

int g_dump_snapshot_seq = 0;
std::vector<jobject> g_dump_snapshot_nodes;
jobject g_dump_root_view = nullptr;

void clear_snapshot_nodes(JNIEnv* env) {
  if (!env)
    return;
  for (jobject node : g_dump_snapshot_nodes) {
    if (node)
      env->DeleteGlobalRef(node);
  }
  g_dump_snapshot_nodes.clear();
}

// Mirrors the original growable output buffer (FUN_001a5e1c appended through
// FUN_001a431c / FUN_001a5f78): growth includes the trailing NUL byte and
// fails once the capacity would exceed 2 MiB.
struct DumpBuffer {
  std::string* out = nullptr;
  bool error = false;

  explicit DumpBuffer(std::string* value) : out(value) {}

  bool ok() const { return out != nullptr && !error; }

  void append(const char* data, size_t len) {
    if (!ok() || len == 0)
      return;
    if (out->size() + len + 1 > kDumpBufferMaxBytes) {
      error = true;
      return;
    }
    out->append(data, len);
  }

  void append(const char* data) {
    if (data)
      append(data, strlen(data));
  }

  void push(char c) { append(&c, 1); }

  void append_number(long long value) {
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%lld", value);
    if (n > 0)
      append(buf, static_cast<size_t>(n));
  }

  // FUN_001a4444: utf-8 boundary aware limit, then JSON escaping.  Backspace
  // and form feed are written as \u00XX like the original; only tab, LF and
  // CR keep their short escapes.
  void append_escaped(const std::string& value, size_t max_bytes) {
    if (!ok())
      return;
    size_t len = value.size();
    if (len > max_bytes) {
      len = max_bytes;
      while (len > 0 &&
             (static_cast<unsigned char>(value[len]) & 0xc0) == 0x80)
        --len;
    }
    static const char kHex[] = "0123456789abcdef";
    push('"');
    for (size_t i = 0; i < len && ok(); ++i) {
      unsigned char c = static_cast<unsigned char>(value[i]);
      switch (c) {
        case '\t':
          append("\\t", 2);
          break;
        case '\n':
          append("\\n", 2);
          break;
        case '\r':
          append("\\r", 2);
          break;
        case '"':
          append("\\\"", 2);
          break;
        case '\\':
          append("\\\\", 2);
          break;
        default:
          if (c < 0x20) {
            char esc[6] = {'\\', 'u', '0', '0', kHex[(c >> 4) & 0xf],
                           kHex[c & 0xf]};
            append(esc, sizeof(esc));
          } else {
            push(static_cast<char>(c));
          }
          break;
      }
    }
    push('"');
  }
};

std::string truncate_bytes(const std::string& value, size_t max_len) {
  if (value.size() <= max_len)
    return value;
  return value.substr(0, max_len);
}

bool call_bool_noarg(JNIEnv* env, jobject obj, jclass cls, const char* name) {
  if (!env || !cls)
    return false;
  jmethodID mid = env->GetMethodID(cls, name, "()Z");
  if (!mid) {
    jni_clear_exc(env);
    return false;
  }
  jboolean value = env->CallBooleanMethod(obj, mid);
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    return false;
  }
  return value != JNI_FALSE;
}

bool call_bool_arg(JNIEnv* env, jobject obj, jclass cls, const char* name,
                   int arg) {
  if (!env || !cls)
    return false;
  jmethodID mid = env->GetMethodID(cls, name, "(I)Z");
  if (!mid) {
    jni_clear_exc(env);
    return false;
  }
  jboolean value = env->CallBooleanMethod(obj, mid, static_cast<jint>(arg));
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    return false;
  }
  return value != JNI_FALSE;
}

int call_int_noarg(JNIEnv* env, jobject obj, jclass cls, const char* name,
                   int fallback = 0) {
  if (!env || !cls)
    return fallback;
  jmethodID mid = env->GetMethodID(cls, name, "()I");
  if (!mid) {
    jni_clear_exc(env);
    return fallback;
  }
  jint value = env->CallIntMethod(obj, mid);
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    return fallback;
  }
  return value;
}

bool is_instance_of_name(JNIEnv* env, jobject obj, const char* class_name) {
  if (!env || !obj || !class_name)
    return false;
  jclass cls = env->FindClass(class_name);
  if (!cls) {
    jni_clear_exc(env);
    return false;
  }
  jboolean result = env->IsInstanceOf(obj, cls);
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    result = JNI_FALSE;
  }
  env->DeleteLocalRef(cls);
  return result == JNI_TRUE;
}

std::string read_string_method(JNIEnv* env, jobject obj, jclass cls,
                               const char* name, const char* sig) {
  std::string out;
  if (!env || !obj || !cls)
    return out;
  jmethodID mid = env->GetMethodID(cls, name, sig);
  if (!mid) {
    jni_clear_exc(env);
    return out;
  }
  jobject value = env->CallObjectMethod(obj, mid);
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    if (value)
      env->DeleteLocalRef(value);
    return out;
  }
  if (value) {
    if (strcmp(sig, "()Ljava/lang/String;") == 0)
      out = p_jstring(env, static_cast<jstring>(value));
    else
      out = p_object_string(env, value);
    env->DeleteLocalRef(value);
  }
  return out;
}

void read_geometry(JNIEnv* env, jobject view, jclass cls, int* left, int* top,
                   int* width, int* height) {
  *left = 0;
  *top = 0;
  *width = 0;
  *height = 0;
  if (!env || !view || !cls)
    return;
  jintArray loc = env->NewIntArray(2);
  if (loc) {
    jmethodID mid =
        env->GetMethodID(cls, "getLocationOnScreen", "([I)V");
    if (mid) {
      env->CallVoidMethod(view, mid, loc);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
      } else {
        jint vals[2] = {0, 0};
        env->GetIntArrayRegion(loc, 0, 2, vals);
        if (env->ExceptionCheck()) {
          jni_clear_exc(env);
        } else {
          *left = vals[0];
          *top = vals[1];
        }
      }
    } else {
      jni_clear_exc(env);
    }
    env->DeleteLocalRef(loc);
  }
  jni_clear_exc(env);
  *width = call_int_noarg(env, view, cls, "getWidth", 0);
  *height = call_int_noarg(env, view, cls, "getHeight", 0);
}

bool node_intersects_screen(int left, int top, int width, int height,
                            int screen_w, int screen_h) {
  if (width < 1 || height < 1)
    return true;
  return left + width > 0 && top + height > 0 && left < screen_w &&
         top < screen_h;
}

bool has_scroll_class_hint(const std::string& class_name) {
  static const char* const kHints[] = {"Scroll",   "Recycler", "ViewPager",
                                       "ListView", "GridView", "WebView",
                                       "Pager"};
  for (const char* hint : kHints) {
    if (class_name.find(hint) != std::string::npos)
      return true;
  }
  return false;
}

bool compute_scrollable(JNIEnv* env, jobject view, jclass cls,
                        const std::string& class_name) {
  bool candidate = has_scroll_class_hint(class_name);
  if (!candidate) {
    if (is_instance_of_name(env, view, "android/view/ViewGroup") &&
        call_bool_noarg(env, view, cls, "isScrollContainer"))
      candidate = true;
  }
  if (!candidate)
    return false;
  if (call_bool_arg(env, view, cls, "canScrollVertically", -1))
    return true;
  if (call_bool_arg(env, view, cls, "canScrollVertically", 1))
    return true;
  if (call_bool_arg(env, view, cls, "canScrollHorizontally", -1))
    return true;
  if (call_bool_arg(env, view, cls, "canScrollHorizontally", 1))
    return true;
  return false;
}

void write_fp_node(DumpBuffer* buf, int index, const std::string& class_name,
                   const std::string& text, const std::string& desc, int left,
                   int top, int width, int height, bool clickable,
                   bool editable, bool selected, bool checked, bool checkable,
                   bool scrollable, int depth, bool in_scroll,
                   const std::string& hint, const std::string& url,
                   const std::string& title) {
  if (!buf)
    return;
  if (index > 0)
    buf->push(',');
  buf->append("{\"i\":");
  buf->append_number(index);
  buf->append(",\"c\":");
  buf->append_escaped(truncate_bytes(class_name, 159), 160);
  buf->append(",\"t\":");
  buf->append_escaped(truncate_bytes(text, 200), 200);
  buf->append(",\"d\":");
  buf->append_escaped(truncate_bytes(desc, 120), 120);
  char geo[512];
  snprintf(geo, sizeof(geo),
           ",\"b\":[%d,%d,%d,%d],\"k\":%d,\"e\":%d,\"v\":0,\"s\":%d,"
           "\"x\":%d,\"q\":%d,\"sc\":%d,\"dep\":%d,\"p\":-1,\"isc\":%d",
           left, top, width, height, clickable ? 1 : 0, editable ? 1 : 0,
           selected ? 1 : 0, checked ? 1 : 0, checkable ? 1 : 0,
           scrollable ? 1 : 0, depth, in_scroll ? 1 : 0);
  buf->append(geo);
  std::string h = truncate_bytes(hint, 120);
  if (!h.empty()) {
    buf->append(",\"h\":");
    buf->append_escaped(h, 120);
  }
  std::string u = truncate_bytes(url, 200);
  if (!u.empty()) {
    buf->append(",\"u\":");
    buf->append_escaped(u, 200);
  }
  std::string ti = truncate_bytes(title, 120);
  if (!ti.empty()) {
    buf->append(",\"ti\":");
    buf->append_escaped(ti, 120);
  }
  buf->push('}');
}

void walk_compose_children(JNIEnv* env, jobject provider, jobject node_info,
                           int depth, bool scroll_ancestor, DumpBuffer* buf,
                           int screen_w, int screen_h, int* node_count,
                           int* compose_count, int virtual_depth);

void append_compose_node(JNIEnv* env, jobject provider, jint virtual_id,
                         int depth, bool scroll_ancestor, DumpBuffer* buf,
                         int screen_w, int screen_h, int* node_count,
                         int* compose_count, int virtual_depth) {
  if (!env || !provider || !buf || !node_count || !compose_count)
    return;
  if (!buf->ok() || *node_count >= kMaxFingerprintNodes ||
      *compose_count >= kComposeMaxVirtualNodes ||
      virtual_depth >= kComposeMaxVirtualDepth)
    return;

  jclass provider_cls = env->GetObjectClass(provider);
  jobject info = nullptr;
  if (provider_cls) {
    jmethodID create = env->GetMethodID(
        provider_cls, "createAccessibilityNodeInfo",
        "(I)Landroid/view/accessibility/AccessibilityNodeInfo;");
    if (create) {
      info = env->CallObjectMethod(provider, create, virtual_id);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        if (info) {
          env->DeleteLocalRef(info);
          info = nullptr;
        }
      }
    } else {
      jni_clear_exc(env);
    }
    env->DeleteLocalRef(provider_cls);
  } else {
    jni_clear_exc(env);
  }
  if (!info)
    return;

  ++(*compose_count);
  jclass info_cls = env->GetObjectClass(info);
  if (!info_cls)
    jni_clear_exc(env);

  int left = 0, top = 0, width = 0, height = 0;
  if (info_cls) {
    jclass rect_cls = env->FindClass("android/graphics/Rect");
    if (rect_cls) {
      jmethodID rect_init = env->GetMethodID(rect_cls, "<init>", "()V");
      if (rect_init) {
        jobject rect = env->NewObject(rect_cls, rect_init);
        if (env->ExceptionCheck()) {
          jni_clear_exc(env);
          rect = nullptr;
        }
        if (rect) {
          jmethodID bounds_mid = env->GetMethodID(
              info_cls, "getBoundsInScreen",
              "(Landroid/graphics/Rect;)V");
          if (bounds_mid) {
            env->CallVoidMethod(info, bounds_mid, rect);
            if (env->ExceptionCheck()) {
              jni_clear_exc(env);
            } else {
              jfieldID fl = env->GetFieldID(rect_cls, "left", "I");
              jfieldID ft = env->GetFieldID(rect_cls, "top", "I");
              jfieldID fr = env->GetFieldID(rect_cls, "right", "I");
              jfieldID fb = env->GetFieldID(rect_cls, "bottom", "I");
              if (fl && ft && fr && fb) {
                jint l = env->GetIntField(rect, fl);
                jint t = env->GetIntField(rect, ft);
                jint r = env->GetIntField(rect, fr);
                jint b = env->GetIntField(rect, fb);
                if (env->ExceptionCheck()) {
                  jni_clear_exc(env);
                } else {
                  left = l;
                  top = t;
                  width = r - l;
                  height = b - t;
                }
              } else {
                jni_clear_exc(env);
              }
            }
          } else {
            jni_clear_exc(env);
          }
          env->DeleteLocalRef(rect);
        }
      } else {
        jni_clear_exc(env);
      }
      env->DeleteLocalRef(rect_cls);
    } else {
      jni_clear_exc(env);
    }
  }

  if (!node_intersects_screen(left, top, width, height, screen_w, screen_h)) {
    if (info_cls)
      env->DeleteLocalRef(info_cls);
    env->DeleteLocalRef(info);
    return;
  }

  std::string class_name;
  std::string text;
  std::string desc;
  std::string hint;
  bool clickable = false;
  bool selected = false;
  bool editable = false;
  bool checkable = false;
  bool checked = false;
  bool scrollable = false;
  if (info_cls) {
    class_name = read_string_method(
        env, info, info_cls, "getClassName", "()Ljava/lang/CharSequence;");
    text = read_string_method(env, info, info_cls, "getText",
                              "()Ljava/lang/CharSequence;");
    desc = read_string_method(env, info, info_cls, "getContentDescription",
                              "()Ljava/lang/CharSequence;");
    clickable = call_bool_noarg(env, info, info_cls, "isClickable");
    selected = call_bool_noarg(env, info, info_cls, "isSelected");
    editable = call_bool_noarg(env, info, info_cls, "isEditable");
    checkable = call_bool_noarg(env, info, info_cls, "isCheckable");
    checked = call_bool_noarg(env, info, info_cls, "isChecked");
    scrollable = call_bool_noarg(env, info, info_cls, "isScrollable");
    if (editable)
      hint = read_string_method(env, info, info_cls, "getHintText",
                                "()Ljava/lang/CharSequence;");
  }
  if (class_name.empty())
    class_name = "android.view.View";

  bool semantic = !text.empty() || !desc.empty() || clickable || editable ||
                  selected;
  if (semantic) {
    int index = *node_count;
    write_fp_node(buf, index, class_name, text, desc, left, top, width,
                  height, clickable, editable, selected, checked, checkable,
                  scrollable, depth, scroll_ancestor, hint, "", "");
    ++(*node_count);
  }

  if (info_cls && buf->ok() && *node_count < kMaxFingerprintNodes &&
      *compose_count < kComposeMaxVirtualNodes) {
    bool child_scroll = scroll_ancestor || scrollable;
    walk_compose_children(env, provider, info, depth + 1, child_scroll, buf,
                          screen_w, screen_h, node_count, compose_count,
                          virtual_depth);
  }
  if (info_cls)
    env->DeleteLocalRef(info_cls);
  env->DeleteLocalRef(info);
}

void walk_compose_children(JNIEnv* env, jobject provider, jobject node_info,
                           int depth, bool scroll_ancestor, DumpBuffer* buf,
                           int screen_w, int screen_h, int* node_count,
                           int* compose_count, int virtual_depth) {
  if (!env || !provider || !node_info || !buf || !node_count || !compose_count)
    return;
  if (!buf->ok() || *node_count >= kMaxFingerprintNodes ||
      *compose_count >= kComposeMaxVirtualNodes ||
      virtual_depth >= kComposeMaxVirtualDepth)
    return;
  jclass info_cls = env->GetObjectClass(node_info);
  if (!info_cls) {
    jni_clear_exc(env);
    return;
  }
  int child_count = call_int_noarg(env, node_info, info_cls, "getChildCount", 0);
  jmethodID child_id_mid =
      env->GetMethodID(info_cls, "getChildId", "(I)J");
  if (!child_id_mid)
    jni_clear_exc(env);
  for (int i = 0; i < child_count && *node_count < kMaxFingerprintNodes &&
                  *compose_count < kComposeMaxVirtualNodes && buf->ok();
       ++i) {
    if (!child_id_mid)
      break;
    jlong child_id =
        env->CallLongMethod(node_info, child_id_mid, static_cast<jint>(i));
    if (env->ExceptionCheck()) {
      jni_clear_exc(env);
      break;
    }
    append_compose_node(env, provider, static_cast<jint>(child_id), depth,
                        scroll_ancestor, buf, screen_w, screen_h, node_count,
                        compose_count, virtual_depth + 1);
  }
  env->DeleteLocalRef(info_cls);
}

void traverse_compose_root(JNIEnv* env, jobject view, int depth,
                           bool scroll_ancestor, DumpBuffer* buf, int screen_w,
                           int screen_h, int* node_count, int* compose_count) {
  if (!env || !view || !buf || !node_count || !compose_count)
    return;
  if (!buf->ok() || *node_count >= kMaxFingerprintNodes ||
      *compose_count >= kComposeMaxVirtualNodes)
    return;
  jclass view_cls = env->GetObjectClass(view);
  jobject provider = nullptr;
  if (view_cls) {
    jmethodID mid = env->GetMethodID(
        view_cls, "getAccessibilityNodeProvider",
        "()Landroid/view/accessibility/AccessibilityNodeProvider;");
    if (mid) {
      provider = env->CallObjectMethod(view, mid);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        if (provider) {
          env->DeleteLocalRef(provider);
          provider = nullptr;
        }
      }
    } else {
      jni_clear_exc(env);
    }
    env->DeleteLocalRef(view_cls);
  } else {
    jni_clear_exc(env);
  }
  if (!provider)
    return;

  jclass provider_cls = env->GetObjectClass(provider);
  jobject root = nullptr;
  if (provider_cls) {
    jmethodID create = env->GetMethodID(
        provider_cls, "createAccessibilityNodeInfo",
        "(I)Landroid/view/accessibility/AccessibilityNodeInfo;");
    if (create) {
      root = env->CallObjectMethod(provider, create, static_cast<jint>(-1));
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        if (root) {
          env->DeleteLocalRef(root);
          root = nullptr;
        }
      }
    } else {
      jni_clear_exc(env);
    }
    env->DeleteLocalRef(provider_cls);
  } else {
    jni_clear_exc(env);
  }
  if (root) {
    walk_compose_children(env, provider, root, depth, scroll_ancestor, buf,
                          screen_w, screen_h, node_count, compose_count, 0);
    env->DeleteLocalRef(root);
  }
  env->DeleteLocalRef(provider);
}

void append_fp_node_rec(JNIEnv* env, jobject view, int depth,
                        bool scroll_ancestor, DumpBuffer* buf, int screen_w,
                        int screen_h, int* node_count, int* compose_count) {
  if (!env || !view || !buf || !node_count || !compose_count)
    return;
  if (!buf->ok() || *node_count >= kMaxFingerprintNodes)
    return;
  jclass cls = env->GetObjectClass(view);
  if (!cls) {
    jni_clear_exc(env);
    return;
  }
  int visibility = call_int_noarg(env, view, cls, "getVisibility", 0);
  if (visibility != 0) {
    env->DeleteLocalRef(cls);
    return;
  }
  int left = 0, top = 0, width = 0, height = 0;
  read_geometry(env, view, cls, &left, &top, &width, &height);
  if (!node_intersects_screen(left, top, width, height, screen_w, screen_h)) {
    env->DeleteLocalRef(cls);
    return;
  }

  std::string class_name = p_class_name(env, view);
  bool clickable = call_bool_noarg(env, view, cls, "isClickable");
  bool selected = call_bool_noarg(env, view, cls, "isSelected");
  bool editable =
      is_instance_of_name(env, view, "android/widget/EditText");
  bool is_text_view =
      is_instance_of_name(env, view, "android/widget/TextView");
  bool checkable =
      is_instance_of_name(env, view, "android/widget/Checkable");
  bool checked = checkable && call_bool_noarg(env, view, cls, "isChecked");
  bool scrollable = compute_scrollable(env, view, cls, class_name);

  std::string text;
  std::string desc;
  std::string hint;
  std::string url;
  std::string title;
  if (is_text_view) {
    text = read_string_method(env, view, cls, "getText",
                              "()Ljava/lang/CharSequence;");
    if (editable)
      hint = read_string_method(env, view, cls, "getHint",
                                "()Ljava/lang/CharSequence;");
  }
  desc = read_string_method(env, view, cls, "getContentDescription",
                            "()Ljava/lang/CharSequence;");
  if (is_instance_of_name(env, view, "android/webkit/WebView")) {
    url = read_string_method(env, view, cls, "getUrl", "()Ljava/lang/String;");
    title =
        read_string_method(env, view, cls, "getTitle", "()Ljava/lang/String;");
  }

  bool semantic = !text.empty() || !desc.empty() || clickable || editable ||
                  selected || !url.empty();
  if (semantic) {
    int index = *node_count;
    write_fp_node(buf, index, class_name, text, desc, left, top, width,
                  height, clickable, editable, selected, checked, checkable,
                  scrollable, depth, scroll_ancestor, hint, url, title);
    ++(*node_count);
  }

  bool out_scroll = scroll_ancestor || scrollable;
  if ((class_name.find("ComposeView") != std::string::npos ||
       class_name.find("AndroidComposeView") != std::string::npos) &&
      buf->ok()) {
    traverse_compose_root(env, view, depth + 1, out_scroll, buf, screen_w,
                          screen_h, node_count, compose_count);
  }

  if (buf->ok() && *node_count < kMaxFingerprintNodes) {
    jmethodID count_mid = env->GetMethodID(cls, "getChildCount", "()I");
    if (count_mid) {
      jint child_count = env->CallIntMethod(view, count_mid);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        child_count = 0;
      }
      jmethodID at_mid =
          env->GetMethodID(cls, "getChildAt", "(I)Landroid/view/View;");
      if (at_mid) {
        for (jint i = 0; i < child_count && *node_count < kMaxFingerprintNodes &&
                        buf->ok();
             ++i) {
          jobject child = env->CallObjectMethod(view, at_mid, i);
          if (env->ExceptionCheck()) {
            jni_clear_exc(env);
            if (child)
              env->DeleteLocalRef(child);
            continue;
          }
          if (child) {
            append_fp_node_rec(env, child, depth + 1, out_scroll, buf,
                               screen_w, screen_h, node_count, compose_count);
            env->DeleteLocalRef(child);
          }
        }
      } else {
        jni_clear_exc(env);
      }
    } else {
      jni_clear_exc(env);
    }
  }
  env->DeleteLocalRef(cls);
}

void append_normal_node_rec(JNIEnv* env, jobject view, int parent_index,
                            int depth, DumpBuffer* buf, int screen_w,
                            int screen_h, int* next_index) {
  if (!env || !view || !buf || !next_index)
    return;
  if (!buf->ok() || *next_index >= kMaxSnapshotNodes)
    return;
  jclass cls = env->GetObjectClass(view);
  if (!cls) {
    jni_clear_exc(env);
    return;
  }
  int visibility = call_int_noarg(env, view, cls, "getVisibility", 0);
  // Normal tree skips GONE subtrees completely; INVISIBLE (4) is kept.
  if (visibility == 8) {
    env->DeleteLocalRef(cls);
    return;
  }
  if (!call_bool_noarg(env, view, cls, "isAttachedToWindow")) {
    env->DeleteLocalRef(cls);
    return;
  }
  int left = 0, top = 0, width = 0, height = 0;
  read_geometry(env, view, cls, &left, &top, &width, &height);
  if (!node_intersects_screen(left, top, width, height, screen_w, screen_h)) {
    env->DeleteLocalRef(cls);
    return;
  }

  std::string class_name = p_class_name(env, view);
  bool clickable = call_bool_noarg(env, view, cls, "isClickable");
  bool selected = call_bool_noarg(env, view, cls, "isSelected");
  bool editable =
      is_instance_of_name(env, view, "android/widget/EditText");
  bool is_text_view =
      is_instance_of_name(env, view, "android/widget/TextView");
  bool checkable =
      is_instance_of_name(env, view, "android/widget/Checkable");
  bool checked = checkable && call_bool_noarg(env, view, cls, "isChecked");
  bool scrollable = compute_scrollable(env, view, cls, class_name);

  std::string text;
  std::string desc;
  std::string hint;
  std::string url;
  std::string title;
  if (is_text_view) {
    text = read_string_method(env, view, cls, "getText",
                              "()Ljava/lang/CharSequence;");
    if (editable)
      hint = read_string_method(env, view, cls, "getHint",
                                "()Ljava/lang/CharSequence;");
  }
  desc = read_string_method(env, view, cls, "getContentDescription",
                            "()Ljava/lang/CharSequence;");
  if (is_instance_of_name(env, view, "android/webkit/WebView")) {
    url = read_string_method(env, view, cls, "getUrl", "()Ljava/lang/String;");
    title =
        read_string_method(env, view, cls, "getTitle", "()Ljava/lang/String;");
  }

  // Save the global reference before producing output or consuming an index.
  jobject global_ref = env->NewGlobalRef(view);
  if (!global_ref) {
    env->DeleteLocalRef(cls);
    return;
  }
  int index = *next_index;
  g_dump_snapshot_nodes.push_back(global_ref);
  *next_index = index + 1;

  if (index > 0)
    buf->push(',');
  buf->append("{\"i\":");
  buf->append_number(index);
  buf->append(",\"c\":");
  buf->append_escaped(truncate_bytes(class_name, 159), 160);
  buf->append(",\"t\":");
  buf->append_escaped(truncate_bytes(text, 200), 200);
  buf->append(",\"d\":");
  buf->append_escaped(truncate_bytes(desc, 120), 120);
  char geo[512];
  snprintf(geo, sizeof(geo),
           ",\"b\":[%d,%d,%d,%d],\"k\":%d,\"e\":%d,\"v\":%d,\"s\":%d,"
           "\"x\":%d,\"q\":%d,\"sc\":%d,\"dep\":%d,\"p\":%d",
           left, top, width, height, clickable ? 1 : 0, editable ? 1 : 0,
           visibility, selected ? 1 : 0, checked ? 1 : 0, checkable ? 1 : 0,
           scrollable ? 1 : 0, depth, parent_index);
  buf->append(geo);
  std::string h = truncate_bytes(hint, 120);
  if (!h.empty()) {
    buf->append(",\"h\":");
    buf->append_escaped(h, 120);
  }
  std::string u = truncate_bytes(url, 200);
  if (!u.empty()) {
    buf->append(",\"u\":");
    buf->append_escaped(u, 200);
  }
  std::string ti = truncate_bytes(title, 120);
  if (!ti.empty()) {
    buf->append(",\"ti\":");
    buf->append_escaped(ti, 120);
  }
  buf->push('}');

  if (buf->ok() && *next_index < kMaxSnapshotNodes) {
    jmethodID count_mid = env->GetMethodID(cls, "getChildCount", "()I");
    if (count_mid) {
      jint child_count = env->CallIntMethod(view, count_mid);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        child_count = 0;
      }
      jmethodID at_mid =
          env->GetMethodID(cls, "getChildAt", "(I)Landroid/view/View;");
      if (at_mid) {
        for (jint i = 0; i < child_count && *next_index < kMaxSnapshotNodes &&
                        buf->ok();
             ++i) {
          jobject child = env->CallObjectMethod(view, at_mid, i);
          if (env->ExceptionCheck()) {
            jni_clear_exc(env);
            if (child)
              env->DeleteLocalRef(child);
            continue;
          }
          if (child) {
            append_normal_node_rec(env, child, index, depth + 1, buf,
                                   screen_w, screen_h, next_index);
            env->DeleteLocalRef(child);
          }
        }
      } else {
        jni_clear_exc(env);
      }
    } else {
      jni_clear_exc(env);
    }
  }
  env->DeleteLocalRef(cls);
}

bool view_is_attached(JNIEnv* env, jobject view) {
  if (!env || !view)
    return false;
  jclass cls = env->GetObjectClass(view);
  if (!cls) {
    jni_clear_exc(env);
    return false;
  }
  bool attached = call_bool_noarg(env, view, cls, "isAttachedToWindow");
  env->DeleteLocalRef(cls);
  return attached;
}

void collect_views_rec(JNIEnv* env, jobject view, std::vector<jobject>* out,
                       int* count) {
  if (!env || !view || !out || !count || *count >= kMaxSnapshotNodes)
    return;
  out->push_back(env->NewLocalRef(view));
  ++(*count);
  jclass cls = env->GetObjectClass(view);
  if (!cls)
    return;
  jmethodID count_mid = env->GetMethodID(cls, "getChildCount", "()I");
  if (count_mid) {
    jint child_count = env->CallIntMethod(view, count_mid);
    if (env->ExceptionCheck()) {
      jni_clear_exc(env);
      env->DeleteLocalRef(cls);
      return;
    }
    jmethodID at_mid = env->GetMethodID(cls, "getChildAt",
                                        "(I)Landroid/view/View;");
    if (at_mid) {
      for (jint i = 0; i < child_count && *count < kMaxSnapshotNodes; ++i) {
        jobject child = env->CallObjectMethod(view, at_mid, i);
        if (env->ExceptionCheck()) {
          jni_clear_exc(env);
          if (child)
            env->DeleteLocalRef(child);
          continue;
        }
        if (child) {
          collect_views_rec(env, child, out, count);
          env->DeleteLocalRef(child);
        }
      }
    }
  }
  jni_clear_exc(env);
  env->DeleteLocalRef(cls);
}
}  // namespace

void collect_views(JNIEnv* env, jobject view, std::vector<jobject>* out,
                   int depth) {
  (void)depth;
  if (!env || !view || !out)
    return;
  int count = static_cast<int>(out->size());
  collect_views_rec(env, view, out, &count);
}

void free_view_list(JNIEnv* env, std::vector<jobject>* views) {
  if (!env || !views)
    return;
  for (jobject v : *views) {
    if (v)
      env->DeleteLocalRef(v);
  }
  views->clear();
}

// Compatibility wrapper used by callers that only have the view and a
// store_nodes flag.  store_nodes=true selects the normal 1500-node tree;
// store_nodes=false selects the fingerprint tree (which is semantically
// filtered and uses the 600-node/Compose path).
void append_node_json(JNIEnv* env, jobject view, int parent_index, int depth,
                      std::string* out, bool store_nodes, int* next_index) {
  if (!env || !view || !out || !next_index)
    return;
  DumpBuffer buf(out);
  if (store_nodes) {
    append_normal_node_rec(env, view, parent_index, depth, &buf, 1080, 1920,
                           next_index);
  } else {
    int node_count = *next_index;
    int compose_count = 0;
    append_fp_node_rec(env, view, depth, false, &buf, 1080, 1920, &node_count,
                       &compose_count);
    *next_index = node_count;
  }
}

int create_shared_result(const char* payload, size_t len, uint32_t code,
                         uint32_t nodes) {
  size_t total = len + 0x19;
  int fd = ASharedMemory_create("vdesk-agent-shm", total);
  if (fd < 0)
    return -1;
  void* map = mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (map == MAP_FAILED) {
    close(fd);
    return -1;
  }
  uint64_t magic = 0x144414456ULL;
  memcpy(map, &magic, sizeof(magic));
  memcpy(static_cast<char*>(map) + 8, &code, sizeof(code));
  memcpy(static_cast<char*>(map) + 12, &nodes, sizeof(nodes));
  uint32_t length32 = static_cast<uint32_t>(len);
  memcpy(static_cast<char*>(map) + 16, &length32, sizeof(length32));
  if (len && payload)
    memcpy(static_cast<char*>(map) + 24, payload, len);
  *(static_cast<char*>(map) + 24 + len) = '\0';
  munmap(map, total);
  return fd;
}

int build_dump_shared(JNIEnv* env, bool fp, int* out_code, int* out_nodes,
                      std::string* out_json, std::string* error_out) {
  if (out_code)
    *out_code = 0;
  if (out_nodes)
    *out_nodes = 0;
  if (out_json)
    out_json->clear();
  if (error_out)
    error_out->clear();
  if (!env || !out_json) {
    if (error_out)
      *error_out = "no JNIEnv";
    return -1;
  }
  jobject activity = current_stub_activity(env);
  if (!activity) {
    if (error_out)
      *error_out = "no virtual activity";
    return -3;
  }
  jobject decor = activity_decor_view(env, activity);
  if (!decor) {
    env->DeleteLocalRef(activity);
    if (error_out)
      *error_out = "no virtual activity";
    return -3;
  }
  jclass decor_cls = env->GetObjectClass(decor);
  int width = call_int_noarg(env, decor, decor_cls, "getWidth", 0);
  int height = call_int_noarg(env, decor, decor_cls, "getHeight", 0);
  if (decor_cls)
    env->DeleteLocalRef(decor_cls);
  if (width < 1)
    width = 0x438;
  if (height < 1)
    height = 0x780;

  int snapshot = 0;
  if (!fp) {
    snapshot = ++g_dump_snapshot_seq;
    clear_snapshot_nodes(env);
    if (g_dump_root_view) {
      env->DeleteGlobalRef(g_dump_root_view);
      g_dump_root_view = nullptr;
    }
    g_dump_root_view = env->NewGlobalRef(decor);
  }

  std::string json;
  json.reserve(4096);
  DumpBuffer buf(&json);
  std::string activity_name =
      truncate_bytes(p_class_name(env, activity), 159);
  if (fp) {
    buf.append("{\"snapshot\":0,\"fp\":1,\"screen\":[");
    buf.append_number(width);
    buf.push(',');
    buf.append_number(height);
    buf.append("],\"activity\":");
    buf.append_escaped(activity_name, 160);
    buf.append(",\"nodes\":[");
  } else {
    buf.append("{\"snapshot\":");
    buf.append_number(snapshot);
    buf.append(",\"activity\":");
    buf.append_escaped(activity_name, 160);
    buf.append(",\"nodes\":[");
  }

  int next_index = 0;
  int compose_count = 0;
  if (fp) {
    append_fp_node_rec(env, decor, 0, false, &buf, width, height, &next_index,
                       &compose_count);
  } else {
    append_normal_node_rec(env, decor, -1, 0, &buf, width, height,
                           &next_index);
  }
  buf.append("]}");
  env->DeleteLocalRef(decor);
  env->DeleteLocalRef(activity);

  if (buf.error || !buf.ok()) {
    if (error_out)
      *error_out = fp ? "fpdump 超过 2MB 上限" : "dump 超过 2MB 上限";
    return -1;
  }
  *out_json = json;

  // FUN_001a0294 stores the normal dump in the 50-slot cache before creating
  // the shared memory result; a shared-memory failure keeps the cached dump.
  if (!fp)
    dump_cache_store(out_json->c_str());

  int fd = create_shared_result(out_json->c_str(), out_json->size(),
                                static_cast<uint32_t>(snapshot),
                                static_cast<uint32_t>(next_index));
  if (fd < 0) {
    if (error_out)
      *error_out = "共享内存创建失败";
    return -1;
  }
  if (out_code)
    *out_code = snapshot;
  if (out_nodes)
    *out_nodes = next_index;
  return fd;
}

std::string build_dump_json(JNIEnv* env, bool compact) {
  int code = 0, nodes = 0;
  std::string json, err;
  int fd = build_dump_shared(env, compact, &code, &nodes, &json, &err);
  if (fd >= 0) {
    close(fd);
    return json;
  }
  return err;
}

int resolve_node_index(JNIEnv* env, int index, int snapshot, jobject* out_node,
                       std::string* error, int* out_error_code) {
  if (out_error_code)
    *out_error_code = 0;
  if (error)
    error->clear();
  if (out_node)
    *out_node = nullptr;
  if (!env) {
    if (error)
      *error = "NewLocalRef 失败";
    if (out_error_code)
      *out_error_code = -1;
    return -1;
  }
  if (snapshot != 0 && snapshot != g_dump_snapshot_seq) {
    if (error)
      *error = "stale snapshot（先重新 dump）";
    if (out_error_code)
      *out_error_code = -6;
    return -1;
  }
  if (index < 0 ||
      static_cast<size_t>(index) >= g_dump_snapshot_nodes.size() ||
      !g_dump_snapshot_nodes[static_cast<size_t>(index)]) {
    if (error)
      *error = "节点号无效";
    if (out_error_code)
      *out_error_code = -2;
    return -1;
  }
  jobject local =
      env->NewLocalRef(g_dump_snapshot_nodes[static_cast<size_t>(index)]);
  if (!local) {
    if (error)
      *error = "NewLocalRef 失败";
    if (out_error_code)
      *out_error_code = -1;
    return -1;
  }
  if (!view_is_attached(env, local)) {
    env->DeleteLocalRef(local);
    if (error)
      *error = "节点已不在窗口上";
    if (out_error_code)
      *out_error_code = -6;
    return -1;
  }
  if (g_dump_root_view) {
    jobject root =
        p_call_object(env, local, "getRootView", "()Landroid/view/View;");
    bool same = false;
    if (root) {
      same = env->IsSameObject(root, g_dump_root_view) != JNI_FALSE;
      env->DeleteLocalRef(root);
    }
    if (env->ExceptionCheck()) {
      jni_clear_exc(env);
      same = false;
    }
    if (!same) {
      env->DeleteLocalRef(local);
      if (error)
        *error = "节点不属于当前窗口";
      if (out_error_code)
        *out_error_code = -6;
      return -1;
    }
  }
  if (out_node)
    *out_node = local;
  return 0;
}

int dump_snapshot_sequence() { return g_dump_snapshot_seq; }

int find_view_index(JNIEnv* env, int index, std::vector<jobject>* views) {
  if (!env || index < 0 || !views)
    return -1;
  jobject node = nullptr;
  std::string err;
  if (resolve_node_index(env, index, 0, &node, &err, nullptr) != 0 || !node)
    return -1;
  views->push_back(node);
  return index;
}

// 0x1a2ffc - crop screenshot of the current virtual activity window into a
// PNG file: "shot <png path> [x y w h]".
int perform_shot_crop(JNIEnv* env, const char* text, std::string* out) {
  char path[512] = {};
  int rx = 0, ry = 0, rw = 0, rh = 0;
  int parsed = sscanf(text ? text : "", "%511s %d %d %d %d", path, &rx, &ry,
                      &rw, &rh);
  if (parsed < 1 || !path[0]) {
    *out = "用法: shot <png 路径> [x y w h]";
    return -2;
  }
  jobject activity = current_stub_activity(env);
  jobject decor = activity_decor_view(env, activity);
  if (activity)
    env->DeleteLocalRef(activity);
  if (!decor) {
    *out = "no virtual activity";
    return -3;
  }
  int vw = 0, vh = 0;
  jclass view_cls = env->GetObjectClass(decor);
  if (view_cls) {
    jmethodID wmid = env->GetMethodID(view_cls, "getWidth", "()I");
    jmethodID hmid = env->GetMethodID(view_cls, "getHeight", "()I");
    if (wmid)
      vw = env->CallIntMethod(decor, wmid);
    if (hmid)
      vh = env->CallIntMethod(decor, hmid);
  }
  jni_clear_exc(env);
  if (vw <= 0 || vh <= 0) {
    if (view_cls)
      env->DeleteLocalRef(view_cls);
    env->DeleteLocalRef(decor);
    *out = "窗口尺寸为 0";
    return -6;
  }
  if (rx < 0)
    rx = 0;
  if (ry < 0)
    ry = 0;
  if (rw <= 0)
    rw = vw - rx;
  if (rh <= 0)
    rh = vh - ry;
  if (rx + rw > vw)
    rw = vw - rx;
  if (ry + rh > vh)
    rh = vh - ry;
  if (rx >= vw || ry >= vh || rw < 1 || rh < 1) {
    if (view_cls)
      env->DeleteLocalRef(view_cls);
    env->DeleteLocalRef(decor);
    *out = "ERR 截取区域无效";
    return -2;
  }

  int result = -1;
  jobject bmp = nullptr, canvas = nullptr, fos = nullptr;
  jclass bmp_cls = env->FindClass("android/graphics/Bitmap");
  jclass cfg_cls = env->FindClass("android/graphics/Bitmap$Config");
  jclass canvas_cls = env->FindClass("android/graphics/Canvas");
  if (bmp_cls && cfg_cls && canvas_cls) {
    jfieldID argb = env->GetStaticFieldID(
        cfg_cls, "ARGB_8888", "Landroid/graphics/Bitmap$Config;");
    jmethodID create = env->GetStaticMethodID(
        bmp_cls, "createBitmap",
        "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    jmethodID canvas_ctor = env->GetMethodID(
        canvas_cls, "<init>", "(Landroid/graphics/Bitmap;)V");
    if (argb && create && canvas_ctor) {
      jobject cfg = env->GetStaticObjectField(cfg_cls, argb);
      bmp = env->CallStaticObjectMethod(bmp_cls, create, rw, rh, cfg);
      if (cfg)
        env->DeleteLocalRef(cfg);
      if (!bmp)
        jni_clear_exc(env);
      if (bmp) {
        canvas = env->NewObject(canvas_cls, canvas_ctor, bmp);
        if (!canvas)
          jni_clear_exc(env);
      }
    }
  }
  if (bmp && canvas) {
    jmethodID translate = env->GetMethodID(canvas_cls, "translate", "(FF)V");
    if (translate)
      env->CallVoidMethod(canvas, translate, static_cast<jfloat>(-rx),
                          static_cast<jfloat>(-ry));
    if (view_cls) {
      jmethodID draw = env->GetMethodID(view_cls, "draw",
                                        "(Landroid/graphics/Canvas;)V");
      if (draw) {
        env->CallVoidMethod(decor, draw, canvas);
        jni_clear_exc(env);
      }
    }
    jclass fmt_cls = env->FindClass("android/graphics/Bitmap$CompressFormat");
    jclass fos_cls = env->FindClass("java/io/FileOutputStream");
    if (fmt_cls && fos_cls) {
      jfieldID png = env->GetStaticFieldID(
          fmt_cls, "PNG", "Landroid/graphics/Bitmap$CompressFormat;");
      jmethodID fos_ctor = env->GetMethodID(
          fos_cls, "<init>", "(Ljava/lang/String;)V");
      jmethodID compress = env->GetMethodID(
          bmp_cls, "compress",
          "(Landroid/graphics/Bitmap$CompressFormat;ILjava/io/OutputStream;)Z");
      jmethodID close = env->GetMethodID(fos_cls, "close", "()V");
      jstring jpath = env->NewStringUTF(path);
      if (png && fos_ctor && compress && close && jpath) {
        jobject pngf = env->GetStaticObjectField(fmt_cls, png);
        fos = env->NewObject(fos_cls, fos_ctor, jpath);
        if (fos) {
          bool ok = env->CallBooleanMethod(bmp, compress, pngf, 100, fos) != 0;
          if (!ok)
            jni_clear_exc(env);
          env->CallVoidMethod(fos, close);
          jni_clear_exc(env);
          if (ok)
            result = 0;
        }
        if (pngf)
          env->DeleteLocalRef(pngf);
      }
      if (jpath)
        env->DeleteLocalRef(jpath);
      if (fmt_cls)
        env->DeleteLocalRef(fmt_cls);
      if (fos_cls)
        env->DeleteLocalRef(fos_cls);
    }
  }
  if (fos)
    env->DeleteLocalRef(fos);
  if (canvas)
    env->DeleteLocalRef(canvas);
  if (bmp) {
    jmethodID recycle = env->GetMethodID(bmp_cls, "recycle", "()V");
    if (recycle)
      env->CallVoidMethod(bmp, recycle);
    jni_clear_exc(env);
  }
  if (bmp_cls)
    env->DeleteLocalRef(bmp_cls);
  if (cfg_cls)
    env->DeleteLocalRef(cfg_cls);
  if (canvas_cls)
    env->DeleteLocalRef(canvas_cls);
  if (view_cls)
    env->DeleteLocalRef(view_cls);
  env->DeleteLocalRef(decor);
  if (result != 0) {
    *out = "ERR PNG 写入失败";
    return -1;
  }
  char okmsg[64];
  snprintf(okmsg, sizeof(okmsg), "ok:%dx%d", rw, rh);
  *out = okmsg;
  return 0;
}

// Executes one UI action.  Returns true when the action was handled and
// writes the textual result to `out`; `async_out` is set when the result is
// delivered later through nativeJsResult/nativeShotResult.

}  // namespace desk
