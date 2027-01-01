// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.InstallSourceInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.pm.ResolveInfo;
import android.content.pm.ServiceInfo;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Process;
import android.util.Log;
import java.io.File;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Cached guest PackageInfo store queried by sandbox_pm.c over native AIBinder
 * and by SandboxRuntime when building ActivityThread$AppBindData.
 */
final class SandboxPackageStore {
    private static final String TAG = "XRdroid";
    private static final String INSTALLER = "com.oculus.ocms";
    private static volatile PackageInfo sPackageInfo;
    private static volatile ManifestXml.ParsedManifest sParsedManifest;
    private static volatile String sGuestPkg;
    private static volatile String sPrimaryActivity;
    private static volatile boolean sNativeActivity;
    private static volatile String sNativeLibName;
    private static final Map<String, Integer> sComponentStates = new HashMap<>();
    private static final Map<String, Object> sPublishedProviders = new HashMap<>();
    private static final List<LocalObserver> sLocalObservers = new ArrayList<>();

    private static final class LocalObserver {
        final Uri uri;
        final boolean descendants;
        final IBinder binder;

        LocalObserver(Uri uri, boolean descendants, IBinder binder) {
            this.uri = uri;
            this.descendants = descendants;
            this.binder = binder;
        }
    }

    private SandboxPackageStore() {}

    @SuppressWarnings("deprecation")
    static synchronized PackageInfo load(Context host, File buildDir, File guestApk) {
        int flags = PackageManager.GET_META_DATA | PackageManager.GET_ACTIVITIES
                | PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
                | PackageManager.GET_PROVIDERS | PackageManager.GET_PERMISSIONS
                | PackageManager.GET_CONFIGURATIONS | PackageManager.GET_SIGNING_CERTIFICATES;
        PackageManager pm = host.getPackageManager();
        PackageInfo info = pm.getPackageArchiveInfo(guestApk.getPath(), flags);
        if (info == null || info.packageName == null || info.applicationInfo == null) {
            throw new IllegalStateException("Cannot parse guest APK: " + guestApk);
        }
        String pkg = info.packageName;
        if (info.signatures == null && info.signingInfo != null) {
            info.signatures = info.signingInfo.getApkContentsSigners();
        }
        ApplicationInfo ai = info.applicationInfo;
        String apkPath = guestApk.getPath();
        String dataDir = "/data/user/0/" + pkg;
        String deDataDir = "/data/user_de/0/" + pkg;
        ai.packageName = pkg;
        ai.processName = pkg;
        ai.sourceDir = apkPath;
        ai.publicSourceDir = apkPath;
        ai.nativeLibraryDir = buildDir.getPath();
        ai.dataDir = dataDir;
        ai.deviceProtectedDataDir = deDataDir;
        try {
            java.lang.reflect.Field f = ApplicationInfo.class.getDeclaredField("credentialProtectedDataDir");
            f.setAccessible(true);
            f.set(ai, dataDir);
        } catch (Throwable ignored) {
        }
        ai.uid = Process.myUid();
        ai.flags |= ApplicationInfo.FLAG_HAS_CODE;

        // Expose Venture's APK assets (e.g. openxr/1/api_layers/implicit.d/venture_quest_layer.json)
        // at lowest priority inside the guest's AssetManager while guest assets always win.
        String hostApk = host.getApplicationInfo().sourceDir;
        if (hostApk != null && !hostApk.isEmpty()) {
            String[] existing = ai.sharedLibraryFiles;
            boolean present = false;
            if (existing != null) {
                for (String s : existing) {
                    if (hostApk.equals(s)) {
                        present = true;
                        break;
                    }
                }
            }
            if (!present) {
                int len = existing != null ? existing.length : 0;
                String[] merged = new String[len + 1];
                if (len > 0) System.arraycopy(existing, 0, merged, 0, len);
                merged[len] = hostApk;
                ai.sharedLibraryFiles = merged;
            }
        }

        ActivityInfo entry = null;
        try {
            entry = GuestArchive.launcher(pm, guestApk);
        } catch (Throwable t) {
            Log.w(TAG, "GuestArchive.launcher fallback: " + t.getMessage());
        }
        if (entry != null) {
            sPrimaryActivity = entry.name;
            sNativeActivity = "android.app.NativeActivity".equals(entry.name);
            if (sNativeActivity && entry.metaData != null) {
                sNativeLibName = entry.metaData.getString("android.app.lib_name");
            }
        } else if (info.activities != null && info.activities.length > 0 && info.activities[0] != null) {
            sPrimaryActivity = info.activities[0].name;
            sNativeActivity = "android.app.NativeActivity".equals(sPrimaryActivity);
        }

        if (info.activities != null) {
            for (ActivityInfo a : info.activities) {
                if (a == null) continue;
                a.applicationInfo = ai;
                a.packageName = pkg;
                if (a.processName == null || a.processName.isEmpty()) a.processName = pkg;
                if (a.name != null && a.name.equals(sPrimaryActivity)) {
                    Bundle md = a.metaData != null ? new Bundle(a.metaData) : new Bundle();
                    md.putString("pvr.app.type", "vr");
                    a.metaData = md;
                }
            }
        }
        if (info.providers != null) {
            for (ProviderInfo p : info.providers) {
                if (p == null) continue;
                p.applicationInfo = ai;
                p.packageName = pkg;
                if (p.processName == null || p.processName.isEmpty()) p.processName = pkg;
            }
        }
        if (info.services != null) {
            for (ServiceInfo s : info.services) {
                if (s == null) continue;
                s.applicationInfo = ai;
                s.packageName = pkg;
                if (s.processName == null || s.processName.isEmpty()) s.processName = pkg;
            }
        }
        if (info.receivers != null) {
            for (ActivityInfo r : info.receivers) {
                if (r == null) continue;
                r.applicationInfo = ai;
                r.packageName = pkg;
                if (r.processName == null || r.processName.isEmpty()) r.processName = pkg;
            }
        }
        sGuestPkg = pkg;
        sPackageInfo = info;
        try {
            sParsedManifest = ManifestXml.parseApk(guestApk);
        } catch (Throwable t) {
            sParsedManifest = null;
            Log.w(TAG, "ManifestXml.parseApk cache skipped: " + t.getMessage());
        }
        return info;
    }

    static synchronized void installForTest(PackageInfo info, String primaryActivity) {
        sPackageInfo = info;
        sGuestPkg = info != null ? info.packageName : null;
        sPrimaryActivity = primaryActivity;
    }

    static String guestPackage() { return sGuestPkg; }
    static String primaryActivity() { return sPrimaryActivity; }
    static boolean isNativeActivity() { return sNativeActivity; }
    static String nativeLibName() { return sNativeLibName; }

    // Called from native sandbox_pm.c.
    static PackageInfo getPackageInfo(long flags) {
        return sPackageInfo;
    }

    static ApplicationInfo getApplicationInfo(long flags) {
        PackageInfo pi = sPackageInfo;
        return pi != null ? pi.applicationInfo : null;
    }

    private static String normalizeClassName(String clsName) {
        if (clsName == null) return null;
        if (clsName.startsWith(".") && sGuestPkg != null) return sGuestPkg + clsName;
        return clsName;
    }

    static ActivityInfo findActivityInfo(String clsName) {
        PackageInfo pi = sPackageInfo;
        String target = normalizeClassName(clsName);
        if (pi == null || pi.activities == null || target == null) return null;
        for (ActivityInfo info : pi.activities) {
            if (info != null && target.equals(info.name)) return info;
        }
        return null;
    }

    static ProviderInfo findProviderInfo(String clsName) {
        PackageInfo pi = sPackageInfo;
        String target = normalizeClassName(clsName);
        if (pi == null || pi.providers == null || target == null) return null;
        for (ProviderInfo info : pi.providers) {
            if (info != null && target.equals(info.name)) return info;
        }
        return null;
    }

    static ServiceInfo findServiceInfo(String clsName) {
        PackageInfo pi = sPackageInfo;
        String target = normalizeClassName(clsName);
        if (pi == null || pi.services == null || target == null) return null;
        for (ServiceInfo info : pi.services) {
            if (info != null && target.equals(info.name)) return info;
        }
        return null;
    }

    static ActivityInfo findReceiverInfo(String clsName) {
        PackageInfo pi = sPackageInfo;
        String target = normalizeClassName(clsName);
        if (pi == null || pi.receivers == null || target == null) return null;
        for (ActivityInfo info : pi.receivers) {
            if (info != null && target.equals(info.name)) return info;
        }
        return null;
    }

    static ProviderInfo findProviderByAuthority(String authority) {
        PackageInfo pi = sPackageInfo;
        if (pi == null || pi.providers == null || authority == null || authority.isEmpty()) return null;
        for (ProviderInfo p : pi.providers) {
            if (p == null || p.authority == null) continue;
            for (String part : p.authority.split(";")) {
                if (authority.equals(part)) return p;
            }
        }
        return null;
    }

    private static boolean hasComponent(String target) {
        return findActivityInfo(target) != null
                || findServiceInfo(target) != null
                || findReceiverInfo(target) != null
                || findProviderInfo(target) != null;
    }

    static synchronized boolean setComponentEnabledSetting(String clsName, int newState) {
        String target = normalizeClassName(clsName);
        if (target == null || !hasComponent(target)) return false;
        sComponentStates.put(target, Integer.valueOf(newState));
        return true;
    }

    static synchronized int getComponentEnabledSetting(String clsName) {
        String target = normalizeClassName(clsName);
        if (target == null || !hasComponent(target)) return -1;
        Integer state = sComponentStates.get(target);
        return state != null ? state.intValue() : PackageManager.COMPONENT_ENABLED_STATE_DEFAULT;
    }

    private static Object toParceledListSlice(List<ResolveInfo> list) {
        try {
            Class<?> pls = Class.forName("android.content.pm.ParceledListSlice");
            return pls.getConstructor(List.class).newInstance(list);
        } catch (Throwable t) {
            return null;
        }
    }

    private static List<ResolveInfo> matchComponentIntent(Intent intent, boolean isService) {
        PackageInfo pi = sPackageInfo;
        List<ResolveInfo> out = new ArrayList<>();
        if (pi == null || intent == null) return out;
        ComponentName cn = intent.getComponent();
        if (cn != null) {
            if (!pi.packageName.equals(cn.getPackageName())) return out;
            ResolveInfo ri = new ResolveInfo();
            if (isService) {
                ServiceInfo si = findServiceInfo(cn.getClassName());
                if (si == null) return out;
                ri.serviceInfo = si;
            } else {
                ActivityInfo ai = findReceiverInfo(cn.getClassName());
                if (ai == null) return out;
                ri.activityInfo = ai;
            }
            ri.resolvePackageName = pi.packageName;
            ri.match = 0x100000;
            out.add(ri);
            return out;
        }
        String action = intent.getAction();
        String pkg = intent.getPackage();
        if (action == null || (pkg != null && !pi.packageName.equals(pkg))) return out;
        ManifestXml.ParsedManifest parsed = sParsedManifest;
        if (parsed == null) return out;
        List<ManifestXml.ComponentEntry> entries = isService ? parsed.services : parsed.receivers;
        for (ManifestXml.ComponentEntry ce : entries) {
            if (ce == null || ce.name == null || !ce.allActions.contains(action)) continue;
            ResolveInfo ri = new ResolveInfo();
            if (isService) {
                ServiceInfo si = findServiceInfo(ce.name);
                if (si == null) continue;
                ri.serviceInfo = si;
            } else {
                ActivityInfo ai = findReceiverInfo(ce.name);
                if (ai == null) continue;
                ri.activityInfo = ai;
            }
            ri.resolvePackageName = pi.packageName;
            ri.match = 0x100000;
            out.add(ri);
        }
        return out;
    }

    static ResolveInfo resolveService(Intent intent) {
        List<ResolveInfo> matches = matchComponentIntent(intent, true);
        return matches.isEmpty() ? null : matches.get(0);
    }

    static Object queryIntentServices(Intent intent) {
        List<ResolveInfo> matches = matchComponentIntent(intent, true);
        return matches.isEmpty() ? null : toParceledListSlice(matches);
    }

    static Object queryIntentReceivers(Intent intent) {
        List<ResolveInfo> matches = matchComponentIntent(intent, false);
        return matches.isEmpty() ? null : toParceledListSlice(matches);
    }

    static Application currentGuestApplication() {
        try {
            Object app = Class.forName("android.app.ActivityThread")
                    .getMethod("currentApplication").invoke(null);
            return app instanceof Application ? (Application) app : null;
        } catch (Throwable t) {
            return null;
        }
    }

    private static void postReceiverOnMain(final Context app, final String clsName, final Intent copy) {
        if (getComponentEnabledSetting(clsName) == PackageManager.COMPONENT_ENABLED_STATE_DISABLED) {
            return;
        }
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                try {
                    ClassLoader cl = app.getClassLoader();
                    copy.setExtrasClassLoader(cl);
                    Object obj = cl.loadClass(clsName).getDeclaredConstructor().newInstance();
                    if (obj instanceof BroadcastReceiver) {
                        ((BroadcastReceiver) obj).onReceive(app, copy);
                    }
                } catch (Throwable t) {
                    Log.w(TAG, "Static receiver dispatch failed for " + clsName + ": " + t.getMessage());
                }
            }
        });
    }

    // Returns true when an explicit static guest receiver handled the broadcast
    // locally (caller should return BROADCAST_SUCCESS without calling AMS).
    // For implicit broadcasts, dispatches matching static receivers locally and
    // returns false so AMS still delivers to dynamically registered receivers.
    static boolean dispatchStaticBroadcast(Intent intent) {
        PackageInfo pi = sPackageInfo;
        if (pi == null || intent == null || sGuestPkg == null) return false;
        Application app = currentGuestApplication();
        if (app == null) return false;
        ComponentName cn = intent.getComponent();
        if (cn != null) {
            if (!sGuestPkg.equals(cn.getPackageName())) return false;
            ActivityInfo info = findReceiverInfo(cn.getClassName());
            if (info == null || info.name == null) return false;
            postReceiverOnMain(app, info.name, new Intent(intent));
            return true;
        }
        String pkg = intent.getPackage();
        String action = intent.getAction();
        if (action == null || (pkg != null && !sGuestPkg.equals(pkg))) return false;
        ManifestXml.ParsedManifest parsed = sParsedManifest;
        if (parsed == null) return false;
        for (ManifestXml.ComponentEntry ce : parsed.receivers) {
            if (ce == null || ce.name == null || !ce.allActions.contains(action)) continue;
            postReceiverOnMain(app, ce.name, new Intent(intent));
        }
        return false;
    }

    static synchronized void publishProviders(List<?> holders) {
        if (holders == null) return;
        for (Object holder : holders) {
            if (holder == null) continue;
            try {
                Field infoF = holder.getClass().getDeclaredField("info");
                infoF.setAccessible(true);
                Object infoObj = infoF.get(holder);
                if (!(infoObj instanceof ProviderInfo)) continue;
                ProviderInfo pi = (ProviderInfo) infoObj;
                if (pi.authority == null) continue;
                for (String auth : pi.authority.split(";")) {
                    if (!auth.isEmpty()) {
                        sPublishedProviders.put(auth, holder);
                        Log.i(TAG, "Published guest provider in-process: " + auth);
                    }
                }
            } catch (Throwable t) {
                Log.w(TAG, "publishProviders entry skipped: " + t.getMessage());
            }
        }
    }

    static synchronized Object getPublishedProvider(String authority) {
        if (authority == null || authority.isEmpty()) return null;
        return sPublishedProviders.get(authority);
    }

    static synchronized boolean registerLocalObserver(Uri uri, boolean descendants, IBinder binder) {
        if (uri == null || binder == null || findProviderByAuthority(uri.getAuthority()) == null) return false;
        sLocalObservers.add(new LocalObserver(uri, descendants, binder));
        return true;
    }

    static synchronized boolean unregisterLocalObserver(IBinder binder) {
        if (binder == null) return false;
        boolean removed = false;
        for (int i = sLocalObservers.size() - 1; i >= 0; --i) {
            if (sLocalObservers.get(i).binder == binder) {
                sLocalObservers.remove(i);
                removed = true;
            }
        }
        return removed;
    }

    static boolean notifyLocalObservers(Uri[] uris) {
        if (uris == null || uris.length == 0) return false;
        boolean anyGuest = false;
        for (Uri u : uris) {
            if (u == null) continue;
            if (findProviderByAuthority(u.getAuthority()) == null) return false;
            anyGuest = true;
        }
        if (!anyGuest) return false;
        List<LocalObserver> snapshot;
        synchronized (SandboxPackageStore.class) {
            snapshot = new ArrayList<>(sLocalObservers);
        }
        for (Uri u : uris) {
            if (u == null) continue;
            String us = u.toString();
            for (LocalObserver obs : snapshot) {
                String rs = obs.uri.toString();
                if (!us.equals(rs) && !(obs.descendants && us.startsWith(rs))) continue;
                dispatchObserverChange(obs.binder, u);
            }
        }
        return true;
    }

    private static void dispatchObserverChange(IBinder binder, Uri uri) {
        try {
            Class<?> stub = Class.forName("android.database.IContentObserver$Stub");
            Object obs = stub.getMethod("asInterface", IBinder.class).invoke(null, binder);
            if (obs == null) return;
            for (Method m : obs.getClass().getMethods()) {
                if (!"onChange".equals(m.getName())) continue;
                Class<?>[] pt = m.getParameterTypes();
                if (pt.length == 3 && pt[0] == boolean.class && pt[1] == Uri.class && pt[2] == int.class) {
                    m.invoke(obs, Boolean.FALSE, uri, Integer.valueOf(0));
                    return;
                }
            }
            for (Method m : obs.getClass().getMethods()) {
                if (!"onChangeEtc".equals(m.getName())) continue;
                Class<?>[] pt = m.getParameterTypes();
                if (pt.length == 5 && pt[0] == boolean.class && pt[1] == Uri[].class) {
                    m.invoke(obs, Boolean.FALSE, new Uri[]{uri}, Integer.valueOf(0), Integer.valueOf(0), Integer.valueOf(0));
                    return;
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "dispatchObserverChange failed: " + t.getMessage());
        }
    }

    static ResolveInfo resolveIntent(Intent intent) {
        PackageInfo pi = sPackageInfo;
        if (pi == null || intent == null) return null;
        ComponentName cn = intent.getComponent();
        ActivityInfo target = null;
        if (cn != null) {
            if (pi.packageName.equals(cn.getPackageName())) {
                target = findActivityInfo(cn.getClassName());
            }
        } else if (Intent.ACTION_MAIN.equals(intent.getAction())
                && (intent.getPackage() == null || pi.packageName.equals(intent.getPackage()))) {
            target = findActivityInfo(sPrimaryActivity);
        }
        if (target == null) return null;
        ResolveInfo ri = new ResolveInfo();
        ri.activityInfo = target;
        ri.resolvePackageName = pi.packageName;
        ri.match = 0x100000;
        return ri;
    }

    static Object queryIntentActivities(Intent intent) {
        ResolveInfo ri = resolveIntent(intent);
        if (ri == null) return null;
        List<ResolveInfo> list = new ArrayList<>(1);
        list.add(ri);
        return toParceledListSlice(list);
    }

    static android.os.Parcelable makeInstallSourceInfo() {
        try {
            Class<?> cls = Class.forName("android.content.pm.InstallSourceInfo");
            Class<?> sigCls = Class.forName("android.content.pm.SigningInfo");
            if (Build.VERSION.SDK_INT >= 34) {
                Constructor<?> c = cls.getDeclaredConstructor(
                        String.class, sigCls, String.class, String.class, String.class, int.class);
                c.setAccessible(true);
                return (android.os.Parcelable) c.newInstance(INSTALLER, null, null, INSTALLER, null, Integer.valueOf(2));
            }
            if (Build.VERSION.SDK_INT >= 33) {
                Constructor<?> c = cls.getDeclaredConstructor(
                        String.class, sigCls, String.class, String.class, int.class);
                c.setAccessible(true);
                return (android.os.Parcelable) c.newInstance(INSTALLER, null, null, INSTALLER, Integer.valueOf(2));
            }
            Constructor<?> c = cls.getDeclaredConstructor(
                    String.class, sigCls, String.class, String.class);
            c.setAccessible(true);
            return (android.os.Parcelable) c.newInstance(INSTALLER, null, null, INSTALLER);
        } catch (Throwable t) {
            Log.w(TAG, "makeInstallSourceInfo unavailable: " + t.getMessage());
            return null;
        }
    }

    static List<ProviderInfo> providersForMainProcess() {
        PackageInfo pi = sPackageInfo;
        List<ProviderInfo> out = new ArrayList<>();
        if (pi == null || pi.providers == null) return out;
        String pkg = pi.packageName;
        for (ProviderInfo p : pi.providers) {
            if (p == null) continue;
            if (p.name != null && p.name.startsWith("org.venture_emu.game.PlatformInit")) {
                Log.i(TAG, "Skipping guest standalone provider " + p.name);
                continue;
            }
            String proc = p.processName;
            if (proc == null || proc.isEmpty() || pkg.equals(proc)) {
                out.add(p);
            }
        }
        Collections.sort(out, new Comparator<ProviderInfo>() {
            @Override public int compare(ProviderInfo a, ProviderInfo b) {
                return Integer.compare(b.initOrder, a.initOrder);
            }
        });
        return out;
    }
}
