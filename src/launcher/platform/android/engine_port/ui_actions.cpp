// Agent UI actions dispatched from AgentMain.nativeRun.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"
#include "engine_internal.h"

namespace desk {

namespace {
bool call_bool_method(JNIEnv* env, jobject obj, jclass cls, const char* name) {
  if (!cls)
    return false;
  jmethodID mid = env->GetMethodID(cls, name, "()Z");
  bool value = false;
  if (mid)
    value = env->CallBooleanMethod(obj, mid) != 0;
  jni_clear_exc(env);
  return value;
}

int call_int_method(JNIEnv* env, jobject obj, jclass cls, const char* name,
                    int fallback = 0) {
  if (!cls)
    return fallback;
  jmethodID mid = env->GetMethodID(cls, name, "()I");
  int value = fallback;
  if (mid)
    value = env->CallIntMethod(obj, mid);
  jni_clear_exc(env);
  return value;
}

bool get_location_on_screen(JNIEnv* env, jobject view, int out[2]) {
  out[0] = 0;
  out[1] = 0;
  if (!env || !view)
    return false;
  jclass cls = env->GetObjectClass(view);
  if (!cls) {
    jni_clear_exc(env);
    return false;
  }
  jmethodID mid = env->GetMethodID(cls, "getLocationOnScreen", "([I)V");
  env->DeleteLocalRef(cls);
  if (!mid) {
    jni_clear_exc(env);
    return false;
  }
  jintArray arr = env->NewIntArray(2);
  if (!arr) {
    jni_clear_exc(env);
    return false;
  }
  env->CallVoidMethod(view, mid, arr);
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    env->DeleteLocalRef(arr);
    return false;
  }
  jint values[2] = {0, 0};
  env->GetIntArrayRegion(arr, 0, 2, values);
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    env->DeleteLocalRef(arr);
    return false;
  }
  out[0] = values[0];
  out[1] = values[1];
  env->DeleteLocalRef(arr);
  return true;
}

jlong system_clock_uptime_ms(JNIEnv* env) {
  jlong value = 0;
  jclass cls = env->FindClass("android/os/SystemClock");
  if (cls) {
    jmethodID mid = env->GetStaticMethodID(cls, "uptimeMillis", "()J");
    if (mid)
      value = env->CallStaticLongMethod(cls, mid);
    env->DeleteLocalRef(cls);
  }
  jni_clear_exc(env);
  if (value <= 0) {
    struct timespec ts {};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
      value = static_cast<jlong>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
  }
  return value;
}

int view_display_id(JNIEnv* env, jobject view) {
  int display_id = 0;
  if (!env || !view)
    return 0;
  jclass view_cls = env->GetObjectClass(view);
  jobject display = nullptr;
  if (view_cls) {
    jmethodID mid = env->GetMethodID(view_cls, "getDisplay",
                                     "()Landroid/view/Display;");
    if (mid)
      display = env->CallObjectMethod(view, mid);
    env->DeleteLocalRef(view_cls);
  }
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    if (display)
      env->DeleteLocalRef(display);
    return 0;
  }
  if (display) {
    jclass disp_cls = env->GetObjectClass(display);
    if (disp_cls) {
      jmethodID mid = env->GetMethodID(disp_cls, "getDisplayId", "()I");
      if (mid)
        display_id = env->CallIntMethod(display, mid);
      env->DeleteLocalRef(disp_cls);
    }
    env->DeleteLocalRef(display);
  }
  jni_clear_exc(env);
  return display_id;
}

int find_touch_device_id(JNIEnv* env) {
  int touch_device = 0;
  jclass input_cls = env->FindClass("android/hardware/input/InputDevice");
  if (!input_cls) {
    jni_clear_exc(env);
    return 0;
  }
  jmethodID ids_mid = env->GetStaticMethodID(input_cls, "getDeviceIds", "()[I");
  jintArray ids = ids_mid
                      ? static_cast<jintArray>(
                            env->CallStaticObjectMethod(input_cls, ids_mid))
                      : nullptr;
  if (env->ExceptionCheck()) {
    jni_clear_exc(env);
    ids = nullptr;
  }
  if (ids) {
    jsize count = env->GetArrayLength(ids);
    if (count > 32)
      count = 32;
    jint device_ids[32] = {};
    if (count > 0) {
      env->GetIntArrayRegion(ids, 0, count, device_ids);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        count = 0;
      }
    }
    jmethodID get_mid = env->GetStaticMethodID(
        input_cls, "getDevice",
        "(I)Landroid/hardware/input/InputDevice;");
    if (!get_mid) {
      jni_clear_exc(env);
      count = 0;
    }
    for (jsize i = 0; i < count && !touch_device; ++i) {
      jobject dev = env->CallStaticObjectMethod(input_cls, get_mid,
                                                device_ids[i]);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        if (dev)
          env->DeleteLocalRef(dev);
        continue;
      }
      if (!dev)
        continue;
      jclass dev_cls = env->GetObjectClass(dev);
      int sources = 0;
      if (dev_cls) {
        jmethodID src_mid =
            env->GetMethodID(dev_cls, "getSources", "()I");
        if (src_mid)
          sources = env->CallIntMethod(dev, src_mid);
        env->DeleteLocalRef(dev_cls);
      }
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        sources = 0;
      }
      if ((sources & 0x1002) != 0)
        touch_device = device_ids[i];
      env->DeleteLocalRef(dev);
    }
    env->DeleteLocalRef(ids);
  }
  env->DeleteLocalRef(input_cls);
  jni_clear_exc(env);
  return touch_device;
}

// 0x1a90a8: build a single-pointer touch MotionEvent.  Prefers the full
// obtain(...) overload with PointerProperties/PointerCoords (so source and
// displayId are attached to the event) and falls back to the simple obtain
// plus setSource(SOURCE_TOUCHSCREEN).
jobject create_touch_event(JNIEnv* env, jfloat x, jfloat y, jlong down_time,
                           jlong event_time, jint action, jint device_id,
                           jint display_id) {
  jclass me_cls = env->FindClass("android/view/MotionEvent");
  if (!me_cls) {
    jni_clear_exc(env);
    return nullptr;
  }
  jobject result = nullptr;
  jclass pp_cls = env->FindClass(
      "android/view/MotionEvent$PointerProperties");
  jclass pc_cls = env->FindClass(
      "android/view/MotionEvent$PointerCoords");
  const char* full_sig =
      "(JJII[Landroid/view/MotionEvent$PointerProperties;"
      "[Landroid/view/MotionEvent$PointerCoords;IIFFIIIII)"
      "Landroid/view/MotionEvent;";
  jmethodID full_obtain = pp_cls && pc_cls
                              ? env->GetStaticMethodID(me_cls, "obtain",
                                                       full_sig)
                              : nullptr;
  if (!full_obtain)
    jni_clear_exc(env);
  if (full_obtain && pp_cls && pc_cls) {
    jmethodID pp_ctor = env->GetMethodID(pp_cls, "<init>", "()V");
    jmethodID pc_ctor = env->GetMethodID(pc_cls, "<init>", "()V");
    jfieldID id_fid = env->GetFieldID(pp_cls, "id", "I");
    jfieldID tool_fid = env->GetFieldID(pp_cls, "toolType", "I");
    jfieldID x_fid = env->GetFieldID(pc_cls, "x", "F");
    jfieldID y_fid = env->GetFieldID(pc_cls, "y", "F");
    jfieldID pressure_fid = env->GetFieldID(pc_cls, "pressure", "F");
    jfieldID size_fid = env->GetFieldID(pc_cls, "size", "F");
    if (env->ExceptionCheck() || !pp_ctor || !pc_ctor || !id_fid ||
        !tool_fid || !x_fid || !y_fid || !pressure_fid || !size_fid) {
      jni_clear_exc(env);
    } else {
      jobject pp = env->NewObject(pp_cls, pp_ctor);
      jobject pc = env->NewObject(pc_cls, pc_ctor);
      if (pp) {
        env->SetIntField(pp, id_fid, 0);
        env->SetIntField(pp, tool_fid, 1);  // TOOL_TYPE_FINGER
      }
      if (pc) {
        env->SetFloatField(pc, x_fid, x);
        env->SetFloatField(pc, y_fid, y);
        env->SetFloatField(pc, pressure_fid, 1.0f);
        env->SetFloatField(pc, size_fid, 0.08f);
      }
      jobject pp_arr = nullptr;
      jobject pc_arr = nullptr;
      if (pp && pc) {
        pp_arr = env->NewObjectArray(1, pp_cls, pp);
        pc_arr = env->NewObjectArray(1, pc_cls, pc);
      }
      if (!env->ExceptionCheck() && pp_arr && pc_arr) {
        jvalue args[15] = {};
        args[0].j = down_time;
        args[1].j = event_time;
        args[2].i = action;
        args[3].i = 1;
        args[4].l = pp_arr;
        args[5].l = pc_arr;
        args[6].i = 0;              // metaState
        args[7].i = 0;              // buttonState
        args[8].f = 1.0f;           // xPrecision
        args[9].f = 1.0f;           // yPrecision
        args[10].i = device_id;
        args[11].i = 0;             // edgeFlags
        args[12].i = 0x1002;        // SOURCE_TOUCHSCREEN
        args[13].i = display_id;
        args[14].i = 0;             // flags
        result = env->CallStaticObjectMethodA(me_cls, full_obtain, args);
        if (env->ExceptionCheck()) {
          jni_clear_exc(env);
          if (result)
            env->DeleteLocalRef(result);
          result = nullptr;
        }
      }
      jni_clear_exc(env);
      if (pp_arr)
        env->DeleteLocalRef(pp_arr);
      if (pc_arr)
        env->DeleteLocalRef(pc_arr);
      if (pc)
        env->DeleteLocalRef(pc);
      if (pp)
        env->DeleteLocalRef(pp);
      // The full overload was available; failures are reported as a null
      // event just like the original (no fallback to the simple overload).
      if (pp_cls)
        env->DeleteLocalRef(pp_cls);
      if (pc_cls)
        env->DeleteLocalRef(pc_cls);
      env->DeleteLocalRef(me_cls);
      return result;
    }
  }
  if (pp_cls)
    env->DeleteLocalRef(pp_cls);
  if (pc_cls)
    env->DeleteLocalRef(pc_cls);
  {
    jmethodID simple_obtain = env->GetStaticMethodID(
        me_cls, "obtain", "(JJIFFI)Landroid/view/MotionEvent;");
    if (!simple_obtain) {
      jni_clear_exc(env);
    } else {
      jvalue args[6] = {};
      args[0].j = down_time;
      args[1].j = event_time;
      args[2].i = action;
      args[3].f = x;
      args[4].f = y;
      args[5].i = 0;
      result = env->CallStaticObjectMethodA(me_cls, simple_obtain, args);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        if (result)
          env->DeleteLocalRef(result);
        result = nullptr;
      }
    }
    if (result) {
      jmethodID set_source = env->GetMethodID(me_cls, "setSource", "(I)V");
      if (set_source)
        env->CallVoidMethod(result, set_source, 0x1002);
      jni_clear_exc(env);
    }
  }
  env->DeleteLocalRef(me_cls);
  jni_clear_exc(env);
  return result;
}

// 0x1a8fc4: dispatch the event to the root view, recycle it and drop the
// local reference.  The dispatchTouchEvent boolean is intentionally not
// used; a non-null event counts as delivered.
bool dispatch_touch_and_recycle(JNIEnv* env, jobject root, jobject event) {
  if (!event)
    return false;
  jclass view_cls = env->FindClass("android/view/View");
  if (view_cls) {
    jmethodID dispatch = env->GetMethodID(
        view_cls, "dispatchTouchEvent", "(Landroid/view/MotionEvent;)Z");
    if (dispatch)
      env->CallBooleanMethod(root, dispatch, event);
    env->DeleteLocalRef(view_cls);
  }
  jni_clear_exc(env);
  jclass me_cls = env->FindClass("android/view/MotionEvent");
  if (me_cls) {
    jmethodID recycle = env->GetMethodID(me_cls, "recycle", "()V");
    if (recycle)
      env->CallVoidMethod(event, recycle);
    env->DeleteLocalRef(me_cls);
  }
  jni_clear_exc(env);
  env->DeleteLocalRef(event);
  return true;
}

// 0x1a8a10: tap root-local (x, y) with DOWN, 30 ms pause, UP.
bool tap_root_via_touch(JNIEnv* env, jobject root, jfloat x, jfloat y) {
  jlong down_time = system_clock_uptime_ms(env);
  int device_id = find_touch_device_id(env);
  int display_id = view_display_id(env, root);
  jobject down = create_touch_event(env, x, y, down_time, down_time, 0,
                                    device_id, display_id);
  if (!dispatch_touch_and_recycle(env, root, down))
    return false;
  usleep(30000);
  jobject up = create_touch_event(env, x, y, down_time, down_time + 0x1e, 1,
                                  device_id, display_id);
  if (!dispatch_touch_and_recycle(env, root, up))
    return false;
  return true;
}
}  // namespace

namespace {
const char* skip_ws_ptr(const char* p) {
  if (!p)
    return nullptr;
  while (*p == ' ' || *p == '\t')
    ++p;
  return p;
}

// waitidle re-entry state (0x49e850..0x49e870).
struct WaitIdleState {
  long request_id = -1;
  long long start_ms = 0;
  long long stable_start_ms = 0;
  unsigned long long key = 0;
  int started = 0;
};
WaitIdleState g_wait_idle;

unsigned long long waitidle_fnv_bytes(unsigned long long hash,
                                      const void* data, size_t length) {
  const unsigned char* bytes = static_cast<const unsigned char*>(data);
  for (size_t i = 0; i < length; ++i) {
    hash ^= static_cast<unsigned long long>(bytes[i]);
    hash *= 0x100000001b3ULL;
  }
  return hash;
}

unsigned long long waitidle_fnv_string(unsigned long long hash,
                                       const std::string& text) {
  if (!text.empty())
    hash = waitidle_fnv_bytes(hash, text.data(), text.size());
  return hash;
}

jclass waitidle_resolve_class(JNIEnv* env, const char* name) {
  jclass cls = env->FindClass(name);
  if (!cls || env->ExceptionCheck()) {
    jni_clear_exc(env);
    return nullptr;
  }
  return cls;
}

bool waitidle_instance_of(JNIEnv* env, jobject view, jclass cls,
                          const char* name) {
  if (cls) {
    bool matched = env->IsInstanceOf(view, cls) == JNI_TRUE;
    if (env->ExceptionCheck()) {
      jni_clear_exc(env);
      matched = false;
    }
    return matched;
  }
  // Only used when the framework class could not be resolved: fall back to
  // the object's class name.
  std::string class_name = p_class_name(env, view);
  if (class_name == name)
    return true;
  size_t name_len = strlen(name);
  if (class_name.empty() || class_name.size() >= name_len)
    return false;
  size_t suffix_len = class_name.size();
  return name[name_len - suffix_len - 1] == '/' &&
         class_name == name + (name_len - suffix_len);
}

// 001a97d4: recursive view summary walk.  Decrements the shared 800-node
// budget before filtering; skips GONE and detached nodes; hashes visibility,
// view class name, screen location, width, height, TextView text, WebView
// progress/URL and ViewGroup children in that exact order.
void waitidle_hash_view(JNIEnv* env, jobject view, unsigned long long* hash,
                        int* remaining, jclass text_view_cls,
                        jclass web_view_cls, jclass view_group_cls) {
  if (!env || !view || !hash || !remaining || *remaining <= 0)
    return;
  (*remaining)--;
  jclass vcls = env->GetObjectClass(view);
  if (!vcls) {
    jni_clear_exc(env);
    return;
  }
  int visibility = call_int_method(env, view, vcls, "getVisibility", 0);
  if (visibility == 8) {
    env->DeleteLocalRef(vcls);
    return;
  }
  bool attached = call_bool_method(env, view, vcls, "isAttachedToWindow");
  if (!attached) {
    env->DeleteLocalRef(vcls);
    return;
  }
  *hash = waitidle_fnv_bytes(*hash, &visibility, sizeof(visibility));
  std::string class_name = p_class_name(env, view);
  if (!class_name.empty())
    *hash = waitidle_fnv_string(*hash, class_name);
  int location[2] = {0, 0};
  if (get_location_on_screen(env, view, location))
    *hash = waitidle_fnv_bytes(*hash, location, sizeof(location));
  int width = call_int_method(env, view, vcls, "getWidth", 0);
  int height = call_int_method(env, view, vcls, "getHeight", 0);
  *hash = waitidle_fnv_bytes(*hash, &width, sizeof(width));
  *hash = waitidle_fnv_bytes(*hash, &height, sizeof(height));
  if (waitidle_instance_of(env, view, text_view_cls,
                           "android/widget/TextView")) {
    jobject text = p_call_object(env, view, "getText",
                                 "()Ljava/lang/CharSequence;");
    if (text) {
      std::string value = p_object_string(env, text);
      if (!value.empty())
        *hash = waitidle_fnv_string(*hash, value);
      env->DeleteLocalRef(text);
    }
  }
  if (waitidle_instance_of(env, view, web_view_cls,
                           "android/webkit/WebView")) {
    int progress = -1;
    jmethodID progress_mid = env->GetMethodID(vcls, "getProgress", "()I");
    if (progress_mid) {
      progress = env->CallIntMethod(view, progress_mid);
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        progress = -1;
      }
    } else {
      jni_clear_exc(env);
      progress = -1;
    }
    *hash = waitidle_fnv_bytes(*hash, &progress, sizeof(progress));
    jobject url_obj = p_call_object(env, view, "getUrl", "()Ljava/lang/String;");
    if (url_obj) {
      std::string url = p_jstring(env, static_cast<jstring>(url_obj));
      if (!url.empty())
        *hash = waitidle_fnv_string(*hash, url);
      env->DeleteLocalRef(url_obj);
    }
  }
  if (waitidle_instance_of(env, view, view_group_cls,
                           "android/view/ViewGroup")) {
    int child_count = call_int_method(env, view, vcls, "getChildCount", 0);
    jmethodID child_at_mid = env->GetMethodID(vcls, "getChildAt",
                                              "(I)Landroid/view/View;");
    if (!child_at_mid) {
      jni_clear_exc(env);
    } else {
      for (int i = 0; i < child_count && *remaining > 0; ++i) {
        jobject child = env->CallObjectMethod(view, child_at_mid, jint(i));
        if (env->ExceptionCheck()) {
          jni_clear_exc(env);
          if (child)
            env->DeleteLocalRef(child);
          break;
        }
        waitidle_hash_view(env, child, hash, remaining, text_view_cls,
                           web_view_cls, view_group_cls);
        if (child)
          env->DeleteLocalRef(child);
      }
    }
  }
  env->DeleteLocalRef(vcls);
  jni_clear_exc(env);
}

// 001a9674: summary hash of the current activity's decor view.
unsigned long long waitidle_state_key(JNIEnv* env) {
  unsigned long long hash = 0x14650fb0739d0383ULL;
  if (!env)
    return hash;
  jobject activity = current_stub_activity(env);
  if (!activity)
    return waitidle_fnv_string(hash, std::string("no-activity"));
  jobject decor = activity_decor_view(env, activity);
  if (!decor) {
    env->DeleteLocalRef(activity);
    jni_clear_exc(env);
    return waitidle_fnv_string(hash, std::string("no-activity"));
  }
  jclass text_view_cls = waitidle_resolve_class(env, "android/widget/TextView");
  jclass web_view_cls = waitidle_resolve_class(env, "android/webkit/WebView");
  jclass view_group_cls = waitidle_resolve_class(env, "android/view/ViewGroup");
  int remaining = 800;
  waitidle_hash_view(env, decor, &hash, &remaining, text_view_cls,
                     web_view_cls, view_group_cls);
  if (text_view_cls)
    env->DeleteLocalRef(text_view_cls);
  if (web_view_cls)
    env->DeleteLocalRef(web_view_cls);
  if (view_group_cls)
    env->DeleteLocalRef(view_group_cls);
  env->DeleteLocalRef(decor);
  env->DeleteLocalRef(activity);
  jni_clear_exc(env);
  return hash;
}

long long monotonic_ms_now() {
  struct timespec ts {};
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
    return 0;
  return static_cast<long long>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}
}  // namespace

int perform_ui_action_ex(JNIEnv* env, long request_id, int code, int arg_a,
                         int arg_b, const char* text, std::string* out,
                         bool* async_out, int arg_c, int* out_code,
                         int* out_fd) {
  (void)arg_c;
  if (out_code)
    *out_code = 0;
  if (out_fd)
    *out_fd = -1;
  if (async_out)
    *async_out = false;
  if (!env) {
    *out = "ERR no JNIEnv";
    return -1;
  }
  switch (code) {
    case 2: {  // dump
      int snapshot = 0;
      std::string err;
      int fd = build_dump_shared(env, false, &snapshot, nullptr, out, &err);
      if (fd < 0) {
        *out = err;
        return fd;
      }
      if (out_code)
        *out_code = snapshot;
      if (out_fd)
        *out_fd = fd;
      return 0;
    }
    case 3: {  // click node index (arg_a) in snapshot arg_b
      jobject v = nullptr;
      std::string err;
      int node_code = 0;
      int rc = resolve_node_index(env, arg_a, arg_b, &v, &err, &node_code);
      if (rc != 0) {
        *out = err;
        // 001a8670 writes the node error into result[0], which is the
        // executor reply status; result[1] (out_code) stays untouched.
        return node_code;
      }
      // 0x1a112c
      jobject cur = env->NewLocalRef(v);
      env->DeleteLocalRef(v);
      int status = -1;
      const char* message = "没有可点击的祖先";
      bool done = false;
      for (int depth = 0; cur && depth < 0x10 && !done; ++depth) {
        jclass cls = env->GetObjectClass(cur);
        bool clickable = call_bool_method(env, cur, cls, "isClickable");
        if (!cls)
          jni_clear_exc(env);
        if (clickable) {
          bool handled = false;
          // 0x1a112c first tries a synthesized touch at the centre of the
          // clickable view, dispatched to the window's decor view.
          int loc[2] = {0, 0};
          bool have_loc = get_location_on_screen(env, cur, loc);
          int width = call_int_method(env, cur, cls, "getWidth", 0);
          int height = call_int_method(env, cur, cls, "getHeight", 0);
          jobject root = nullptr;
          if (have_loc && width > 0 && height > 0) {
            jobject activity = current_stub_activity(env);
            root = activity_decor_view(env, activity);
            if (activity)
              env->DeleteLocalRef(activity);
          }
          if (root) {
            int rloc[2] = {0, 0};
            if (get_location_on_screen(env, root, rloc)) {
              jfloat cx = static_cast<jfloat>(loc[0] + width / 2 - rloc[0]);
              jfloat cy = static_cast<jfloat>(loc[1] + height / 2 - rloc[1]);
              handled = tap_root_via_touch(env, root, cx, cy);
            }
            env->DeleteLocalRef(root);
          }
          if (!handled) {
            // Fall back to View.performClick().
            jmethodID click_mid =
                cls ? env->GetMethodID(cls, "performClick", "()Z") : nullptr;
            bool clicked = false;
            if (click_mid) {
              clicked = env->CallBooleanMethod(cur, click_mid) != 0;
              if (env->ExceptionCheck()) {
                jni_clear_exc(env);
                clicked = false;
              }
            }
            if (clicked) {
              status = 0;
              message = "ok";
            } else {
              status = -1;
              message = "performClick 返回 false";
            }
          } else {
            status = 0;
            message = "ok";
          }
          done = true;
          if (cls)
            env->DeleteLocalRef(cls);
          break;
        }
        // Not clickable: climb to the parent when it is a View.
        jobject parent = nullptr;
        if (cls) {
          jmethodID parent_mid = env->GetMethodID(
              cls, "getParent", "()Landroid/view/ViewParent;");
          if (parent_mid) {
            parent = env->CallObjectMethod(cur, parent_mid);
            if (env->ExceptionCheck()) {
              jni_clear_exc(env);
              if (parent)
                env->DeleteLocalRef(parent);
              parent = nullptr;
            }
          }
          env->DeleteLocalRef(cls);
        }
        if (cur)
          env->DeleteLocalRef(cur);
        cur = nullptr;
        if (parent) {
          jclass view_cls = env->FindClass("android/view/View");
          bool is_view =
              view_cls && env->IsInstanceOf(parent, view_cls) == JNI_TRUE;
          if (env->ExceptionCheck()) {
            jni_clear_exc(env);
            is_view = false;
          }
          if (view_cls)
            env->DeleteLocalRef(view_cls);
          if (is_view)
            cur = env->NewLocalRef(parent);
          env->DeleteLocalRef(parent);
        }
      }
      if (cur)
        env->DeleteLocalRef(cur);
      jni_clear_exc(env);
      *out = message;
      return status;
    }
    case 4: {  // type text into node (arg_a) in snapshot arg_b
      jobject v = nullptr;
      std::string err;
      int node_code = 0;
      int rc = resolve_node_index(env, arg_a, arg_b, &v, &err, &node_code);
      if (rc != 0) {
        *out = err;
        // 001a8670 writes the node error into result[0], which is the
        // executor reply status; result[1] (out_code) stays untouched.
        return node_code;
      }
      // 0x1a1740
      jclass tv_cls = env->FindClass("android/widget/TextView");
      bool is_textview =
          tv_cls && env->IsInstanceOf(v, tv_cls) == JNI_TRUE;
      if (env->ExceptionCheck()) {
        jni_clear_exc(env);
        is_textview = false;
      }
      if (tv_cls)
        env->DeleteLocalRef(tv_cls);
      int status = -1;
      const char* message = "不是 TextView";
      if (is_textview) {
        message = "ERR setText";
        jclass cls = env->GetObjectClass(v);
        jmethodID mid = cls ? env->GetMethodID(
                                  cls, "setText",
                                  "(Ljava/lang/CharSequence;)V")
                            : nullptr;
        if (env->ExceptionCheck() || !mid) {
          jni_clear_exc(env);
        } else {
          jstring js = env->NewStringUTF(text ? text : "");
          if (!js) {
            jni_clear_exc(env);
            message = "NewStringUTF 失败";
          } else {
            env->CallVoidMethod(v, mid, js);
            // The original clears any exception from setText and reports ok.
            jni_clear_exc(env);
            env->DeleteLocalRef(js);
            status = 0;
            message = "ok";
          }
        }
        if (cls)
          env->DeleteLocalRef(cls);
      }
      env->DeleteLocalRef(v);
      jni_clear_exc(env);
      *out = message;
      return status;
    }
    case 5: {  // back
      // 0x1a1938: reject a stale snapshot before touching the activity.
      if (arg_b != 0 && arg_b != dump_snapshot_sequence()) {
        *out = "stale snapshot（先重新 dump）";
        return -6;
      }
      jobject activity = current_stub_activity(env);
      if (!activity) {
        *out = "no virtual activity";
        return -3;
      }
      jclass cls = env->GetObjectClass(activity);
      if (cls) {
        jmethodID mid = env->GetMethodID(cls, "onBackPressed", "()V");
        if (mid)
          env->CallVoidMethod(activity, mid);
        env->DeleteLocalRef(cls);
      }
      env->DeleteLocalRef(activity);
      jni_clear_exc(env);
      *out = "ok";
      return 0;
    }
    case 6: {  // batch: actions separated by ';' or newline (0x1a2714)
      std::string input = text ? text : "";
      if (input.empty()) {
        *out = "用法: batch <cmd1>; <cmd2>; ...";
        return -2;
      }
      std::string all;
      int line_no = 0;
      size_t pos = 0;
      while (pos < input.size()) {
        size_t sep = input.find_first_of(";\n", pos);
        size_t end = sep == std::string::npos ? input.size() : sep;
        std::string part = input.substr(pos, end - pos);
        pos = sep == std::string::npos ? input.size() : sep + 1;
        ++line_no;
        const char* p = skip_ws_ptr(part.c_str());
        if (!p || *p == '\0' || *p == '#')
          continue;
        std::string work = p;
        std::string cmd = work;
        const char* args = nullptr;
        size_t sp = work.find(' ');
        if (sp != std::string::npos) {
          cmd = work.substr(0, sp);
          args = skip_ws_ptr(work.c_str() + sp + 1);
        }
        int sub_code = 0;
        int sub_a = 0;
        std::string sub_text;
        if (cmd == "click") {
          sub_code = 3;
          sub_a = args ? atoi(args) : -1;
        } else if (cmd == "type" || cmd == "settext") {
          sub_code = 4;
          sub_a = args ? atoi(args) : -1;
          if (args) {
            const char* t = strchr(args, ' ');
            if (t) {
              t = skip_ws_ptr(t);
              if (t)
                sub_text = t;
            }
          }
        } else if (cmd == "swipe") {
          sub_code = 7;
          sub_text = args ? args : "";
        } else if (cmd == "back") {
          sub_code = 5;
        } else {
          std::string line = std::to_string(line_no) +
                             " ERR batch 不支持该命令\n";
          all += line;
          continue;
        }
        std::string sub_out;
        bool sub_async = false;
        perform_ui_action_ex(env, request_id, sub_code, sub_a, 0,
                             sub_text.c_str(), &sub_out, &sub_async, 0,
                             nullptr, nullptr);
        std::string line = std::to_string(line_no);
        line += ' ';
        line += sub_out.empty() ? "ok" : "ERR";
        if (!sub_out.empty()) {
          line += ' ';
          line += sub_out;
        }
        line += '\n';
        all += line;
      }
      *out = all.empty() ? "ok" : all;
      return 0;
    }
    case 7: {  // swipe "x1 y1 x2 y2 [ms]" dispatched to decor view
      // 0x1a1a54
      if (!text) {
        *out = "用法: swipe x1 y1 x2 y2 [ms]";
        return -2;
      }
      int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
      int duration = 300;
      int parsed = sscanf(text, "%d %d %d %d %d", &x1, &y1, &x2, &y2,
                          &duration);
      if (parsed < 4) {
        *out = "用法: swipe x1 y1 x2 y2 [ms]";
        return -2;
      }
      if (duration < 1)
        duration = 1;
      if (duration > 5000)
        duration = 5000;
      jobject activity = current_stub_activity(env);
      jobject root = activity_decor_view(env, activity);
      if (activity)
        env->DeleteLocalRef(activity);
      if (!root) {
        *out = "no virtual activity";
        return -3;
      }
      int root_loc[2] = {0, 0};
      get_location_on_screen(env, root, root_loc);
      jlong uptime = system_clock_uptime_ms(env);
      int device_id = find_touch_device_id(env);
      int display_id = view_display_id(env, root);
      bool ok = true;
      for (int i = 0; i < 0xd; ++i) {
        jint action = 2;  // ACTION_MOVE
        if (i == 0)
          action = 0;  // ACTION_DOWN
        else if (i == 0xc)
          action = 1;  // ACTION_UP
        jlong event_time =
            uptime + (static_cast<jlong>(duration) * i) / 0xc;
        jlong px = static_cast<jlong>(x1) +
                   (static_cast<jlong>(x2 - x1) * i) / 0xc - root_loc[0];
        jlong py = static_cast<jlong>(y1) +
                   (static_cast<jlong>(y2 - y1) * i) / 0xc - root_loc[1];
        jobject ev = create_touch_event(
            env, static_cast<jfloat>(px), static_cast<jfloat>(py), uptime,
            event_time, action, device_id, display_id);
        if (!dispatch_touch_and_recycle(env, root, ev)) {
          ok = false;
          break;
        }
      }
      env->DeleteLocalRef(root);
      jni_clear_exc(env);
      *out = ok ? "ok" : "手势事件失败";
      return ok ? 0 : -1;
    }
    case 8: {  // js: evaluate in the active WebView asynchronously (0x1a1e5c)
      std::vector<jobject> views;
      jobject activity = current_stub_activity(env);
      jobject decor = activity_decor_view(env, activity);
      if (activity)
        env->DeleteLocalRef(activity);
      jobject webview = nullptr;
      if (decor) {
        collect_views(env, decor, &views, 0);
        env->DeleteLocalRef(decor);
        jclass wv_cls = env->FindClass("android/webkit/WebView");
        if (wv_cls) {
          for (jobject v : views) {
            if (v && env->IsInstanceOf(v, wv_cls) == JNI_TRUE) {
              webview = v;
              break;
            }
          }
          env->DeleteLocalRef(wv_cls);
        }
      }
      if (!webview) {
        free_view_list(env, &views);
        *out = "当前页面没有 WebView";
        return -3;
      }
      jclass main_cls = env->FindClass("com/sanbuff/virtual/AgentMain");
      jmethodID eval_mid =
          main_cls ? env->GetStaticMethodID(
                         main_cls, "evalJs",
                         "(Ljava/lang/Object;JLjava/lang/String;)V")
                   : nullptr;
      if (!eval_mid) {
        jni_clear_exc(env);
        if (main_cls)
          env->DeleteLocalRef(main_cls);
        free_view_list(env, &views);
        *out = "AgentMain.evalJs 未注册";
        return -1;
      }
      jstring js = env->NewStringUTF(text ? text : "");
      if (!js) {
        jni_clear_exc(env);
        env->DeleteLocalRef(main_cls);
        free_view_list(env, &views);
        *out = "NewStringUTF 失败";
        return -1;
      }
      env->CallStaticVoidMethod(main_cls, eval_mid, webview,
                                static_cast<jlong>(request_id), js);
      bool failed = env->ExceptionCheck() != 0;
      jni_clear_exc(env);
      env->DeleteLocalRef(js);
      env->DeleteLocalRef(main_cls);
      free_view_list(env, &views);
      if (failed) {
        *out = "evaluateJavascript 失败";
        return -1;
      }
      if (async_out)
        *async_out = true;
      *out = "";
      return 0;
    }
    case 9: {  // waitidle (0x1a2150): async re-entry via AgentMain.postDelayed
      int max_ms = 2000;
      int stable_ms = 250;
      if (text)
        sscanf(text, "%d %d", &max_ms, &stable_ms);
      if (max_ms < 100)
        max_ms = 100;
      if (max_ms > 0xa28)
        max_ms = 0xa28;
      if (stable_ms < 0x32)
        stable_ms = 0x32;
      if (stable_ms > 1000)
        stable_ms = 1000;
      long long now = monotonic_ms_now();
      if (g_wait_idle.request_id != request_id) {
        g_wait_idle.request_id = request_id;
        g_wait_idle.started = 0;
        g_wait_idle.key = 0;
        g_wait_idle.start_ms = now;
        g_wait_idle.stable_start_ms = now;
      }
      unsigned long long key = waitidle_state_key(env);
      if (!g_wait_idle.started || key != g_wait_idle.key) {
        g_wait_idle.started = 1;
        g_wait_idle.stable_start_ms = now;
        g_wait_idle.key = key;
      } else if (stable_ms <= now - g_wait_idle.stable_start_ms) {
        finish_request_by_id(request_id, 0, 0, -1, "idle");
        if (async_out)
          *async_out = true;
        *out = "";
        return 0;
      }
      if (now - g_wait_idle.start_ms < max_ms) {
        int delay = stable_ms / 2;
        if (delay < 0x32)
          delay = 0x32;
        if (delay > 200)
          delay = 200;
        jclass main_cls = env->FindClass("com/sanbuff/virtual/AgentMain");
        jmethodID post_delayed =
            main_cls ? env->GetStaticMethodID(main_cls, "postDelayed",
                                              "(JJ)V")
                     : nullptr;
        if (!post_delayed) {
          jni_clear_exc(env);
          if (main_cls)
            env->DeleteLocalRef(main_cls);
          finish_request_by_id(request_id, -1, 0, -1, "postDelayed 不可用");
        } else {
          env->CallStaticVoidMethod(main_cls, post_delayed,
                                    static_cast<jlong>(request_id),
                                    static_cast<jlong>(delay));
          jni_clear_exc(env);
          env->DeleteLocalRef(main_cls);
        }
      } else {
        finish_request_by_id(request_id, 0, 0, -1, "timeout");
      }
      if (async_out)
        *async_out = true;
      *out = "";
      return 0;
    }
    case 0xa: {  // webspoof: profile WebView UA + client wrapper + fp script
      char ua[512] = {};
      if (engine_profile_user_agent(g_target_profile, ua, sizeof(ua)) <= 0) {
        *out = "profile has no web ua";
        return 0;
      }
      std::vector<jobject> views;
      jobject activity = current_stub_activity(env);
      jobject decor = activity_decor_view(env, activity);
      if (activity)
        env->DeleteLocalRef(activity);
      if (!decor) {
        *out = "no webview";
        return 0;
      }
      collect_views(env, decor, &views, 0);
      env->DeleteLocalRef(decor);
      jobject webview = nullptr;
      jclass wv_cls = env->FindClass("android/webkit/WebView");
      if (wv_cls) {
        for (jobject v : views) {
          if (v && env->IsInstanceOf(v, wv_cls)) {
            webview = v;
            break;
          }
        }
      }
      bool ok = false;
      if (webview) {
        jclass cls = env->GetObjectClass(webview);
        if (cls) {
          // WebSettings.setUserAgentString(ua)
          jobject settings = p_call_object(env, webview, "getSettings",
                                           "()Landroid/webkit/WebSettings;");
          if (settings) {
            jclass scls = env->GetObjectClass(settings);
            jmethodID set_ua = scls ? env->GetMethodID(
                                          scls, "setUserAgentString",
                                          "(Ljava/lang/String;)V")
                                    : nullptr;
            if (set_ua) {
              jstring jua = env->NewStringUTF(ua);
              if (jua) {
                env->CallVoidMethod(settings, set_ua, jua);
                env->DeleteLocalRef(jua);
              }
            }
            if (scls)
              env->DeleteLocalRef(scls);
            env->DeleteLocalRef(settings);
          }
          jni_clear_exc(env);
          // AgentMain.installWebClient(webview, existingClient, ua)
          jobject client = p_call_object(
              env, webview, "getWebViewClient",
              "()Landroid/webkit/WebViewClient;");
          jclass main_cls = env->FindClass("com/sanbuff/virtual/AgentMain");
          jmethodID install_mid =
              main_cls
                  ? env->GetStaticMethodID(
                        main_cls, "installWebClient",
                        "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/String;)V")
                  : nullptr;
          if (install_mid) {
            jstring jua = env->NewStringUTF(ua);
            if (jua) {
              env->CallStaticVoidMethod(main_cls, install_mid, webview, client,
                                        jua);
              ok = !env->ExceptionCheck();
              env->DeleteLocalRef(jua);
            }
          }
          if (main_cls)
            env->DeleteLocalRef(main_cls);
          if (client)
            env->DeleteLocalRef(client);
          jni_clear_exc(env);
          // Inject the profile fingerprint script into the active WebView.
          std::string script;
          script.resize(0x20000);
          int slen = engine_profile_webjs(g_target_profile, &script[0],
                                          script.size());
          if (slen > 0) {
            script.resize(static_cast<size_t>(slen));
            jmethodID eval_mid = env->GetMethodID(
                cls, "evaluateJavascript",
                "(Ljava/lang/String;Landroid/webkit/ValueCallback;)V");
            if (eval_mid) {
              jstring jscript = env->NewStringUTF(script.c_str());
              if (jscript) {
                env->CallVoidMethod(webview, eval_mid, jscript, nullptr);
                if (env->ExceptionCheck())
                  env->ExceptionClear();
                env->DeleteLocalRef(jscript);
              }
            }
          }
          env->DeleteLocalRef(cls);
        }
      }
      jni_clear_exc(env);
      if (wv_cls)
        env->DeleteLocalRef(wv_cls);
      free_view_list(env, &views);
      *out = ok ? "ok" : "no webview";
      return 0;
    }
    case 0xb: {  // focus
      jobject activity = current_stub_activity(env);
      jobject decor = activity_decor_view(env, activity);
      if (activity)
        env->DeleteLocalRef(activity);
      bool focused = false, visible = false;
      if (decor) {
        jclass cls = env->GetObjectClass(decor);
        if (cls) {
          jmethodID mid = env->GetMethodID(cls, "hasWindowFocus", "()Z");
          if (mid)
            focused = env->CallBooleanMethod(decor, mid) != 0;
          jmethodID vmid = env->GetMethodID(cls, "isShown", "()Z");
          if (vmid)
            visible = env->CallBooleanMethod(decor, vmid) != 0;
          env->DeleteLocalRef(cls);
        }
        env->DeleteLocalRef(decor);
      }
      (void)visible;
      jni_clear_exc(env);
      *out = focused ? "1" : "0";
      return 0;
    }
    case 0xc: {  // luaskill: file-backed Lua entry
      if (!text || !*text) {
        *out = "ERR 缺少脚本路径";
        return -2;
      }
      *out = "ERR 目标进程 Lua 引擎未就绪";
      return -1;
    }
    case 0xd: {  // shot: synchronous cropped PNG capture
      return perform_shot_crop(env, text, out);
    }
    case 0xe: {  // shotpx: asynchronous PixelCopy screenshot
      if (!text || !*text) {
        *out = "用法: shotpx <png 路径>";
        return -2;
      }
      jobject activity = current_stub_activity(env);
      jobject window = activity ? p_call_object(env, activity, "getWindow",
                                                 "()Landroid/view/Window;")
                                : nullptr;
      if (activity)
        env->DeleteLocalRef(activity);
      if (!window) {
        *out = "no virtual activity";
        return -3;
      }
      bool submitted = false;
      bool missing = false;
      jclass main_cls = env->FindClass("com/sanbuff/virtual/AgentMain");
      if (main_cls) {
        jmethodID mid = env->GetStaticMethodID(
            main_cls, "captureWindow",
            "(JLjava/lang/Object;Ljava/lang/String;)V");
        if (!mid) {
          missing = true;
          jni_clear_exc(env);
        } else {
          jstring path = env->NewStringUTF(text);
          if (path) {
            env->CallStaticVoidMethod(main_cls, mid,
                                      static_cast<jlong>(request_id), window,
                                      path);
            submitted = !env->ExceptionCheck();
            env->DeleteLocalRef(path);
          }
        }
        env->DeleteLocalRef(main_cls);
      }
      env->DeleteLocalRef(window);
      jni_clear_exc(env);
      if (!submitted) {
        *out = missing ? "ERR AgentMain.captureWindow 未注册"
                       : "ERR captureWindow 调用失败";
        return -1;
      }
      if (async_out)
        *async_out = true;
      *out = "";
      return 0;
    }
    case 0x11: {  // lua: inline script entry
      if (!text || !*text) {
        *out = "ERR 缺少脚本内容";
        return -2;
      }
      *out = "ERR 目标进程 Lua 引擎未就绪";
      return -1;
    }
    case 0x13: {  // ready: active activity name + lifecycle slot
      int slot = engine_stub_lifecycle_index();
      jobject activity = nullptr;
      if (slot > 0)
        activity = engine_stub_find_activity(env, slot);
      std::string name;
      if (activity) {
        name = p_class_name(env, activity);
        env->DeleteLocalRef(activity);
      }
      jni_clear_exc(env);
      char buf[300];
      if (name.empty())
        snprintf(buf, sizeof(buf), "act:none|slot=%d", slot);
      else
        snprintf(buf, sizeof(buf), "act:%s|slot=%d", name.c_str(), slot);
      *out = buf;
      return 0;
    }
    case 0x18: {  // fpdump
      int snapshot = 0;
      std::string err;
      int fd = build_dump_shared(env, true, &snapshot, nullptr, out, &err);
      if (fd < 0) {
        *out = err;
        return fd;
      }
      if (out_code)
        *out_code = 0;
      if (out_fd)
        *out_fd = fd;
      return 0;
    }
    default:
      *out = "unsupported cmd";
      return -2;
  }
}

bool perform_ui_action(JNIEnv* env, long request_id, int code, int arg_a,
                       int arg_b, const char* text, std::string* out,
                       bool* async_out, int arg_c) {
  return perform_ui_action_ex(env, request_id, code, arg_a, arg_b, text, out,
                              async_out, arg_c, nullptr, nullptr) == 0;
}


}  // namespace desk
