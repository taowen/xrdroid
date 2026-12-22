// Android Framework class/member cache resolved during the host attach stage.
//
// Reconstructed from libnative.so FUN_001816dc (classes, index 0x1816dc) and
// FUN_00182460 (fields/methods, index 0x182460).  The original resolves every
// class up front with FindClass/NewGlobalRef and every field/method with the
// JNI Get*ID functions, keeping the IDs for the framework hooks that run
// later.  The cache is keyed by names here so the same lookups can be reused
// from every engine module.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

#include "common/log.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace desk {

// Diagnostics and idempotence state for the ported cache.  The count includes
// only lookups made by consumers after initialization was attempted (the
// initialization walk itself goes through the same helpers).
std::atomic<unsigned long long> g_fw_lookup_calls{0};
std::atomic<bool> g_fw_ready{false};
std::atomic<bool> g_fw_complete{false};
std::atomic<bool> g_fw_initializing{false};
std::mutex g_fw_mutex;
char g_fw_status[256] = {};

namespace {

void note_lookup() {
  if (g_fw_ready.load(std::memory_order_acquire) &&
      !g_fw_initializing.load(std::memory_order_relaxed))
    g_fw_lookup_calls.fetch_add(1, std::memory_order_relaxed);
}


const char* const kFrameworkClassNames[] = {
    "java/lang/Class",
    "java/lang/Object",
    "java/lang/System",
    "android/app/Service",
    "java/lang/Integer",
    "java/lang/Boolean",
    "android/app/IServiceConnection$Stub",
    "android/app/IServiceConnection$Stub$Proxy",
    "java/lang/String",
    "java/lang/Thread",
    "android/os/Message",
    "android/os/Parcel",
    "android/os/Bundle",
    "android/content/Intent",
    "android/os/Handler",
    "android/os/Looper",
    "android/os/Binder",
    "android/os/BinderProxy",
    "android/content/pm/ApplicationInfo",
    "android/content/res/CompatibilityInfo",
    "android/app/ActivityThread$ActivityClientRecord",
    "android/app/ActivityThread$H",
    "android/app/ActivityThread",
    "android/app/ActivityThread$ApplicationThread",
    "android/app/Activity",
    "android/app/Instrumentation",
    "android/view/Window",
    "android/os/Process",
    "android/app/ActivityThread$AppBindData",
    "android/app/servertransaction/ResumeActivityItem",
    "android/app/servertransaction/PauseActivityItem",
    "android/app/servertransaction/DestroyActivityItem",
    "android/app/servertransaction/NewIntentItem",
    "android/app/servertransaction/ActivityResultItem",
    "android/app/ResultInfo",
    "com/android/internal/content/ReferrerIntent",
    "android/content/pm/PackageInfo",
    "android/content/pm/Signature",
    "java/io/File",
    "android/app/Application",
    "android/view/inputmethod/EditorInfo",
    "android/view/DisplayInfo",
    "android/view/Display$Mode",
    "android/hardware/display/DisplayManagerGlobal",
    "android/view/WindowManager$LayoutParams",
    "android/os/Parcelable$Creator",
    "android/app/job/JobInfo",
    "java/lang/ClassLoader",
    "android/content/res/Resources",
    "android/app/ActivityThread$CreateServiceData",
    "android/app/ActivityThread$ServiceArgsData",
    "android/app/ActivityThread$BindServiceData",
    "android/app/LoadedApk",
    "java/util/List",
    "java/util/Map",
    "java/util/Set",
    "java/util/Iterator",
    "android/util/ArrayMap",
    "java/lang/ref/WeakReference",
    "android/app/servertransaction/ClientTransaction",
    "android/app/servertransaction/LaunchActivityItem",
    "com/sanbuff/virtual/VApp",
    "java/lang/StringBuilder",
    "android/content/ComponentName",
    "android/content/pm/ShortcutInfo",
    "android/graphics/drawable/Icon",
    "android/content/Context",
    "android/content/pm/PackageManager",
    "java/util/ArrayList",
    "java/lang/Throwable",
    "java/lang/StackTraceElement",
    "java/lang/reflect/Field",
    "android/content/IntentFilter",
    "com/sanbuff/stub/StubReceiverBase",
    "com/sanbuff/stub/StubActivity",
    "android/app/ActivityManager$MemoryInfo",
    "android/app/ActivityManager$RunningTaskInfo",
    "android/content/pm/ActivityInfo",
    "android/content/pm/ServiceInfo",
    "android/content/pm/ProviderInfo",
    "android/app/ActivityThread$ReceiverData",
    "android/content/pm/ResolveInfo",
    "android/content/pm/ParceledListSlice",
    "android/content/pm/SharedLibraryInfo",
    "android/net/NetworkInfo$State",
    "java/security/Security",
    "android/app/ContextImpl",
    "android/app/servertransaction/TransactionExecutor",
    "android/app/ApplicationErrorReport$ParcelableCrashInfo",
    "android/net/TrafficStats",
    "android/os/ServiceManager",
    "android/window/ActivityWindowInfo",
    "dalvik/system/DexFile",
    "android/media/AudioSystem",
    "android/app/ActivityClient",
    "android/content/AttributionSource",
    "android/location/LastLocationRequest",
    "android/app/TaskInfo",
    "android/view/autofill/AutofillId",
    "android/view/autofill/AutofillValue",
    "android/content/AttributionSourceState",
    "android/app/ActivityClient$ActivityClientControllerSingleton",
    "android/util/Singleton",
    "android/media/MediaCodec",
    "android/content/pm/SigningDetails",
    "android/content/pm/PackageParser$SigningDetails",
    "android/content/pm/SigningInfo",
    "android/view/WindowManagerGlobal",
    "android/view/accessibility/AccessibilityNodeInfo",
    "android/app/LoadedApk$ReceiverDispatcher",
    "android/app/ActivityManager",
    "android/app/ActivityTaskManager",
    "android/app/ApplicationPackageManager",
    "com/huawei/android/app/HwActivityTaskManager",
    "android/view/View",
    "android/view/ViewGroup",
    "android/widget/TextView",
    "android/view/ViewParent",
    "android/webkit/WebView",
    "android/webkit/WebSettings",
    "android/view/MotionEvent",
    "android/view/MotionEvent$PointerProperties",
    "android/view/MotionEvent$PointerCoords",
    "android/hardware/input/InputDevice",
    "android/view/Display",
    "android/os/SystemClock",
    "java/lang/CharSequence",
    "android/widget/Checkable",
    "android/widget/EditText",
    "android/view/accessibility/AccessibilityNodeProvider",
    "android/graphics/Rect",
    "android/graphics/Bitmap",
    "android/graphics/Bitmap$Config",
    "android/graphics/Bitmap$CompressFormat",
    "android/graphics/Canvas",
    "java/io/FileOutputStream",
    "android/app/IActivityManager$Stub",
    "android/app/IActivityTaskManager$Stub",
    "android/content/pm/IPackageInstaller$Stub",
    "android/location/ILocationManager$Stub",
    "android/app/IActivityClientController$Stub",
    "android/accounts/IAccountManager$Stub",
    "android/app/INotificationManager$Stub",
    "android/app/job/IJobScheduler$Stub",
    "android/app/usage/IStorageStatsManager$Stub",
    "android/content/IClipboard$Stub",
    "android/content/IContentService$Stub",
    "android/content/pm/IPackageManager$Stub",
    "android/content/pm/IShortcutService$Stub",
    "android/media/IAudioService$Stub",
    "android/media/IMediaRouterService$Stub",
    "android/media/session/ISessionManager$Stub",
    "android/net/IConnectivityManager$Stub",
    "android/net/INetworkStatsService$Stub",
    "android/os/IUserManager$Stub",
    "android/os/storage/IStorageManager$Stub",
    "android/security/keystore/IKeystoreService$Stub",
    "android/hardware/display/IDisplayManager$Stub",
    "android/view/IWindowSession$Stub",
    "android/view/autofill/IAutoFillManager$Stub",
    "com/android/internal/app/IAppOpsService$Stub",
    "com/android/internal/appwidget/IAppWidgetService$Stub",
    "com/android/internal/telephony/ITelephony$Stub",
    "com/android/internal/telephony/ITelephonyRegistry$Stub",
    "com/android/internal/view/IInputMethodManager$Stub",
    "com/huawei/android/app/IHwActivityTaskManager$Stub",
    // Framework classes resolved by the Binder/transaction hook installers
    // (0x28e57c, 0x2bf21c, 0x2c1a78, 0x2c468c, 0x2c6204, 0x2d1fd0, 0x2e22b8,
    // 0x2bf...): pre-resolved here with the same FindClass cache.
    "android/accounts/Account",
    "android/app/ActivityManager$RunningAppProcessInfo",
    "android/app/ContentProviderHolder",
    "android/app/IApplicationThread$Stub",
    "android/app/Notification",
    "android/app/ProfilerInfo",
    "android/content/ContextWrapper",
    "android/content/IContentProvider",
    "android/content/pm/PackageInstaller$SessionParams",
    "android/content/res/Configuration",
    "android/location/Location",
    "android/location/LocationRequest",
    "android/media/AudioAttributes",
    "android/net/NetworkTemplate",
    "android/net/ProxyInfo",
    "android/net/Uri",
    "android/os/Build",
    "android/os/Build$VERSION",
    "android/os/IBinder",
    "android/os/IInterface",
    "android/os/StrictMode",
    "android/os/StrictMode$ThreadPolicy$Builder",
    "android/view/ViewManager",
    "android/view/WindowManager",
    "com/android/internal/view/IInputContextCallback$Stub",
};
constexpr size_t kFrameworkClassCount = sizeof(kFrameworkClassNames) / sizeof(kFrameworkClassNames[0]);

// 0x1816dc loop: these Binder stub classes are synthesized from their dotted
// interface names at attach time (the literal "..../X$Stub" string is absent
// from the shipped binary for these entries, so keep the same construction).
const char* const kFrameworkDynamicStubs[] = {
    "android.app.IAlarmManager",
    "android.app.IAppOpsService",
    "android.app.usage.IUsageStatsManager",
    "android.content.IContentProvider",
    "android.net.wifi.IWifiManager",
    "android.os.IPowerManager",
    "android.view.IGraphicsStats",
};
constexpr size_t kFrameworkDynamicStubCount =
    sizeof(kFrameworkDynamicStubs) / sizeof(kFrameworkDynamicStubs[0]);


enum FrameworkMemberKind : uint8_t {
  kFwMethod = 0, kFwStaticMethod = 1, kFwField = 2, kFwStaticField = 3,
};

struct FrameworkMemberSeed {
  FrameworkMemberKind kind;
  const char* class_name;
  const char* member_name;
  const char* signature;
  const char* fallback_signature = nullptr;
  const char* fallback_name = nullptr;
};

const FrameworkMemberSeed kFrameworkMemberSeeds[] = {
    {kFwField, "android/content/pm/ApplicationInfo", "deviceEncryptedDataDir", "Ljava/lang/String;", nullptr, "deviceProtectedDataDir"},
    {kFwField, "android/content/pm/ApplicationInfo", "credentialEncryptedDataDir", "Ljava/lang/String;", nullptr, "credentialProtectedDataDir"},
    {kFwField, "android/content/pm/ApplicationInfo", "sharedLibraryInfos", "Ljava/util/List;"},
    {kFwField, "android/app/ActivityThread$ActivityClientRecord", "targetActivity", "Landroid/content/ComponentName;"},
    {kFwField, "android/app/ActivityThread$ActivityClientRecord", "mActivityInfo", "Landroid/content/pm/ActivityInfo;", nullptr, "activityInfo"},
    {kFwField, "android/os/BinderProxy", "mNativeData", "J"},
    {kFwField, "android/content/pm/ApplicationInfo", "targetSdkVersion", "I"},
    {kFwStaticField, "android/content/res/CompatibilityInfo", "DEFAULT_COMPATIBILITY_INFO", "Landroid/content/res/CompatibilityInfo;"},
    {kFwStaticField, "android/content/pm/ParceledListSlice", "CREATOR", "Landroid/os/Parcelable$Creator;", "Landroid/os/Parcelable$ClassLoaderCreator;"},
    {kFwStaticField, "android/app/ApplicationErrorReport$ParcelableCrashInfo", "CREATOR", "Landroid/os/Parcelable$Creator;"},
    {kFwMethod, "android/app/ActivityThread", "getDeclaredClasses", "()[Ljava/lang/Class;"},
    {kFwStaticMethod, "java/lang/System", "identityHashCode", "(Ljava/lang/Object;)I"},
    {kFwMethod, "java/lang/Class", "getName", "()Ljava/lang/String;"},
    {kFwMethod, "android/app/ActivityThread$H", "obtainMessage", "(ILjava/lang/Object;)Landroid/os/Message;"},
    {kFwMethod, "java/lang/StringBuilder", "<init>", "()V"},
    {kFwMethod, "java/lang/StringBuilder", "append", "(Ljava/lang/String;)Ljava/lang/StringBuilder;"},
    {kFwMethod, "java/lang/StringBuilder", "toString", "()Ljava/lang/String;"},
    {kFwMethod, "android/content/ComponentName", "<init>", "(Ljava/lang/String;Ljava/lang/String;)V"},
    {kFwMethod, "android/content/ComponentName", "getPackageName", "()Ljava/lang/String;"},
    {kFwMethod, "android/content/ComponentName", "getClassName", "()Ljava/lang/String;"},
    {kFwMethod, "android/graphics/drawable/Icon", "getType", "()I"},
    {kFwMethod, "android/graphics/drawable/Icon", "getResPackage", "()Ljava/lang/String;"},
    {kFwMethod, "android/graphics/drawable/Icon", "getResId", "()I"},
    {kFwStaticMethod, "android/graphics/drawable/Icon", "createWithResource", "(Ljava/lang/String;I)Landroid/graphics/drawable/Icon;"},
    {kFwMethod, "android/content/Intent", "getComponent", "()Landroid/content/ComponentName;"},
    {kFwMethod, "android/content/Intent", "setComponent", "(Landroid/content/ComponentName;)Landroid/content/Intent;"},
    {kFwMethod, "android/content/Intent", "getAction", "()Ljava/lang/String;"},
    {kFwMethod, "android/content/Intent", "getData", "()Landroid/net/Uri;"},
    {kFwMethod, "android/content/Intent", "hasCategory", "(Ljava/lang/String;)Z"},
    {kFwMethod, "android/content/Intent", "getPackage", "()Ljava/lang/String;"},
    {kFwMethod, "android/content/Intent", "getExtras", "()Landroid/os/Bundle;"},
    {kFwMethod, "android/content/Intent", "getFlags", "()I"},
    {kFwMethod, "android/content/Intent", "setFlags", "(I)Landroid/content/Intent;"},
    {kFwMethod, "android/content/Intent", "setClassName", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"},
    {kFwMethod, "android/content/Intent", "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"},
    {kFwMethod, "android/content/Intent", "putExtra", "(Ljava/lang/String;Landroid/os/Parcelable;)Landroid/content/Intent;"},
    {kFwMethod, "android/content/Intent", "getParcelableExtra", "(Ljava/lang/String;)Landroid/os/Parcelable;"},
    {kFwMethod, "android/content/Intent", "replaceExtras", "(Landroid/os/Bundle;)Landroid/content/Intent;"},
    {kFwMethod, "android/content/Intent", "<init>", "(Landroid/content/Intent;)V"},
    {kFwMethod, "android/content/Intent", "<init>", "()V"},
    {kFwMethod, "android/os/Bundle", "setClassLoader", "(Ljava/lang/ClassLoader;)V"},
    {kFwMethod, "android/os/Bundle", "keySet", "()Ljava/util/Set;"},
    {kFwMethod, "android/os/Bundle", "get", "(Ljava/lang/String;)Ljava/lang/Object;"},
    {kFwMethod, "android/os/Bundle", "<init>", "()V"},
    {kFwMethod, "android/os/Bundle", "putString", "(Ljava/lang/String;Ljava/lang/String;)V"},
    {kFwMethod, "android/os/Bundle", "putInt", "(Ljava/lang/String;I)V"},
    {kFwMethod, "android/os/Bundle", "putBoolean", "(Ljava/lang/String;Z)V"},
    {kFwMethod, "java/util/Set", "size", "()I"},
    {kFwMethod, "java/util/Set", "iterator", "()Ljava/util/Iterator;"},
    {kFwMethod, "java/util/Iterator", "hasNext", "()Z"},
    {kFwMethod, "java/util/Iterator", "next", "()Ljava/lang/Object;"},
    {kFwMethod, "java/lang/Object", "toString", "()Ljava/lang/String;"},
    {kFwMethod, "java/lang/Object", "getClass", "()Ljava/lang/Class;"},
    {kFwMethod, "android/app/LoadedApk", "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;"},
    {kFwMethod, "android/app/LoadedApk", "getClassLoader", "()Ljava/lang/ClassLoader;"},
    {kFwMethod, "android/app/LoadedApk", "getReceiverDispatcher", "(Landroid/content/BroadcastReceiver;Landroid/content/Context;Landroid/os/Handler;Landroid/app/Instrumentation;Z)Landroid/content/IIntentReceiver;"},
    {kFwField, "android/app/ActivityThread", "mInstrumentation", "Landroid/app/Instrumentation;"},
    {kFwField, "android/app/ContextImpl", "mPackageInfo", "Landroid/app/LoadedApk;"},
    {kFwMethod, "java/util/List", "size", "()I"},
    {kFwMethod, "java/util/List", "get", "(I)Ljava/lang/Object;"},
    {kFwMethod, "android/util/ArrayMap", "get", "(Ljava/lang/Object;)Ljava/lang/Object;"},
    {kFwMethod, "java/lang/ref/WeakReference", "get", "()Ljava/lang/Object;"},
    {kFwMethod, "android/os/Binder", "<init>", "()V"},
    {kFwMethod, "android/content/pm/ServiceInfo", "<init>", "()V"},
    {kFwMethod, "android/app/ActivityThread$CreateServiceData", "<init>", "()V"},
    {kFwMethod, "android/app/ActivityThread$ServiceArgsData", "<init>", "()V"},
    {kFwMethod, "android/app/ActivityThread$BindServiceData", "<init>", "()V"},
    {kFwMethod, "android/os/Message", "sendToTarget", "()V"},
    {kFwStaticMethod, "android/os/Message", "obtain", "()Landroid/os/Message;"},
    {kFwStaticMethod, "android/os/Message", "obtain", "(Landroid/os/Message;)Landroid/os/Message;"},
    {kFwMethod, "android/os/Handler", "sendMessageDelayed", "(Landroid/os/Message;J)Z"},
    {kFwMethod, "android/app/Service", "onDestroy", "()V"},
    {kFwMethod, "android/app/Service", "onBind", "(Landroid/content/Intent;)Landroid/os/IBinder;"},
    {kFwMethod, "android/view/DisplayInfo", "<init>", "()V"},
    {kFwMethod, "android/view/Display$Mode", "<init>", "(IIIF)V"},
    {kFwStaticMethod, "android/hardware/display/IDisplayManager$Stub", "asInterface", "(Landroid/os/IBinder;)Landroid/hardware/display/IDisplayManager;"},
    {kFwMethod, "android/app/Service", "onStartCommand", "(Landroid/content/Intent;II)I"},
    {kFwMethod, "android/app/Service", "onUnbind", "(Landroid/content/Intent;)Z"},
    {kFwStaticMethod, "android/app/IServiceConnection$Stub", "asInterface", "(Landroid/os/IBinder;)Landroid/app/IServiceConnection;"},
    {kFwMethod, "android/app/IServiceConnection$Stub$Proxy", "connected", "(Landroid/content/ComponentName;Landroid/os/IBinder;Z)V"},
    {kFwMethod, "android/app/IServiceConnection$Stub$Proxy", "connected", "(Landroid/content/ComponentName;Landroid/os/IBinder;)V"},
    {kFwMethod, "android/app/IServiceConnection$Stub", "connected", "(Landroid/content/ComponentName;Landroid/os/IBinder;Z)V"},
    {kFwMethod, "android/app/IServiceConnection$Stub", "connected", "(Landroid/content/ComponentName;Landroid/os/IBinder;)V"},
    {kFwMethod, "java/lang/Integer", "intValue", "()I"},
    {kFwMethod, "android/app/Activity", "onNewIntent", "(Landroid/content/Intent;)V"},
    {kFwMethod, "android/app/Activity", "setIntent", "(Landroid/content/Intent;)V"},
    {kFwMethod, "android/os/Handler", "sendMessage", "(Landroid/os/Message;)Z"},
    {kFwMethod, "android/os/Handler", "<init>", "(Landroid/os/Looper;)V"},
    {kFwStaticMethod, "android/os/Looper", "getMainLooper", "()Landroid/os/Looper;"},
    {kFwStaticMethod, "android/app/servertransaction/ClientTransaction", "obtain", "(Landroid/app/IApplicationThread;Landroid/os/IBinder;)Landroid/app/servertransaction/ClientTransaction;"},
    {kFwMethod, "android/app/servertransaction/ClientTransaction", "addCallback", "(Landroid/app/servertransaction/ClientTransactionItem;)V"},
    {kFwMethod, "android/app/servertransaction/ClientTransaction", "setLifecycleStateRequest", "(Landroid/app/servertransaction/ActivityLifecycleItem;)V"},
    {kFwMethod, "android/app/servertransaction/ClientTransaction", "schedule", "()V"},
    {kFwStaticMethod, "android/app/servertransaction/ResumeActivityItem", "obtain", "(Z)Landroid/app/servertransaction/ResumeActivityItem;"},
    {kFwMethod, "android/app/ActivityThread$ActivityClientRecord", "setState", "(I)V"},
    {kFwStaticMethod, "android/content/res/Resources", "getSystem", "()Landroid/content/res/Resources;"},
    {kFwMethod, "android/content/res/Resources", "getConfiguration", "()Landroid/content/res/Configuration;"},
    {kFwStaticMethod, "android/os/Parcel", "obtain", "()Landroid/os/Parcel;"},
    {kFwMethod, "android/os/Parcel", "unmarshall", "([BII)V"},
    {kFwMethod, "android/os/Parcel", "marshall", "()[B"},
    {kFwMethod, "android/os/Parcel", "setDataPosition", "(I)V"},
    {kFwMethod, "android/os/Parcel", "setDataSize", "(I)V"},
    {kFwMethod, "android/os/Parcel", "writeTypedObject", "(Landroid/os/Parcelable;I)V"},
    {kFwMethod, "android/os/Parcel", "readString", "()Ljava/lang/String;"},
    {kFwMethod, "android/os/Parcel", "readTypedObject", "(Landroid/os/Parcelable$Creator;)Ljava/lang/Object;"},
    {kFwMethod, "android/os/Parcel", "writeBundle", "(Landroid/os/Bundle;)V"},
    {kFwMethod, "android/os/Parcel", "readBundle", "(Ljava/lang/ClassLoader;)Landroid/os/Bundle;"},
    {kFwMethod, "android/os/Parcel", "recycle", "()V"},
    {kFwMethod, "android/os/Parcel", "dataPosition", "()I"},
    {kFwMethod, "android/os/Parcel", "hasFileDescriptors", "()Z"},
    {kFwMethod, "android/app/Activity", "getPackageName", "()Ljava/lang/String;"},
    {kFwMethod, "android/app/Activity", "getWindow", "()Landroid/view/Window;"},
    {kFwMethod, "android/app/Activity", "getActivityToken", "()Landroid/os/IBinder;"},
    {kFwMethod, "android/app/Activity", "finish", "()V"},
    {kFwMethod, "android/app/Instrumentation", "callActivityOnCreate", "(Landroid/app/Activity;Landroid/os/Bundle;)V"},
    {kFwMethod, "android/app/ActivityManager$RunningTaskInfo", "<init>", "()V"},
    {kFwMethod, "android/app/ActivityManager$MemoryInfo", "<init>", "()V"},
    {kFwStaticMethod, "java/lang/Thread", "currentThread", "()Ljava/lang/Thread;"},
    {kFwMethod, "java/lang/Thread", "getStackTrace", "()[Ljava/lang/StackTraceElement;"},
    {kFwMethod, "java/lang/Thread", "getName", "()Ljava/lang/String;"},
    {kFwStaticMethod, "android/net/NetworkInfo$State", "valueOf", "(Ljava/lang/String;)Landroid/net/NetworkInfo$State;"},
    {kFwStaticMethod, "android/app/ActivityThread", "currentActivityThread", "()Landroid/app/ActivityThread;"},
    {kFwMethod, "android/os/Handler", "sendMessageAtFrontOfQueue", "(Landroid/os/Message;)Z"},
    {kFwField, "android/os/Message", "arg1", "I"},
    {kFwField, "android/os/Message", "arg2", "I"},
    {kFwField, "android/os/Message", "what", "I"},
    {kFwField, "android/os/Message", "obj", "Ljava/lang/Object;"},
    {kFwField, "android/app/servertransaction/ClientTransaction", "mActivityCallbacks", "Ljava/util/List;"},
    {kFwField, "android/app/servertransaction/ClientTransaction", "mActivityToken", "Landroid/os/IBinder;"},
    {kFwField, "android/app/ActivityThread", "mServices", "Landroid/util/ArrayMap;"},
    {kFwField, "android/app/ActivityThread", "mH", "Landroid/app/ActivityThread$H;"},
    {kFwField, "android/app/ActivityThread", "mBoundApplication", "Landroid/app/ActivityThread$AppBindData;"},
    {kFwField, "android/app/ActivityThread", "mProcessState", "I", nullptr, "mLastProcessState"},
    {kFwField, "android/app/ActivityThread$AppBindData", "config", "Landroid/content/res/Configuration;"},
    {kFwField, "android/app/ActivityThread$AppBindData", "compatInfo", "Landroid/content/res/CompatibilityInfo;"},
    {kFwField, "android/app/ActivityThread$CreateServiceData", "token", "Landroid/os/IBinder;"},
    {kFwField, "android/app/ActivityThread$CreateServiceData", "info", "Landroid/content/pm/ServiceInfo;"},
    {kFwField, "android/app/ActivityThread$CreateServiceData", "intent", "Landroid/content/Intent;"},
    {kFwField, "android/app/ActivityThread$CreateServiceData", "compatInfo", "Landroid/content/res/CompatibilityInfo;"},
    {kFwField, "android/app/ActivityThread$ServiceArgsData", "token", "Landroid/os/IBinder;"},
    {kFwField, "android/app/ActivityThread$ServiceArgsData", "args", "Landroid/content/Intent;"},
    {kFwField, "android/app/ActivityThread$ServiceArgsData", "startId", "I"},
    {kFwField, "android/app/ActivityThread$ServiceArgsData", "flags", "I"},
    {kFwField, "android/app/Service", "mToken", "Landroid/os/IBinder;"},
    {kFwField, "android/app/ActivityThread$BindServiceData", "token", "Landroid/os/IBinder;"},
    {kFwField, "android/app/ActivityThread$BindServiceData", "intent", "Landroid/content/Intent;"},
    {kFwField, "android/content/pm/ServiceInfo", "name", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ServiceInfo", "applicationInfo", "Landroid/content/pm/ApplicationInfo;"},
    {kFwField, "android/content/pm/ActivityInfo", "name", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ActivityInfo", "applicationInfo", "Landroid/content/pm/ApplicationInfo;"},
    {kFwField, "android/app/ActivityThread$ReceiverData", "intent", "Landroid/content/Intent;"},
    {kFwField, "android/app/ActivityThread$ReceiverData", "info", "Landroid/content/pm/ActivityInfo;"},
    {kFwField, "android/app/ActivityThread$ReceiverData", "compatInfo", "Landroid/content/res/CompatibilityInfo;"},
    {kFwField, "android/view/Window", "mHardwareAccelerated", "Z"},
    {kFwField, "android/os/Parcel", "mNativePtr", "J"},
    {kFwField, "android/app/Activity", "mStartedActivity", "Z"},
    {kFwField, "android/app/Activity", "mToken", "Landroid/os/IBinder;"},
    {kFwField, "android/app/ActivityManager$RunningTaskInfo", "baseActivity", "Landroid/content/ComponentName;"},
    {kFwField, "android/app/ActivityManager$RunningTaskInfo", "id", "I"},
    {kFwField, "android/app/ActivityManager$RunningTaskInfo", "numActivities", "I"},
    {kFwField, "android/app/ActivityManager$RunningTaskInfo", "topActivity", "Landroid/content/ComponentName;"},
    {kFwMethod, "android/app/ActivityThread", "getApplication", "()Landroid/app/Application;"},
    {kFwMethod, "android/app/ActivityThread", "handleBindApplication", "(Landroid/app/ActivityThread$AppBindData;)V"},
    {kFwMethod, "android/app/ActivityThread", "handleCreateService", "(Landroid/app/ActivityThread$CreateServiceData;)V"},
    {kFwField, "android/app/ActivityThread", "mActivities", "Landroid/util/ArrayMap;"},
    {kFwField, "android/app/ActivityThread", "mPackages", "Landroid/util/ArrayMap;"},
    {kFwStaticField, "android/net/TrafficStats", "sInitialized", "Z"},
    {kFwStaticField, "android/net/TrafficStats", "sStatsService", "Landroid/net/INetworkStatsService;"},
    {kFwField, "android/view/WindowManager$LayoutParams", "token", "Landroid/os/IBinder;"},
    {kFwField, "android/app/TaskInfo", "token", "Landroid/window/WindowContainerToken;"},
    {kFwStaticField, "android/app/ActivityClient", "INTERFACE_SINGLETON", "Landroid/app/ActivityClient$ActivityClientControllerSingleton;"},
    {kFwField, "android/util/Singleton", "mInstance", "Ljava/lang/Object;"},
    {kFwField, "android/app/ActivityClient$ActivityClientControllerSingleton", "mKnownInstance", "Landroid/app/IActivityClientController;"},
    {kFwStaticField, "android/view/autofill/AutofillId", "CREATOR", "Landroid/os/Parcelable$Creator;"},
    {kFwStaticField, "android/view/autofill/AutofillValue", "CREATOR", "Landroid/os/Parcelable$Creator;"},
    {kFwField, "android/content/AttributionSource", "mAttributionSourceState", "Landroid/content/AttributionSourceState;"},
    {kFwField, "android/content/AttributionSourceState", "packageName", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ShortcutInfo", "mPackageName", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ShortcutInfo", "mActivity", "Landroid/content/ComponentName;"},
    {kFwField, "android/content/pm/ShortcutInfo", "mIcon", "Landroid/graphics/drawable/Icon;"},
    {kFwStaticField, "android/content/AttributionSourceState", "CREATOR", "Landroid/os/Parcelable$Creator;"},
    {kFwField, "android/app/ActivityThread$ActivityClientRecord", "activity", "Landroid/app/Activity;"},
    {kFwField, "android/app/ActivityThread$ActivityClientRecord", "paused", "Z"},
    {kFwField, "android/app/ActivityThread$ActivityClientRecord", "token", "Landroid/os/IBinder;"},
    {kFwField, "android/app/ActivityThread$ActivityClientRecord", "window", "Landroid/view/Window;"},
    {kFwMethod, "android/app/ActivityThread$AppBindData", "<init>", "()V"},
    {kFwField, "android/app/ActivityThread$AppBindData", "appInfo", "Landroid/content/pm/ApplicationInfo;"},
    {kFwField, "android/app/ActivityThread$AppBindData", "info", "Landroid/app/LoadedApk;"},
    {kFwField, "android/app/ActivityThread$AppBindData", "processName", "Ljava/lang/String;"},
    {kFwField, "android/app/ActivityThread$AppBindData", "providers", "Ljava/util/List;"},
    {kFwField, "android/app/ActivityThread$AppBindData", "disabledCompatChanges", "[J"},
    {kFwField, "android/app/ActivityThread$AppBindData", "mLoggableCompatChanges", "[J"},
    {kFwMethod, "android/app/Application", "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;"},
    {kFwField, "android/app/LoadedApk", "mAppDir", "Ljava/lang/String;"},
    {kFwField, "android/app/job/JobInfo", "service", "Landroid/content/ComponentName;"},
    {kFwField, "android/app/servertransaction/LaunchActivityItem", "intent", "Landroid/content/Intent;", nullptr, "mIntent"},
    {kFwField, "android/app/servertransaction/LaunchActivityItem", "mIntent", "Landroid/content/Intent;"},
    {kFwField, "android/content/ComponentName", "mClass", "Ljava/lang/String;"},
    {kFwMethod, "android/content/Context", "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;"},
    {kFwMethod, "android/content/Context", "getDataDir", "()Ljava/io/File;"},
    {kFwMethod, "android/content/Context", "registerReceiver", "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;"},
    {kFwMethod, "android/content/IntentFilter", "<init>", "()V"},
    {kFwMethod, "android/content/IntentFilter", "addAction", "(Ljava/lang/String;)V",
     "(Ljava/lang/String;)Landroid/content/IntentFilter;"},
    {kFwMethod, "com/sanbuff/stub/StubReceiverBase", "<init>", "()V"},
    {kFwStaticField, "com/sanbuff/stub/StubActivity", "sLaunchIntent", "Landroid/content/Intent;"},
    {kFwStaticField, "com/sanbuff/stub/StubActivity", "sInstance", "Landroid/app/Activity;"},
    {kFwStaticMethod, "com/sanbuff/stub/StubActivity", "finishHost", "()V"},
    {kFwStaticField, "com/sanbuff/stub/StubReceiverBase", "sLastStub", "Lcom/sanbuff/stub/StubReceiverBase;"},
    {kFwStaticField, "com/sanbuff/stub/StubReceiverBase", "sLastIntent", "Landroid/content/Intent;"},
    {kFwMethod, "android/content/Context", "getPackageManager", "()Landroid/content/pm/PackageManager;"},
    {kFwMethod, "android/content/Context", "getResources", "()Landroid/content/res/Resources;"},
    {kFwMethod, "android/content/Context", "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"},
    {kFwMethod, "android/content/Intent", "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;"},
    {kFwMethod, "android/content/Intent", "setPackage", "(Ljava/lang/String;)Landroid/content/Intent;"},
    {kFwMethod, "android/content/pm/ActivityInfo", "<init>", "()V"},
    {kFwMethod, "android/content/pm/PackageInfo", "<init>", "()V"},
    {kFwMethod, "android/content/pm/ApplicationInfo", "<init>", "()V"},
    {kFwMethod, "android/content/pm/ProviderInfo", "<init>", "()V"},
    {kFwMethod, "android/content/pm/Signature", "<init>", "([B)V"},
    {kFwMethod, "android/app/ResultInfo", "<init>", "(Ljava/lang/String;IILandroid/content/Intent;)V"},
    {kFwField, "android/content/pm/ActivityInfo", "flags", "I"},
    {kFwField, "android/content/pm/ActivityInfo", "launchMode", "I"},
    {kFwField, "android/content/pm/ActivityInfo", "theme", "I"},
    {kFwField, "android/content/pm/ActivityInfo", "packageName", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ActivityInfo", "processName", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ActivityInfo", "taskAffinity", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ActivityInfo", "targetActivity", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ActivityInfo", "screenOrientation", "I"},
    {kFwField, "android/content/pm/ActivityInfo", "configChanges", "I"},
    {kFwField, "android/content/pm/ApplicationInfo", "className", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ApplicationInfo", "credentialProtectedDataDir", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ApplicationInfo", "dataDir", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ApplicationInfo", "deviceProtectedDataDir", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ApplicationInfo", "flags", "I"},
    {kFwField, "android/content/pm/ApplicationInfo", "nativeLibraryDir", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ApplicationInfo", "packageName", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ApplicationInfo", "publicSourceDir", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/ApplicationInfo", "splitSourceDirs", "[Ljava/lang/String;"},
    {kFwField, "android/content/pm/ApplicationInfo", "sourceDir", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/PackageInfo", "packageName", "Ljava/lang/String;"},
    {kFwField, "android/content/pm/PackageInfo", "activities", "[Landroid/content/pm/ActivityInfo;"},
    {kFwField, "android/content/pm/PackageInfo", "applicationInfo", "Landroid/content/pm/ApplicationInfo;"},
    {kFwField, "android/content/pm/PackageInfo", "providers", "[Landroid/content/pm/ProviderInfo;"},
    {kFwField, "android/content/pm/PackageInfo", "receivers", "[Landroid/content/pm/ActivityInfo;"},
    {kFwField, "android/content/pm/PackageInfo", "services", "[Landroid/content/pm/ServiceInfo;"},
    {kFwField, "android/content/pm/PackageInfo", "signingInfo", "Landroid/content/pm/SigningInfo;"},
    {kFwStaticMethod, "android/os/ServiceManager", "listServices", "()[Ljava/lang/String;"},
    {kFwMethod, "android/content/pm/PackageManager", "getActivityInfo", "(Landroid/content/ComponentName;I)Landroid/content/pm/ActivityInfo;"},
    {kFwMethod, "android/content/pm/PackageManager", "getApplicationInfo", "(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;"},
    {kFwMethod, "android/content/pm/PackageManager", "getPackageArchiveInfo", "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;"},
    {kFwMethod, "android/content/pm/ParceledListSlice", "<init>", "(Ljava/util/List;)V"},
    {kFwMethod, "android/content/pm/ResolveInfo", "<init>", "()V"},
    {kFwField, "android/content/pm/ServiceInfo", "flags", "I"},
    {kFwField, "android/content/pm/ServiceInfo", "processName", "Ljava/lang/String;"},
    {kFwField, "android/view/DisplayInfo", "logicalWidth", "I"},
    {kFwField, "android/view/DisplayInfo", "logicalHeight", "I"},
    {kFwField, "android/view/DisplayInfo", "appWidth", "I"},
    {kFwField, "android/view/DisplayInfo", "appHeight", "I"},
    {kFwField, "android/view/DisplayInfo", "densityDpi", "I", nullptr, "logicalDensityDpi"},
    {kFwField, "android/view/DisplayInfo", "logicalDensityDpi", "I"},
    {kFwField, "android/view/DisplayInfo", "refreshRate", "F", nullptr, "renderFrameRate"},
    {kFwField, "android/view/DisplayInfo", "supportedModes", "[Landroid/view/Display$Mode;"},
    {kFwField, "android/view/DisplayInfo", "defaultModeId", "I"},
    {kFwField, "android/view/DisplayInfo", "modeId", "I"},
    {kFwField, "android/view/DisplayInfo", "name", "Ljava/lang/String;"},
    {kFwField, "android/view/DisplayInfo", "state", "I"},
    {kFwField, "android/view/DisplayInfo", "type", "I"},
    {kFwField, "android/view/DisplayInfo", "flags", "I"},
    {kFwField, "android/view/DisplayInfo", "uniqueId", "Ljava/lang/String;"},
    {kFwField, "android/view/DisplayInfo", "address", "Ljava/lang/String;"},
    {kFwStaticField, "android/hardware/display/DisplayManagerGlobal", "sInstance", "Landroid/hardware/display/DisplayManagerGlobal;"},
    {kFwField, "android/hardware/display/DisplayManagerGlobal", "mDm", "Landroid/hardware/display/IDisplayManager;"},
    {kFwField, "android/content/pm/SharedLibraryInfo", "mFile", "Landroid/os/ParcelFileDescriptor;"},
    {kFwField, "android/net/NetworkInfo", "mIsAvailable", "Z"},
    {kFwField, "android/net/NetworkInfo", "mIsRoaming", "Z"},
    {kFwField, "android/net/NetworkInfo", "mNetworkType", "I"},
    {kFwField, "android/net/NetworkInfo", "mState", "Landroid/net/NetworkInfo$State;"},
    {kFwField, "android/net/NetworkInfo", "mSubtype", "I"},
    {kFwField, "android/net/NetworkInfo", "mSubtypeName", "Ljava/lang/String;"},
    {kFwField, "android/net/NetworkInfo", "mTypeName", "Ljava/lang/String;"},
    {kFwMethod, "android/os/Parcelable$Creator", "createFromParcel", "(Landroid/os/Parcel;)Ljava/lang/Object;"},
    {kFwStaticMethod, "android/os/Process", "myUid", "()I"},
    {kFwMethod, "android/util/ArrayMap", "size", "()I"},
    {kFwMethod, "android/util/ArrayMap", "valueAt", "(I)Ljava/lang/Object;"},
    {kFwMethod, "android/view/Window", "addFlags", "(I)V"},
    {kFwMethod, "android/view/Window", "getDecorView", "()Landroid/view/View;"},
    {kFwField, "android/view/inputmethod/EditorInfo", "packageName", "Ljava/lang/String;"},
    {kFwMethod, "java/io/File", "getAbsolutePath", "()Ljava/lang/String;"},
    {kFwMethod, "java/io/File", "getPath", "()Ljava/lang/String;"},
    {kFwStaticMethod, "java/lang/Boolean", "valueOf", "(Z)Ljava/lang/Boolean;"},
    {kFwMethod, "java/lang/ClassLoader", "getName", "()Ljava/lang/String;"},
    {kFwMethod, "java/lang/ClassLoader", "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"},
    {kFwStaticMethod, "java/lang/Integer", "valueOf", "(I)Ljava/lang/Integer;"},
    {kFwMethod, "java/lang/StackTraceElement", "toString", "()Ljava/lang/String;"},
    {kFwMethod, "java/lang/Throwable", "getMessage", "()Ljava/lang/String;"},
    {kFwMethod, "java/lang/Throwable", "getStackTrace", "()[Ljava/lang/StackTraceElement;"},
    {kFwMethod, "java/lang/Throwable", "toString", "()Ljava/lang/String;"},
    {kFwMethod, "java/lang/reflect/Field", "get", "(Ljava/lang/Object;)Ljava/lang/Object;"},
    {kFwMethod, "java/lang/reflect/Field", "getBoolean", "(Ljava/lang/Object;)Z"},
    {kFwMethod, "java/lang/reflect/Field", "getInt", "(Ljava/lang/Object;)I"},
    {kFwMethod, "java/lang/reflect/Field", "getLong", "(Ljava/lang/Object;)J"},
    {kFwMethod, "java/lang/reflect/Field", "getName", "()Ljava/lang/String;"},
    {kFwMethod, "java/lang/reflect/Field", "getType", "()Ljava/lang/Class;"},
    {kFwMethod, "java/lang/reflect/Field", "setAccessible", "(Z)V"},
    {kFwMethod, "java/lang/reflect/Field", "set", "(Ljava/lang/Object;Ljava/lang/Object;)V"},
    {kFwMethod, "java/lang/reflect/Field", "setInt", "(Ljava/lang/Object;I)V"},
    {kFwMethod, "java/lang/reflect/Field", "setLong", "(Ljava/lang/Object;J)V"},
    {kFwMethod, "java/lang/reflect/Method", "getName", "()Ljava/lang/String;"},
    {kFwMethod, "java/lang/reflect/Method", "getParameterTypes", "()[Ljava/lang/Class;"},
    {kFwMethod, "java/lang/reflect/Method", "invoke", "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;"},
    {kFwMethod, "java/lang/reflect/Method", "toString", "()Ljava/lang/String;"},
    {kFwStaticMethod, "java/security/Security", "removeProvider", "(Ljava/lang/String;)V"},
    {kFwMethod, "android/content/pm/SharedLibraryInfo", "<init>", "(Ljava/lang/String;Ljava/lang/String;Ljava/util/List;Ljava/lang/String;JILandroid/content/pm/VersionedPackage;Ljava/util/List;Ljava/util/List;)V"},
    {kFwMethod, "java/util/ArrayList", "<init>", "()V"},
    {kFwMethod, "java/util/ArrayList", "add", "(Ljava/lang/Object;)Z"},
    {kFwMethod, "java/util/ArrayList", "size", "()I"},
    {kFwMethod, "java/util/ArrayList", "get", "(I)Ljava/lang/Object;"},
    {kFwStaticMethod, "java/util/Collections", "emptyList", "()Ljava/util/List;"},
    {kFwMethod, "com/android/internal/content/ReferrerIntent", "<init>", "(Landroid/content/Intent;Ljava/lang/String;)V"},
    {kFwMethod, "java/util/Map", "keySet", "()Ljava/util/Set;"},
    {kFwMethod, "java/util/Map", "get", "(Ljava/lang/Object;)Ljava/lang/Object;"},
    {kFwMethod, "java/util/Map", "remove", "(Ljava/lang/Object;)Ljava/lang/Object;"},
    {kFwMethod, "android/app/ActivityThread", "performLaunchActivity", "(Landroid/app/ActivityThread$ActivityClientRecord;Landroid/content/Intent;)Landroid/app/Activity;"},
    {kFwMethod, "android/app/Instrumentation", "newActivity", "(Ljava/lang/ClassLoader;Ljava/lang/String;Landroid/content/Intent;)Landroid/app/Activity;"},
    {kFwMethod, "android/app/ActivityThread", "handleLaunchActivity", "(Landroid/app/ActivityThread$ActivityClientRecord;Landroid/app/servertransaction/PendingTransactionActions;Landroid/content/Intent;)Landroid/app/Activity;",
     "(Landroid/app/ActivityThread$ActivityClientRecord;Landroid/app/servertransaction/PendingTransactionActions;ILandroid/content/Intent;)Landroid/app/Activity;"},
    {kFwStaticMethod, "android/os/BinderProxy", "getInstance", "(JJ)Landroid/os/BinderProxy;"},
    {kFwMethod, "sun/misc/Unsafe", "allocateInstance", "(Ljava/lang/Class;)Ljava/lang/Object;"},
    {kFwMethod, "sun/misc/Unsafe", "getLong", "(Ljava/lang/Object;J)J"},
    {kFwMethod, "sun/misc/Unsafe", "objectFieldOffset", "(Ljava/lang/reflect/Field;)J"},
    {kFwMethod, "sun/misc/Unsafe", "putLong", "(Ljava/lang/Object;JJ)V"},
    {kFwStaticField, "sun/misc/Unsafe", "theUnsafe", "Lsun/misc/Unsafe;"},
    {kFwStaticMethod, "android/app/IActivityManager$Stub", "asInterface", "(Landroid/os/IBinder;)Landroid/app/IActivityManager;"},
    {kFwStaticMethod, "android/app/IActivityClientController$Stub", "asInterface", "(Landroid/os/IBinder;)Landroid/app/IActivityClientController;"},
    {kFwStaticMethod, "android/app/IActivityTaskManager$Stub", "asInterface", "(Landroid/os/IBinder;)Landroid/app/IActivityTaskManager;"},
    {kFwStaticField, "android/app/ActivityManager", "IActivityManagerSingleton", "Landroid/util/Singleton;"},
    {kFwStaticField, "android/app/ActivityTaskManager", "IActivityTaskManagerSingleton", "Landroid/util/Singleton;"},
    {kFwStaticMethod, "android/content/pm/IPackageManager$Stub", "asInterface", "(Landroid/os/IBinder;)Landroid/content/pm/IPackageManager;"},
    {kFwStaticField, "android/app/ActivityThread", "sPackageManager", "Landroid/content/pm/IPackageManager;"},
    {kFwField, "android/app/ApplicationPackageManager", "mPM", "Landroid/content/pm/IPackageManager;"},
    {kFwStaticMethod, "com/huawei/android/app/IHwActivityTaskManager$Stub", "asInterface", "(Landroid/os/IBinder;)Lcom/huawei/android/app/IHwActivityTaskManager;"},
    {kFwStaticField, "com/huawei/android/app/HwActivityTaskManager", "IActivityTaskManagerSingleton", "Landroid/util/Singleton;"},
    {kFwStaticMethod, "android/view/IWindowSession$Stub", "asInterface", "(Landroid/os/IBinder;)Landroid/view/IWindowSession;"},
    {kFwStaticField, "android/view/WindowManagerGlobal", "sWindowSession", "Landroid/view/IWindowSession;"},
    {kFwField, "android/view/WindowManagerGlobal", "mViews", "Ljava/util/ArrayList;"},
    {kFwStaticMethod, "android/view/WindowManagerGlobal", "getInstance", "()Landroid/view/WindowManagerGlobal;"},
    {kFwStaticMethod, "dalvik/system/DexFile", "openDexFileNative", "(Ljava/lang/String;Ljava/lang/String;ILjava/lang/ClassLoader;[Ldalvik/system/DexPathList$Element;)Ljava/lang/Object;"},
    {kFwMethod, "android/view/accessibility/AccessibilityNodeInfo", "getChildId", "(I)J"},
    {kFwMethod, "java/lang/Class", "getDeclaredFields", "()[Ljava/lang/reflect/Field;"},
    {kFwMethod, "java/lang/Class", "getDeclaredMethods", "()[Ljava/lang/reflect/Method;"},
    {kFwMethod, "java/lang/Class", "getDeclaredField", "(Ljava/lang/String;)Ljava/lang/reflect/Field;"},
    {kFwMethod, "java/lang/Class", "getSuperclass", "()Ljava/lang/Class;"},
};
constexpr size_t kFrameworkMemberCount = sizeof(kFrameworkMemberSeeds) / sizeof(kFrameworkMemberSeeds[0]);

// Dynamic lookups the original resolves by reflection because the method
// signature varies between framework versions (FUN_00189aac): the helper
// walks Class.getDeclaredMethods and keeps the first overload whose name
// matches.
struct FrameworkDynamicSeed {
  const char* class_name;
  const char* method_name;
};
const FrameworkDynamicSeed kFrameworkDynamicSeeds[] = {
    {"android/app/ActivityThread", "getApplicationThread"},
    {"android/app/servertransaction/ClientTransaction", "schedule"},
    {"android/app/servertransaction/ResumeActivityItem", "obtain"},
    {"android/app/ActivityThread$ApplicationThread", "scheduleReceiver"},
    {"android/app/ActivityThread$ApplicationThread", "scheduleCreateService"},
    {"android/app/ActivityThread$ApplicationThread", "scheduleBindService"},
    {"android/app/ActivityThread$ApplicationThread", "scheduleStopService"},
    {"android/app/servertransaction/TransactionExecutor", "execute"},
    {"android/app/servertransaction/TransactionExecutor", "executeLifecycleState"},
    {"android/app/ActivityThread", "getActivityClient"},
    {"android/app/ActivityThread", "handleResumeActivity"},
    {"android/app/ContextImpl", "createActivityContext"},
};

jclass g_fw_classes[kFrameworkClassCount] = {};
constexpr size_t kFrameworkExtraClassCount = 64;
char g_fw_extra_storage[kFrameworkExtraClassCount][192] = {};
const char* g_fw_extra_names[kFrameworkExtraClassCount] = {};
jclass g_fw_extra_classes[kFrameworkExtraClassCount] = {};
struct FrameworkMemberCache {
  jmethodID method;
  jfieldID field;
  // Alternate method signature kept in its own slot so a hit only returns the
  // method ID resolved for the exact signature the caller asked for.
  jmethodID fallback_method;
};
FrameworkMemberCache g_fw_members[kFrameworkMemberCount] = {};
constexpr size_t kFrameworkDynamicCount =
    sizeof(kFrameworkDynamicSeeds) / sizeof(kFrameworkDynamicSeeds[0]);
jmethodID g_fw_dynamic_methods[kFrameworkDynamicCount] = {};
bool g_fw_dynamic_static[kFrameworkDynamicCount] = {};
bool g_fw_dynamic_resolved[kFrameworkDynamicCount] = {};
char g_fw_dynamic_descriptors[kFrameworkDynamicCount][256] = {};

size_t class_slot(JNIEnv* env, const char* name) {
  if (!env || !name)
    return kFrameworkClassCount;
  for (size_t i = 0; i < kFrameworkClassCount; i++) {
    if (strcmp(kFrameworkClassNames[i], name) == 0)
      return i;
  }
  return kFrameworkClassCount;
}

// Resolve JNI descriptor of a Method's declaring class parameter/return type
// via java.lang.Class methods available on every supported API level.
bool class_name_to_descriptor(JNIEnv* env, jobject cls, char* out,
                              size_t out_size) {
  if (!env || !cls || out_size < 2)
    return false;
  jclass obj_cls = env->GetObjectClass(cls);
  if (!obj_cls)
    return false;
  jmethodID is_primitive =
      env->GetMethodID(obj_cls, "isPrimitive", "()Z");
  jmethodID get_name =
      env->GetMethodID(obj_cls, "getName", "()Ljava/lang/String;");
  jboolean primitive = JNI_FALSE;
  if (is_primitive) {
    primitive = env->CallBooleanMethod(cls, is_primitive);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      primitive = JNI_FALSE;
    }
  }
  jstring jname = get_name
                      ? static_cast<jstring>(
                            env->CallObjectMethod(cls, get_name))
                      : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    jname = nullptr;
  }
  char name[256] = {};
  bool ok = jname && jni_copy_string(env, jname, name, sizeof(name));
  if (jname)
    env->DeleteLocalRef(jname);
  env->DeleteLocalRef(obj_cls);
  if (!ok || !name[0])
    return false;
  if (primitive) {
    char c = 0;
    if (strcmp(name, "int") == 0) c = 'I';
    else if (strcmp(name, "boolean") == 0) c = 'Z';
    else if (strcmp(name, "byte") == 0) c = 'B';
    else if (strcmp(name, "char") == 0) c = 'C';
    else if (strcmp(name, "short") == 0) c = 'S';
    else if (strcmp(name, "long") == 0) c = 'J';
    else if (strcmp(name, "float") == 0) c = 'F';
    else if (strcmp(name, "double") == 0) c = 'D';
    else if (strcmp(name, "void") == 0) c = 'V';
    if (!c || out_size < 2)
      return false;
    out[0] = c;
    out[1] = '\0';
    return true;
  }
  for (char* p = name; *p; ++p)
    if (*p == '.')
      *p = '/';
  size_t len = strlen(name);
  // Class.getName() of an array already is a valid JNI descriptor; only
  // ordinary class names get wrapped in L...;
  if (name[0] == '[') {
    if (len + 1 > out_size)
      return false;
    memcpy(out, name, len + 1);
    return true;
  }
  if (len + 3 > out_size)
    return false;
  out[0] = 'L';
  memcpy(out + 1, name, len);
  out[len + 1] = ';';
  out[len + 2] = '\0';
  return true;
}

// Build "(<params>)<ret>" for a reflected java.lang.reflect.Method.
bool reflected_method_descriptor(JNIEnv* env, jobject method, char* out,
                                 size_t out_size) {
  if (!env || !method || out_size < 4)
    return false;
  jclass method_cls = env->GetObjectClass(method);
  if (!method_cls)
    return false;
  jmethodID get_return =
      env->GetMethodID(method_cls, "getReturnType", "()Ljava/lang/Class;");
  jmethodID get_params =
      env->GetMethodID(method_cls, "getParameterTypes",
                       "()[Ljava/lang/Class;");
  jobject ret_cls =
      get_return ? env->CallObjectMethod(method, get_return) : nullptr;
  jobjectArray params =
      get_params ? static_cast<jobjectArray>(
                       env->CallObjectMethod(method, get_params))
                 : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    ret_cls = nullptr;
    params = nullptr;
  }
  bool ok = false;
  if (ret_cls && params && out_size > 4) {
    size_t pos = 0;
    out[pos++] = '(';
    jsize n = env->GetArrayLength(params);
    for (jsize i = 0; i < n && pos + 2 < out_size; i++) {
      jobject p = env->GetObjectArrayElement(params, i);
      char desc[256] = {};
      bool pd = p && class_name_to_descriptor(env, p, desc, sizeof(desc));
      if (p)
        env->DeleteLocalRef(p);
      if (!pd) {
        pos = 0;
        break;
      }
      size_t dl = strlen(desc);
      if (pos + dl + 4 >= out_size) {
        pos = 0;
        break;
      }
      memcpy(out + pos, desc, dl);
      pos += dl;
    }
    if (pos > 0) {
      out[pos++] = ')';
      char rdesc[256] = {};
      if (class_name_to_descriptor(env, ret_cls, rdesc, sizeof(rdesc))) {
        size_t rl = strlen(rdesc);
        if (pos + rl + 1 <= out_size) {
          memcpy(out + pos, rdesc, rl);
          pos += rl;
          out[pos] = '\0';
          ok = true;
        }
      }
    }
    if (!ok && n >= 0)
      out[0] = '\0';
  }
  if (ret_cls)
    env->DeleteLocalRef(ret_cls);
  if (params)
    env->DeleteLocalRef(params);
  env->DeleteLocalRef(method_cls);
  return ok;
}

// FUN_00189aac / FUN_00189db0 / FUN_0018b660: resolve a method by class and
// name through Class.getDeclaredMethods.  Every candidate is validated
// against the declaring class, static/instance modifier, method name and the
// complete descriptor built from its parameter and return types before the
// JNI method ID is accepted.
bool resolve_dynamic_method_ex(JNIEnv* env, const char* class_name,
                               const char* method_name, jmethodID* out_method,
                               bool* out_static, char* out_descriptor,
                               size_t out_size) {
  if (out_method)
    *out_method = nullptr;
  if (out_static)
    *out_static = false;
  if (out_descriptor && out_size)
    out_descriptor[0] = '\0';
  if (!env || !class_name || !method_name || !*method_name)
    return false;
  jclass cls = framework_find_class(env, class_name);
  if (!cls)
    return false;
  jclass cls_cls = env->FindClass("java/lang/Class");
  if (!cls_cls) {
    env->ExceptionClear();
    return false;
  }
  jmethodID get_declared =
      env->GetMethodID(cls_cls, "getDeclaredMethods",
                       "()[Ljava/lang/reflect/Method;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    get_declared = nullptr;
  }
  jobjectArray methods =
      get_declared
          ? static_cast<jobjectArray>(
                env->CallObjectMethod(cls, get_declared))
          : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    methods = nullptr;
  }
  jmethodID result = nullptr;
  bool result_static = false;
  char result_desc[256] = {};
  jclass method_cls = nullptr;
  jclass modifier_cls = nullptr;
  jmethodID get_name = nullptr;
  jmethodID get_modifiers = nullptr;
  jmethodID is_static_mod = nullptr;
  if (methods) {
    method_cls = env->FindClass("java/lang/reflect/Method");
    if (method_cls) {
      get_name =
          env->GetMethodID(method_cls, "getName", "()Ljava/lang/String;");
      get_modifiers =
          env->GetMethodID(method_cls, "getModifiers", "()I");
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      get_name = nullptr;
      get_modifiers = nullptr;
    }
    modifier_cls = env->FindClass("java/lang/reflect/Modifier");
    if (modifier_cls) {
      is_static_mod = env->GetStaticMethodID(
          modifier_cls, "isStatic", "(I)Z");
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      is_static_mod = nullptr;
    }
    jsize n = env->GetArrayLength(methods);
    for (jsize i = 0; i < n && !result; i++) {
      jobject m = env->GetObjectArrayElement(methods, i);
      if (!m)
        continue;
      jstring jname = get_name
                          ? static_cast<jstring>(
                                env->CallObjectMethod(m, get_name))
                          : nullptr;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        jname = nullptr;
      }
      char name[128] = {};
      bool match = jname && jni_copy_string(env, jname, name, sizeof(name)) &&
                   strcmp(name, method_name) == 0;
      if (jname)
        env->DeleteLocalRef(jname);
      if (!match) {
        env->DeleteLocalRef(m);
        continue;
      }
      // Modifier validation: an unknown modifier must not be treated as an
      // instance method.
      bool static_flag = false;
      bool modifiers_ok = false;
      if (get_modifiers && is_static_mod) {
        jint modifiers = env->CallIntMethod(m, get_modifiers);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        } else {
          jboolean st = env->CallStaticBooleanMethod(
              modifier_cls, is_static_mod, modifiers);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
          } else {
            static_flag = st == JNI_TRUE;
            modifiers_ok = true;
          }
        }
      }
      if (!modifiers_ok) {
        env->DeleteLocalRef(m);
        continue;
      }
      char desc[256] = {};
      if (!reflected_method_descriptor(env, m, desc, sizeof(desc))) {
        env->DeleteLocalRef(m);
        continue;
      }
      jmethodID mid = env->FromReflectedMethod(m);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        mid = nullptr;
      }
      if (!mid) {
        mid = static_flag
                  ? env->GetStaticMethodID(cls, method_name, desc)
                  : env->GetMethodID(cls, method_name, desc);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          mid = nullptr;
        }
      }
      if (mid) {
        result = mid;
        result_static = static_flag;
        snprintf(result_desc, sizeof(result_desc), "%s", desc);
      }
      env->DeleteLocalRef(m);
    }
    if (method_cls)
      env->DeleteLocalRef(method_cls);
    if (modifier_cls)
      env->DeleteLocalRef(modifier_cls);
    env->DeleteLocalRef(methods);
  }
  env->DeleteLocalRef(cls_cls);
  if (!result)
    return false;
  if (out_method)
    *out_method = result;
  if (out_static)
    *out_static = result_static;
  if (out_descriptor && out_size)
    snprintf(out_descriptor, out_size, "%s", result_desc);
  return true;
}

[[maybe_unused]] jmethodID resolve_dynamic_method(JNIEnv* env,
                                                  const char* class_name,
                                                  const char* method_name) {
  jmethodID mid = nullptr;
  if (!resolve_dynamic_method_ex(env, class_name, method_name, &mid, nullptr,
                                 nullptr, 0))
    return nullptr;
  return mid;
}

}  // namespace

// Dynamic method lookup result for callers that need the descriptor (for
// example to distinguish void from reference return types before invoking).
jmethodID framework_get_dynamic_method(JNIEnv* env, const char* class_name,
                                       const char* method_name,
                                       bool* out_static, char* out_descriptor,
                                       size_t out_size) {
  if (out_static)
    *out_static = false;
  if (out_descriptor && out_size)
    out_descriptor[0] = '\0';
  if (!env || !class_name || !method_name)
    return nullptr;
  note_lookup();
  for (size_t i = 0; i < kFrameworkDynamicCount; i++) {
    const auto& d = kFrameworkDynamicSeeds[i];
    if (strcmp(d.class_name, class_name) != 0 ||
        strcmp(d.method_name, method_name) != 0)
      continue;
    if (!g_fw_dynamic_resolved[i]) {
      g_fw_dynamic_resolved[i] = resolve_dynamic_method_ex(
          env, d.class_name, d.method_name, &g_fw_dynamic_methods[i],
          &g_fw_dynamic_static[i], g_fw_dynamic_descriptors[i],
          sizeof(g_fw_dynamic_descriptors[i]));
    }
    if (!g_fw_dynamic_methods[i])
      return nullptr;
    if (out_static)
      *out_static = g_fw_dynamic_static[i];
    if (out_descriptor && out_size)
      snprintf(out_descriptor, out_size, "%s", g_fw_dynamic_descriptors[i]);
    return g_fw_dynamic_methods[i];
  }
  jmethodID mid = nullptr;
  bool is_static = false;
  char desc[256] = {};
  if (!resolve_dynamic_method_ex(env, class_name, method_name, &mid,
                                 &is_static, desc, sizeof(desc)))
    return nullptr;
  if (out_static)
    *out_static = is_static;
  if (out_descriptor && out_size)
    snprintf(out_descriptor, out_size, "%s", desc);
  return mid;
}

// FUN_00181284 - FindClass + NewGlobalRef cached by class name.
jclass framework_find_class(JNIEnv* env, const char* name) {
  if (!env || !name)
    return nullptr;
  note_lookup();
  size_t slot = class_slot(env, name);
  if (slot == kFrameworkClassCount) {
    // Not part of the pre-seeded list: allocate one of the overflow slots so
    // repeated callers still share a global reference.
    size_t free_slot = kFrameworkExtraClassCount;
    for (size_t i = 0; i < kFrameworkExtraClassCount; i++) {
      if (g_fw_extra_classes[i] &&
          strcmp(g_fw_extra_names[i], name) == 0)
        return g_fw_extra_classes[i];
      if (!g_fw_extra_classes[i] && free_slot == kFrameworkExtraClassCount)
        free_slot = i;
    }
    if (free_slot == kFrameworkExtraClassCount) {
      // Table full: do not create an untracked GlobalRef that can never be
      // released.  Failed lookups return null and keep the slot table intact.
      return nullptr;
    }
    jclass local = env->FindClass(name);
    if (!local) {
      env->ExceptionClear();
      return nullptr;
    }
    jclass global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    if (!global) {
      env->ExceptionClear();
      return nullptr;
    }
    // Keep the name string alive in a static buffer (seeded names are
    // literals; overflow names are literals from callers in this library).
    g_fw_extra_names[free_slot] = name;
    g_fw_extra_classes[free_slot] = global;
    return global;
  }
  if (g_fw_classes[slot])
    return g_fw_classes[slot];
  jclass local = env->FindClass(name);
  if (!local) {
    env->ExceptionClear();
    return nullptr;
  }
  jclass global = static_cast<jclass>(env->NewGlobalRef(local));
  env->DeleteLocalRef(local);
  if (!global) {
    env->ExceptionClear();
    return nullptr;
  }
  g_fw_classes[slot] = global;
  return global;
}

// FUN_001861e8 / FUN_00186410 / FUN_00186304 / FUN_00186678.
jmethodID framework_get_method(JNIEnv* env, const char* class_name,
                               const char* name, const char* sig,
                               bool is_static, bool seed_only) {
  if (!env || !class_name || !name || !sig)
    return nullptr;
  note_lookup();
  for (size_t i = 0; i < kFrameworkMemberCount; i++) {
    const auto& s = kFrameworkMemberSeeds[i];
    bool static_flag = s.kind == kFwStaticMethod;
    if (s.kind == kFwMethod || s.kind == kFwStaticMethod) {
      const bool primary = strcmp(s.signature, sig) == 0;
      const bool fallback =
          s.fallback_signature && strcmp(s.fallback_signature, sig) == 0;
      if (static_flag == is_static &&
          strcmp(s.class_name, class_name) == 0 &&
          strcmp(s.member_name, name) == 0 && (primary || fallback)) {
        jmethodID* cached = primary ? &g_fw_members[i].method
                                    : &g_fw_members[i].fallback_method;
        if (*cached)
          return *cached;
        jclass cls = framework_find_class(env, class_name);
        if (!cls)
          return nullptr;
        jmethodID mid = is_static
                            ? env->GetStaticMethodID(cls, name, sig)
                            : env->GetMethodID(cls, name, sig);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          return nullptr;
        }
        *cached = mid;
        return mid;
      }
    }
  }
  if (seed_only)
    return nullptr;
  jclass cls = framework_find_class(env, class_name);
  if (!cls)
    return nullptr;
  jmethodID mid = is_static ? env->GetStaticMethodID(cls, name, sig)
                            : env->GetMethodID(cls, name, sig);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  return mid;
}

// FUN_00185eec / FUN_00186544 / FUN_00186008 / FUN_00186794 / FUN_00186124.
jfieldID framework_get_field(JNIEnv* env, const char* class_name,
                             const char* name, const char* sig, bool is_static) {
  if (!env || !class_name || !name || !sig)
    return nullptr;
  note_lookup();
  for (size_t i = 0; i < kFrameworkMemberCount; i++) {
    const auto& s = kFrameworkMemberSeeds[i];
    bool static_flag = s.kind == kFwStaticField;
    if (s.kind == kFwField || s.kind == kFwStaticField) {
      const bool primary_name = strcmp(s.member_name, name) == 0;
      const bool fallback_name =
          s.fallback_name && strcmp(s.fallback_name, name) == 0;
      const bool primary_sig = strcmp(s.signature, sig) == 0;
      const bool fallback_sig =
          s.fallback_signature && strcmp(s.fallback_signature, sig) == 0;
      if (static_flag == is_static &&
          strcmp(s.class_name, class_name) == 0 &&
          (primary_name || fallback_name) &&
          (primary_sig || (s.fallback_signature && fallback_sig))) {
        if (g_fw_members[i].field)
          return g_fw_members[i].field;
        jclass cls = framework_find_class(env, class_name);
        if (!cls)
          return nullptr;
        const char* try_names[2] = {s.member_name, s.fallback_name};
        const char* try_sigs[2] = {s.signature, s.fallback_signature};
        jfieldID fid = nullptr;
        for (int t = 0; t < 2 && !fid; t++) {
          const char* field_name = t == 0 ? try_names[0]
                                          : (s.fallback_name ? s.fallback_name : s.member_name);
          const char* field_sig = t == 0 ? try_sigs[0]
                                         : (s.fallback_signature ? s.fallback_signature : s.signature);
          if (!field_name || !field_sig) continue;
          fid = is_static ? env->GetStaticFieldID(cls, field_name, field_sig)
                          : env->GetFieldID(cls, field_name, field_sig);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            fid = nullptr;
          }
        }
        if (!fid)
          return nullptr;
        g_fw_members[i].field = fid;
        return fid;
      }
    }
  }
  jclass cls = framework_find_class(env, class_name);
  if (!cls)
    return nullptr;
  jfieldID fid = is_static ? env->GetStaticFieldID(cls, name, sig)
                           : env->GetFieldID(cls, name, sig);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  return fid;
}

// FUN_0017c9fc -> FUN_001816dc / FUN_00182460.  Called from
// enter_host_attach() once the engine runs in the host process.  Resolved
// entries are retained permanently; a later call after a partial result only
// retries the unresolved entries without duplicating global references.
namespace {

// Log unresolved classes/members in small batches so logcat line limits never
// truncate the diagnostic list.
void log_missing_framework_entries() {
  std::vector<std::string> missing;
  for (size_t i = 0; i < kFrameworkClassCount; i++)
    if (!g_fw_classes[i]) missing.emplace_back(kFrameworkClassNames[i]);
  for (size_t i = 0; i < kFrameworkMemberCount; i++) {
    const auto& s = kFrameworkMemberSeeds[i];
    const bool is_field = s.kind == kFwField || s.kind == kFwStaticField;
    const bool resolved =
        is_field ? g_fw_members[i].field != nullptr
                 : (g_fw_members[i].method != nullptr ||
                    g_fw_members[i].fallback_method != nullptr);
    if (resolved) continue;
    std::string item(s.class_name);
    item += "#";
    item += s.member_name;
    item += is_field ? ":" : "()";
    missing.push_back(std::move(item));
  }
  for (size_t i = 0; i < kFrameworkDynamicCount; i++) {
    if (!g_fw_dynamic_resolved[i]) {
      std::string item(kFrameworkDynamicSeeds[i].class_name);
      item += "#";
      item += kFrameworkDynamicSeeds[i].method_name;
      missing.push_back(std::move(item));
    }
  }
  // Log in small batches so logcat line limits never truncate the list.
  const size_t kBatch = 8;
  for (size_t base = 0; base < missing.size(); base += kBatch) {
    std::string batch;
    const size_t end = std::min(base + kBatch, missing.size());
    for (size_t i = base; i < end; ++i) {
      if (!batch.empty()) batch += ", ";
      batch += missing[i];
    }
    venture::log::warn("xrdroid", "Framework cache unresolved [{}/{}]: {}", base + 1,
                       missing.size(), batch);
  }
}

}  // namespace

void framework_cache_init(JNIEnv* env) {
  if (!env)
    return;
  std::lock_guard lock(g_fw_mutex);
  if (g_fw_complete.load(std::memory_order_relaxed))
    return;
  g_fw_initializing.store(true, std::memory_order_release);
  struct Reset {
    ~Reset() { g_fw_initializing.store(false, std::memory_order_release); }
  } reset;

  size_t classes_ok = 0;
  size_t stubs_ok = 0;
  size_t members_ok = 0;
  size_t dynamic_ok = 0;

  // 1) FUN_001816dc: resolve every framework class up front.
  for (size_t i = 0; i < kFrameworkClassCount; i++)
    if (g_fw_classes[i] || framework_find_class(env, kFrameworkClassNames[i]))
      ++classes_ok;

  for (size_t i = 0; i < kFrameworkDynamicStubCount; i++) {
    char stub[192];
    size_t out = 0;
    for (const char* p = kFrameworkDynamicStubs[i];
         *p && out + 8 < sizeof(stub); ++p)
      stub[out++] = (*p == '.') ? '/' : *p;
    if (out + 6 >= sizeof(stub))
      continue;
    memcpy(stub + out, "$Stub", 6);
    size_t slot = kFrameworkExtraClassCount;
    size_t free_slot = kFrameworkExtraClassCount;
    for (size_t k = 0; k < kFrameworkExtraClassCount; k++) {
      if (!g_fw_extra_classes[k]) {
        if (free_slot == kFrameworkExtraClassCount)
          free_slot = k;
        continue;
      }
      if (g_fw_extra_names[k] && strcmp(g_fw_extra_names[k], stub) == 0) {
        slot = k;
        break;
      }
    }
    if (slot == kFrameworkExtraClassCount) {
      if (free_slot == kFrameworkExtraClassCount)
        continue;
      jclass local = env->FindClass(stub);
      if (!local) {
        env->ExceptionClear();
        continue;
      }
      jclass global = static_cast<jclass>(env->NewGlobalRef(local));
      env->DeleteLocalRef(local);
      if (!global) {
        env->ExceptionClear();
        continue;
      }
      snprintf(g_fw_extra_storage[free_slot], sizeof(g_fw_extra_storage[free_slot]),
               "%s", stub);
      g_fw_extra_names[free_slot] = g_fw_extra_storage[free_slot];
      g_fw_extra_classes[free_slot] = global;
      slot = free_slot;
    }
    if (slot < kFrameworkExtraClassCount)
      ++stubs_ok;
  }

  // 2) FUN_00182460: resolve fields and methods.
  for (size_t i = 0; i < kFrameworkMemberCount; i++) {
    const auto& s = kFrameworkMemberSeeds[i];
    void* resolved = nullptr;
    if (s.kind == kFwField || s.kind == kFwStaticField) {
      if (!g_fw_members[i].field)
        g_fw_members[i].field =
            framework_get_field(env, s.class_name, s.member_name,
                                s.signature, s.kind == kFwStaticField);
      if (!g_fw_members[i].field && s.fallback_name)
        g_fw_members[i].field =
            framework_get_field(env, s.class_name, s.fallback_name,
                                s.fallback_signature ? s.fallback_signature
                                                     : s.signature,
                                s.kind == kFwStaticField);
      resolved = g_fw_members[i].field;
    } else {
      if (!g_fw_members[i].method)
        g_fw_members[i].method =
            framework_get_method(env, s.class_name, s.member_name,
                                 s.signature, s.kind == kFwStaticMethod, true);
      if (s.fallback_signature && !g_fw_members[i].fallback_method)
        g_fw_members[i].fallback_method =
            framework_get_method(env, s.class_name, s.member_name,
                                 s.fallback_signature,
                                 s.kind == kFwStaticMethod, true);
      resolved = g_fw_members[i].method
                     ? g_fw_members[i].method
                     : g_fw_members[i].fallback_method;
    }
    if (resolved)
      ++members_ok;
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }

  // 3) FUN_00189aac reflection based lookups.
  for (size_t i = 0; i < kFrameworkDynamicCount; i++) {
    const auto& d = kFrameworkDynamicSeeds[i];
    if (!g_fw_dynamic_resolved[i] && d.method_name && d.method_name[0]) {
      g_fw_dynamic_resolved[i] = resolve_dynamic_method_ex(
          env, d.class_name, d.method_name, &g_fw_dynamic_methods[i],
          &g_fw_dynamic_static[i], g_fw_dynamic_descriptors[i],
          sizeof(g_fw_dynamic_descriptors[i]));
    }
    if (g_fw_dynamic_resolved[i])
      ++dynamic_ok;
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }

  // 4) NC_STUB_SVC_ARGS uses cached java.lang.Integer.valueOf(int).
  if (!g_svc_args_class) {
    jclass local = env->FindClass("java/lang/Integer");
    if (local) {
      g_svc_args_class = static_cast<jclass>(env->NewGlobalRef(local));
      env->DeleteLocalRef(local);
      if (g_svc_args_class)
        g_svc_args_method = env->GetStaticMethodID(
            g_svc_args_class, "valueOf", "(I)Ljava/lang/Integer;");
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }

  const bool complete = classes_ok == kFrameworkClassCount &&
                        stubs_ok == kFrameworkDynamicStubCount &&
                        members_ok == kFrameworkMemberCount &&
                        dynamic_ok == kFrameworkDynamicCount;
  if (!complete)
    log_missing_framework_entries();
  snprintf(g_fw_status, sizeof(g_fw_status),
           "%s classes=%zu/%zu stubs=%zu/%zu members=%zu/%zu dynamic=%zu/%zu",
           complete ? "ok" : "partial", classes_ok, kFrameworkClassCount,
           stubs_ok, kFrameworkDynamicStubCount, members_ok,
           kFrameworkMemberCount, dynamic_ok, kFrameworkDynamicCount);
  g_fw_complete.store(complete, std::memory_order_release);
  g_fw_ready.store(true, std::memory_order_release);
}

const char* framework_cache_status() {
  return g_fw_status[0] ? g_fw_status : "not_initialized";
}

unsigned long long framework_cache_lookup_count() {
  return g_fw_lookup_calls.load(std::memory_order_relaxed);
}

}  // namespace desk
