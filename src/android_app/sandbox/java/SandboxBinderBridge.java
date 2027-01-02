// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.os.IBinder;
import android.os.IInterface;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.HashMap;
import java.util.Map;

/**
 * Installs genuine native libbinder_ndk AIBinder proxies (*$Stub$Proxy, ZERO
 * java.lang.reflect.Proxy) into ServiceManager.sCache and Android framework
 * singletons, dynamically registering TRANSACTION_* codes and parameter
 * signatures for Android 10-16.
 */
final class SandboxBinderBridge {
    private static final String TAG = "XRdroid";
    private static final String[][] SERVICES = {
        {"package", "android.content.pm.IPackageManager"},
        {"permissionmgr", "android.permission.IPermissionManager"},
        {"activity", "android.app.IActivityManager"},
        {"activity_task", "android.app.IActivityTaskManager"},
        {"activity_client", "android.app.IActivityClientController"},
        {"window_session", "android.view.IWindowSession"},
        {"window", "android.view.IWindowManager"},
        {"appops", "com.android.internal.app.IAppOpsService"},
        {"audio", "android.media.IAudioService"},
        {"connectivity", "android.net.IConnectivityManager"},
        {"wifi", "android.net.wifi.IWifiManager"},
        {"notification", "android.app.INotificationManager"},
        {"power", "android.os.IPowerManager"},
        {"display", "android.hardware.display.IDisplayManager"},
        {"input_method", "com.android.internal.view.IInputMethodManager"},
        {"locale", "android.app.ILocaleManager"},
        {"game", "android.app.IGameManagerService"},
        {"grammatical_inflection", "android.app.IGrammaticalInflectionManager"},
        {"mount", "android.os.storage.IStorageManager"},
        {"content", "android.content.IContentService"},
        {"clipboard", "android.content.IClipboard"},
        {"user", "android.os.IUserManager"},
        {"graphicsstats", "android.view.IGraphicsStats"},
        {"location", "android.location.ILocationManager"},
        {"alarm", "android.app.IAlarmManager"},
        {"jobscheduler", "android.app.job.IJobScheduler"},
        {"media_session", "android.media.session.ISessionManager"},
        {"media_router", "android.media.IMediaRouterService"},
        {"autofill", "android.view.autofill.IAutoFillManager"},
        {"voiceinteraction", "com.android.internal.app.IVoiceInteractionManagerService"},
        {"uri_grants", "android.app.IUriGrantsManager"},
        {"restrictions", "android.content.IRestrictionsManager"},
        {"account", "android.accounts.IAccountManager"},
    };

    private static final Map<String, IBinder> sWrapped = new HashMap<>();
    private static boolean sInstalled;

    private SandboxBinderBridge() {}

    static native void nativeInit(String guestPkg, String hostPkg);
    static native void nativeSetHostToken(IBinder hostToken);
    static native void nativeRegisterTxSig(String iface, int code, String sig);
    static native void nativeInstallHooks();
    static native IBinder nativeWrapService(String svcName, String ifaceDesc,
                                            IBinder realBinder, boolean isProvider);
    static native IBinder nativeNewVirtualToken();

    static synchronized void updateHostToken(IBinder hostToken) {
        if (sInstalled && hostToken != null) {
            nativeSetHostToken(hostToken);
        }
    }

    static synchronized void install(Context host, String guestPkg, String hostPkg, IBinder hostToken) {
        VrmooGateStub.installHost(host);
        if (sInstalled) {
            if (hostToken != null) nativeSetHostToken(hostToken);
            return;
        }
        nativeInit(guestPkg, hostPkg);
        if (hostToken != null) nativeSetHostToken(hostToken);
        int sigCount = 0;
        for (String[] entry : SERVICES) {
            sigCount += registerInterfaceSignatures(entry[1]);
        }
        sigCount += registerInterfaceSignatures("android.content.pm.IPackageInstaller");
        Log.i(TAG, "SandboxBinderBridge registered " + sigCount + " rewritable tx signatures");
        nativeInstallHooks();

        for (String[] entry : SERVICES) {
            String svc = entry[0];
            String iface = entry[1];
            if ("window_session".equals(svc) || "activity_client".equals(svc)) continue;
            wrapServiceManagerEntry(svc, iface);
        }

        patchPackageManagerSingleton(host);
        patchPermissionManagerSingleton(host);
        patchSingletonField("android.app.ActivityManager", "IActivityManagerSingleton",
                "android.app.IActivityManager$Stub", "activity", "android.app.IActivityManager");
        patchSingletonField("android.app.ActivityTaskManager", "IActivityTaskManagerSingleton",
                "android.app.IActivityTaskManager$Stub", "activity_task", "android.app.IActivityTaskManager");
        patchActivityClientSingleton();
        patchWindowSessionSingleton();
        patchAppOpsSingleton(host);
        patchStorageManagerSingleton(host);
        patchDisplayManagerSingleton();
        sInstalled = true;
        Log.i(TAG, "SandboxBinderBridge installed " + sWrapped.size() + " native AIBinder proxies");
    }

    // Invoked from native sandbox_activity.c post-hook for IActivityManager.getContentProvider*.
    static IBinder wrapProviderBinder(IBinder realBinder, String authority) {
        if (realBinder == null) return null;
        try {
            IBinder proxy = nativeWrapService(authority != null ? authority : "provider",
                    "android.content.IContentProvider", realBinder, true);
            return proxy != null ? proxy : realBinder;
        } catch (Throwable t) {
            return realBinder;
        }
    }

    // Invoked from native hooks (e.g. IPackageManager.getPackageInstaller).
    static IBinder wrapServiceBinder(String svcName, String ifaceDesc, IBinder realBinder) {
        if (realBinder == null || ifaceDesc == null) return null;
        try {
            IBinder proxy = nativeWrapService(svcName != null ? svcName : ifaceDesc,
                    ifaceDesc, realBinder, false);
            return proxy != null ? proxy : realBinder;
        } catch (Throwable t) {
            return realBinder;
        }
    }

    private static String typeDescriptor(Class<?> type) {
        if (type == void.class) return "V";
        if (type == boolean.class) return "Z";
        if (type == byte.class) return "B";
        if (type == char.class) return "C";
        if (type == short.class) return "S";
        if (type == int.class) return "I";
        if (type == long.class) return "J";
        if (type == float.class) return "F";
        if (type == double.class) return "D";
        if (type.isArray()) return "[" + typeDescriptor(type.getComponentType());
        return "L" + type.getName().replace('.', '/') + ";";
    }

    private static String paramTypeDescriptor(Class<?> type) {
        if (type != void.class && !type.isPrimitive() && !type.isArray()
                && IInterface.class.isAssignableFrom(type)) {
            return "Landroid/os/IBinder;";
        }
        return typeDescriptor(type);
    }

    private static String methodSig(Method m) {
        StringBuilder sb = new StringBuilder();
        sb.append('(');
        for (Class<?> p : m.getParameterTypes()) {
            sb.append(paramTypeDescriptor(p));
        }
        sb.append(')');
        sb.append(typeDescriptor(m.getReturnType()));
        return sb.toString();
    }

    private static int registerInterfaceSignatures(String ifaceName) {
        int added = 0;
        try {
            Class<?> iface = Class.forName(ifaceName);
            Class<?> stub = Class.forName(ifaceName + "$Stub");
            Map<String, String> methodSigs = new HashMap<>();
            for (Method m : iface.getDeclaredMethods()) {
                if (!methodSigs.containsKey(m.getName())) {
                    methodSigs.put(m.getName(), methodSig(m));
                }
            }
            for (Field f : stub.getDeclaredFields()) {
                if (!Modifier.isStatic(f.getModifiers()) || f.getType() != int.class) continue;
                String name = f.getName();
                if (!name.startsWith("TRANSACTION_")) continue;
                f.setAccessible(true);
                int code = f.getInt(null);
                if (code <= 0) continue;
                String mName = name.substring("TRANSACTION_".length());
                String sig = methodSigs.get(mName);
                if (sig != null) {
                    int end = sig.indexOf(')');
                    String params = end > 0 ? sig.substring(0, end) : sig;
                    if (params.contains("Ljava/lang/String;")
                            || params.contains("AttributionSource")
                            || params.contains("Landroid/os/IBinder;")) {
                        nativeRegisterTxSig(ifaceName, code, sig);
                        ++added;
                    }
                }
            }
        } catch (Throwable ignored) {
        }
        return added;
    }

    @SuppressWarnings("unchecked")
    private static IBinder getSystemServiceBinder(String svc) {
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            Object b = sm.getMethod("getService", String.class).invoke(null, svc);
            return b instanceof IBinder ? (IBinder) b : null;
        } catch (Throwable t) {
            return null;
        }
    }

    @SuppressWarnings("unchecked")
    private static void putServiceCache(String svc, IBinder proxy) {
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            Field cacheField = sm.getDeclaredField("sCache");
            cacheField.setAccessible(true);
            Map<String, IBinder> cache = (Map<String, IBinder>) cacheField.get(null);
            if (cache != null) cache.put(svc, proxy);
        } catch (Throwable ignored) {
        }
    }

    private static IBinder wrapServiceManagerEntry(String svc, String iface) {
        IBinder existing = sWrapped.get(svc);
        if (existing != null) return existing;
        IBinder real = getSystemServiceBinder(svc);
        if (real == null) return null;
        IBinder proxy = nativeWrapService(svc, iface, real, false);
        if (proxy == null) return null;
        putServiceCache(svc, proxy);
        sWrapped.put(svc, proxy);
        return proxy;
    }

    static Object asInterface(String stubClassName, IBinder binder) {
        try {
            Class<?> stub = Class.forName(stubClassName);
            Method m = stub.getMethod("asInterface", IBinder.class);
            Object iface = m.invoke(null, binder);
            if (iface == null || java.lang.reflect.Proxy.isProxyClass(iface.getClass())) return null;
            return iface;
        } catch (Throwable t) {
            return null;
        }
    }

    private static void patchPackageManagerSingleton(Context host) {
        IBinder proxy = sWrapped.get("package");
        if (proxy == null) return;
        Object stubProxy = asInterface("android.content.pm.IPackageManager$Stub", proxy);
        if (stubProxy == null) return;
        try {
            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Field sPm = atCls.getDeclaredField("sPackageManager");
            sPm.setAccessible(true);
            sPm.set(null, stubProxy);
            Object pm = host.getPackageManager();
            Field mPm = findField(pm.getClass(), "mPM");
            if (mPm != null) mPm.set(pm, stubProxy);
            Log.i(TAG, "IPackageManager proxy installed: " + stubProxy.getClass().getName());
        } catch (Throwable t) {
            Log.w(TAG, "patchPackageManagerSingleton failed: " + t.getMessage());
        }
    }

    private static void patchPermissionManagerSingleton(Context host) {
        IBinder proxy = sWrapped.get("permissionmgr");
        if (proxy == null) return;
        Object stubProxy = asInterface("android.permission.IPermissionManager$Stub", proxy);
        if (stubProxy == null) return;
        try {
            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Field sPerm = findField(atCls, "sPermissionManager");
            if (sPerm != null) sPerm.set(null, stubProxy);
            Object permMgr = host.getSystemService("permission");
            if (permMgr != null) {
                Field mPerm = findField(permMgr.getClass(), "mPermissionManager");
                if (mPerm != null) mPerm.set(permMgr, stubProxy);
            }
            Log.i(TAG, "IPermissionManager proxy installed: " + stubProxy.getClass().getName());
        } catch (Throwable t) {
            Log.w(TAG, "patchPermissionManagerSingleton failed: " + t.getMessage());
        }
    }

    private static void patchSingletonField(String ownerCls, String fieldName, String stubCls,
                                            String svc, String iface) {
        try {
            Class<?> cls = Class.forName(ownerCls);
            Field f = cls.getDeclaredField(fieldName);
            f.setAccessible(true);
            Object singleton = f.get(null);
            if (singleton == null) return;
            Field instField = findField(singleton.getClass(), "mInstance");
            if (instField == null) return;
            IBinder proxy = sWrapped.get(svc);
            if (proxy == null) {
                Object current = instField.get(singleton);
                if (current instanceof IInterface) {
                    IBinder real = ((IInterface) current).asBinder();
                    proxy = nativeWrapService(svc, iface, real, false);
                    if (proxy != null) sWrapped.put(svc, proxy);
                }
            }
            if (proxy == null) return;
            Object stubProxy = asInterface(stubCls, proxy);
            if (stubProxy != null) {
                instField.set(singleton, stubProxy);
                Log.i(TAG, iface + " proxy installed: " + stubProxy.getClass().getName());
            }
        } catch (Throwable t) {
            Log.w(TAG, "patchSingletonField " + ownerCls + " failed: " + t.getMessage());
        }
    }

    private static void patchActivityClientSingleton() {
        try {
            Class<?> acCls = Class.forName("android.app.ActivityClient");
            Field f = acCls.getDeclaredField("INTERFACE_SINGLETON");
            f.setAccessible(true);
            Object singleton = f.get(null);
            if (singleton == null) return;
            Method getM = findMethod(singleton.getClass(), "get", 0);
            Object current = getM != null ? getM.invoke(singleton) : null;
            if (!(current instanceof IInterface)) return;
            IBinder real = ((IInterface) current).asBinder();
            IBinder proxy = nativeWrapService("activity_client",
                    "android.app.IActivityClientController", real, false);
            if (proxy == null) return;
            Object stubProxy = asInterface("android.app.IActivityClientController$Stub", proxy);
            if (stubProxy == null) return;
            Field instField = findField(singleton.getClass(), "mInstance");
            if (instField != null) instField.set(singleton, stubProxy);
            Field known = findField(singleton.getClass(), "mKnownInstance");
            if (known != null) known.set(singleton, stubProxy);
            sWrapped.put("activity_client", proxy);
            Log.i(TAG, "IActivityClientController proxy installed: " + stubProxy.getClass().getName());
        } catch (Throwable t) {
            Log.w(TAG, "patchActivityClientSingleton unavailable: " + t.getMessage());
        }
    }

    private static void patchWindowSessionSingleton() {
        try {
            Class<?> wmg = Class.forName("android.view.WindowManagerGlobal");
            Method getWs = wmg.getMethod("getWindowSession");
            Object ws = getWs.invoke(null);
            if (!(ws instanceof IInterface)) return;
            IBinder real = ((IInterface) ws).asBinder();
            IBinder proxy = nativeWrapService("window_session",
                    "android.view.IWindowSession", real, false);
            if (proxy == null) return;
            Object stubProxy = asInterface("android.view.IWindowSession$Stub", proxy);
            if (stubProxy == null) return;
            Field wsField = wmg.getDeclaredField("sWindowSession");
            wsField.setAccessible(true);
            wsField.set(null, stubProxy);
            sWrapped.put("window_session", proxy);
            Log.i(TAG, "IWindowSession proxy installed: " + stubProxy.getClass().getName());
        } catch (Throwable t) {
            Log.w(TAG, "patchWindowSessionSingleton failed: " + t.getMessage());
        }
    }

    private static void patchAppOpsSingleton(Context host) {
        IBinder proxy = sWrapped.get("appops");
        if (proxy == null) return;
        Object stubProxy = asInterface("com.android.internal.app.IAppOpsService$Stub", proxy);
        if (stubProxy == null) return;
        try {
            Object appOps = host.getSystemService(Context.APP_OPS_SERVICE);
            if (appOps == null) return;
            Field serviceField = findField(appOps.getClass(), "mService");
            if (serviceField != null) serviceField.set(appOps, stubProxy);
            Log.i(TAG, "IAppOpsService proxy installed: " + stubProxy.getClass().getName());
        } catch (Throwable t) {
            Log.w(TAG, "patchAppOpsSingleton failed: " + t.getMessage());
        }
    }

    private static void patchStorageManagerSingleton(Context host) {
        IBinder proxy = sWrapped.get("mount");
        if (proxy == null) return;
        Object stubProxy = asInterface("android.os.storage.IStorageManager$Stub", proxy);
        if (stubProxy == null) return;
        try {
            Class<?> smCls = Class.forName("android.os.storage.StorageManager");
            Field staticF = findField(smCls, "sStorageManager");
            if (staticF != null) staticF.set(null, stubProxy);
            Object sm = host.getSystemService(Context.STORAGE_SERVICE);
            if (sm != null) {
                Field instF = findField(sm.getClass(), "mStorageManager");
                if (instF != null) instF.set(sm, stubProxy);
            }
            Log.i(TAG, "IStorageManager proxy installed: " + stubProxy.getClass().getName());
        } catch (Throwable t) {
            Log.w(TAG, "patchStorageManagerSingleton failed: " + t.getMessage());
        }
    }

    private static void patchDisplayManagerSingleton() {
        IBinder proxy = sWrapped.get("display");
        if (proxy == null) return;
        Object stubProxy = asInterface("android.hardware.display.IDisplayManager$Stub", proxy);
        if (stubProxy == null) return;
        try {
            Class<?> dmgCls = Class.forName("android.hardware.display.DisplayManagerGlobal");
            Object instance = null;
            Method getInst = findMethod(dmgCls, "getInstance", 0);
            if (getInst != null) instance = getInst.invoke(null);
            if (instance == null) {
                Field sInst = findField(dmgCls, "sInstance");
                if (sInst != null) instance = sInst.get(null);
            }
            if (instance == null) return;
            Field mDm = findField(dmgCls, "mDm");
            if (mDm != null) {
                mDm.set(instance, stubProxy);
                Log.i(TAG, "IDisplayManager proxy installed: " + stubProxy.getClass().getName());
            }
        } catch (Throwable t) {
            Log.w(TAG, "patchDisplayManagerSingleton failed: " + t.getMessage());
        }
    }

    private static Field findField(Class<?> cls, String name) {
        for (Class<?> c = cls; c != null; c = c.getSuperclass()) {
            try {
                Field f = c.getDeclaredField(name);
                f.setAccessible(true);
                return f;
            } catch (NoSuchFieldException ignored) {
            }
        }
        return null;
    }

    private static Method findMethod(Class<?> cls, String name, int arity) {
        for (Class<?> c = cls; c != null; c = c.getSuperclass()) {
            for (Method m : c.getDeclaredMethods()) {
                if (name.equals(m.getName()) && m.getParameterCount() == arity) {
                    m.setAccessible(true);
                    return m;
                }
            }
        }
        return null;
    }
}
