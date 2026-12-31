// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.PermissionInfo;
import android.content.res.Configuration;
import android.os.Binder;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Virtual Activity stack & ClientTransaction dispatcher ported from sanbuff-cpp
 * (vdesk_lifecycle_launch.c, vdesk_lifecycle_state.c). Launches real guest
 * Activities under their own LoadedApk while attaching their windows to
 * StubActivity's real PICO VR WindowToken via sandbox_window_session.c.
 */
final class SandboxLifecycle {
    private static final String TAG = "XRdroid";
    private static final int GUEST_PERM_REQUEST = 0x5659;

    private static final class Entry {
        final IBinder token;
        final String className;
        final IBinder callerToken;
        final String resultWho;
        final int requestCode;
        boolean paused;

        Entry(IBinder token, String className, IBinder callerToken, String resultWho, int reqCode) {
            this.token = token;
            this.className = className;
            this.callerToken = callerToken;
            this.resultWho = resultWho;
            this.requestCode = reqCode;
        }
    }

    private static final List<Entry> sStack = new ArrayList<>();
    private static IBinder sHostToken;
    private static StubActivity sHost;
    private static String[] sPendingPerms;
    private static int[] sPendingPermResults;
    private static IBinder sPendingPermToken;
    private static String sPendingPermWho;
    private static int sPendingPermReqCode;

    private SandboxLifecycle() {}

    static void attachHost(StubActivity host, IBinder hostToken) {
        sHost = host;
        sHostToken = hostToken;
    }

    static IBinder getHostToken() {
        return sHostToken;
    }

    static synchronized boolean isVirtualToken(IBinder token) {
        if (token == null) return false;
        for (Entry e : sStack) {
            if (e.token == token) return true;
        }
        return false;
    }

    private static synchronized Entry findEntry(IBinder token) {
        for (Entry e : sStack) {
            if (e.token == token) return e;
        }
        return null;
    }

    static void launchMainActivity(String guestPkg, String mainClass) {
        Intent intent = new Intent(Intent.ACTION_MAIN);
        intent.addCategory(Intent.CATEGORY_LAUNCHER);
        intent.setComponent(new ComponentName(guestPkg, mainClass));
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        launchFromBinder(intent, null, null, -1);
    }

    // Invoked from native sandbox_activity.c or launchMainActivity.
    static int launchFromBinder(Intent intent, IBinder resultTo, String resultWho, int reqCode) {
        if (intent == null) return -1;
        ActivityInfo info = null;
        ComponentName cn = intent.getComponent();
        if (cn != null) {
            info = SandboxPackageStore.findActivityInfo(cn.getClassName());
        } else {
            android.content.pm.ResolveInfo ri = SandboxPackageStore.resolveIntent(intent);
            if (ri != null) {
                info = ri.activityInfo;
                if (info != null) intent.setComponent(new ComponentName(info.packageName, info.name));
            }
        }
        if (info == null) {
            Log.w(TAG, "SandboxLifecycle cannot resolve activity for " + intent);
            return -1;
        }
        final IBinder token = new Binder();
        Entry prevTop;
        synchronized (SandboxLifecycle.class) {
            prevTop = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            sStack.add(new Entry(token, info.name, resultTo, resultWho, reqCode));
        }
        if (prevTop != null && !prevTop.paused) {
            prevTop.paused = true;
            try {
                dispatchPauseTransaction(prevTop.token);
            } catch (Throwable t) {
                Log.w(TAG, "Pause caller failed before launching " + info.name + ": " + t.getMessage());
            }
        }
        try {
            dispatchLaunchTransaction(token, intent, info);
            Log.i(TAG, "Launched guest Activity via ClientTransaction: " + info.name);
            return 0; // ActivityManager.START_SUCCESS
        } catch (Throwable t) {
            Log.e(TAG, "ClientTransaction launch failed for " + info.name, t);
            synchronized (SandboxLifecycle.class) {
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    if (sStack.get(i).token == token) sStack.remove(i);
                }
            }
            return -1;
        }
    }

    static boolean finishFromBinder(IBinder token, int resultCode, Intent data) {
        Entry entry;
        synchronized (SandboxLifecycle.class) {
            entry = findEntry(token);
            if (entry == null) return false;
        }
        try {
            dispatchDestroyTransaction(token, true);
        } catch (Throwable t) {
            Log.w(TAG, "Destroy transaction failed: " + t.getMessage());
        }
        if (entry.callerToken != null && entry.requestCode >= 0) {
            try {
                dispatchActivityResult(entry.callerToken, entry.resultWho,
                        entry.requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
        boolean handled = onDestroyedFromBinder(token);
        Entry nextTop;
        synchronized (SandboxLifecycle.class) {
            nextTop = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
        }
        if (nextTop != null && nextTop.paused) {
            nextTop.paused = false;
            try {
                dispatchResumeTransaction(nextTop.token);
                Log.i(TAG, "Resumed caller guest Activity: " + nextTop.className);
            } catch (Throwable t) {
                Log.w(TAG, "Resume caller failed for " + nextTop.className + ": " + t.getMessage());
            }
        }
        return handled;
    }

    static boolean onDestroyedFromBinder(IBinder token) {
        boolean empty;
        synchronized (SandboxLifecycle.class) {
            boolean found = false;
            for (int i = sStack.size() - 1; i >= 0; --i) {
                if (sStack.get(i).token == token) {
                    sStack.remove(i);
                    found = true;
                    break;
                }
            }
            if (!found) return false;
            empty = sStack.isEmpty();
        }
        if (empty) {
            StubActivity.finishHost();
        }
        return true;
    }

    static boolean onStoppedFromBinder(IBinder token) {
        Entry e = findEntry(token);
        if (e == null) return false;
        e.paused = true;
        return true;
    }

    static int requestPermissionsFromBinder(String[] perms, IBinder resultTo,
                                            String resultWho, int reqCode) {
        StubActivity host = sHost;
        if (host == null || perms == null) return -1;
        // Resolve declared host permissions first. Asking PermissionController for
        // an undeclared or non-runtime permission (e.g. com.oculus.permission.* or
        // unbundled RECORD_AUDIO) flashes PicoVrGrantPermissionsActivity for ~20 ms,
        // triggering a transient StubActivity.onPause() that deadlocks Unity 2022.3.
        Set<String> hostDeclared = new HashSet<>();
        PackageManager pm = host.getPackageManager();
        try {
            PackageInfo hostPi = pm.getPackageInfo(
                    host.getPackageName(), PackageManager.GET_PERMISSIONS);
            if (hostPi != null && hostPi.requestedPermissions != null) {
                for (String hp : hostPi.requestedPermissions) {
                    if (hp != null) hostDeclared.add(hp);
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "Cannot inspect host requestedPermissions: " + t.getMessage());
        }
        // On API 30+/33+, WRITE_EXTERNAL_STORAGE and READ_EXTERNAL_STORAGE are
        // deprecated (maxSdkVersion=29/32); auto-grant them for virtualized guest
        // storage redirected by seccomp to prevent Unity ANRs and startup stalls.
        int[] results = new int[perms.length];
        List<String> toPrompt = new ArrayList<>();
        for (int i = 0; i < perms.length; ++i) {
            String p = perms[i];
            if (p == null) {
                results[i] = PackageManager.PERMISSION_DENIED;
            } else if (Build.VERSION.SDK_INT >= 33
                    && android.Manifest.permission.READ_EXTERNAL_STORAGE.equals(p)) {
                results[i] = PackageManager.PERMISSION_GRANTED;
            } else if (Build.VERSION.SDK_INT >= 30
                    && android.Manifest.permission.WRITE_EXTERNAL_STORAGE.equals(p)) {
                results[i] = PackageManager.PERMISSION_GRANTED;
            } else if (host.checkSelfPermission(p) == PackageManager.PERMISSION_GRANTED) {
                results[i] = PackageManager.PERMISSION_GRANTED;
            } else {
                results[i] = PackageManager.PERMISSION_DENIED;
                if (hostDeclared.contains(p) && isRuntimePermission(pm, p)) {
                    toPrompt.add(p);
                }
            }
        }
        if (toPrompt.isEmpty()) {
            Log.i(TAG, "Resolved guest permissions locally: " + Arrays.toString(perms)
                    + " -> " + Arrays.toString(results)
                    + " (who=" + resultWho + " req=" + reqCode + ")");
            final String[] copyPerms = perms.clone();
            final int[] copyResults = results;
            final IBinder targetToken = resultTo;
            final String targetWho = resultWho;
            final int targetReq = reqCode;
            new Handler(Looper.getMainLooper()).post(new Runnable() {
                @Override public void run() {
                    deliverPermissionResult(targetToken, targetWho, targetReq, copyPerms, copyResults);
                }
            });
            return 0;
        }
        synchronized (SandboxLifecycle.class) {
            sPendingPerms = perms.clone();
            sPendingPermResults = results;
            sPendingPermToken = resultTo;
            sPendingPermWho = resultWho;
            sPendingPermReqCode = reqCode;
        }
        Log.i(TAG, "Prompting host for guest permissions: " + toPrompt);
        host.requestPermissions(toPrompt.toArray(new String[0]), GUEST_PERM_REQUEST);
        return 0;
    }

    private static boolean isRuntimePermission(PackageManager pm, String perm) {
        try {
            PermissionInfo pi = pm.getPermissionInfo(perm, 0);
            if (Build.VERSION.SDK_INT >= 28) {
                return pi.getProtection() == PermissionInfo.PROTECTION_DANGEROUS;
            }
            return (pi.protectionLevel & PermissionInfo.PROTECTION_MASK_BASE)
                    == PermissionInfo.PROTECTION_DANGEROUS;
        } catch (Throwable ignored) {
            return false;
        }
    }

    static void onHostRequestPermissionsResult(int requestCode, String[] perms, int[] grants) {
        if (requestCode != GUEST_PERM_REQUEST) return;
        String[] fullPerms;
        int[] fullResults;
        IBinder targetToken;
        String targetWho;
        int targetReq;
        synchronized (SandboxLifecycle.class) {
            fullPerms = sPendingPerms;
            fullResults = sPendingPermResults;
            targetToken = sPendingPermToken;
            targetWho = sPendingPermWho;
            targetReq = sPendingPermReqCode;
            sPendingPerms = null;
            sPendingPermResults = null;
            sPendingPermToken = null;
            sPendingPermWho = null;
            sPendingPermReqCode = 0;
        }
        if (fullPerms != null && fullResults != null && perms != null && grants != null) {
            for (int j = 0; j < perms.length && j < grants.length; ++j) {
                for (int i = 0; i < fullPerms.length; ++i) {
                    if (perms[j] != null && perms[j].equals(fullPerms[i])) {
                        fullResults[i] = grants[j];
                    }
                }
            }
            deliverPermissionResult(targetToken, targetWho, targetReq, fullPerms, fullResults);
            return;
        }
        deliverPermissionResult(targetToken, targetWho, targetReq, perms, grants);
    }

    static void onHostActivityResult(int requestCode, int resultCode, Intent data) {
        Entry top;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
        }
        if (top != null) {
            try {
                dispatchActivityResult(top.token, null, requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
    }

    static void onHostPause() {
        Entry top;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (top != null) {
                top.paused = true;
            }
        }
        if (top != null) {
            try {
                dispatchPauseTransaction(top.token);
            } catch (Throwable t) {
                Log.w(TAG, "dispatchPauseTransaction failed: " + t.getMessage());
            }
        }
    }

    static void onHostResume() {
        Entry top;
        boolean shouldResume = false;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (top != null && top.paused) {
                top.paused = false;
                shouldResume = true;
            }
        }
        if (shouldResume) {
            try {
                dispatchResumeTransaction(top.token);
                Log.i(TAG, "Resumed guest Activity: " + top.className);
            } catch (Throwable t) {
                Log.w(TAG, "dispatchResumeTransaction failed: " + t.getMessage());
            }
        }
    }

    static void onHostDestroy() {
        List<Entry> copy;
        synchronized (SandboxLifecycle.class) {
            copy = new ArrayList<>(sStack);
            sStack.clear();
        }
        for (int i = copy.size() - 1; i >= 0; --i) {
            try {
                dispatchDestroyTransaction(copy.get(i).token, true);
            } catch (Throwable ignored) {
            }
        }
    }

    private static void deliverPermissionResult(IBinder resultTo, String resultWho, int reqCode,
                                                String[] perms, int[] grants) {
        IBinder targetToken = (resultTo != null && findActivityByToken(resultTo) != null)
                ? resultTo : null;
        if (targetToken == null) {
            Entry top;
            synchronized (SandboxLifecycle.class) {
                top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            }
            if (top == null) return;
            targetToken = top.token;
        }
        if (resultWho != null) {
            Intent data = new Intent("android.content.pm.action.REQUEST_PERMISSIONS");
            data.putExtra("android.content.pm.extra.REQUEST_PERMISSIONS_NAMES", perms);
            data.putExtra("android.content.pm.extra.REQUEST_PERMISSIONS_RESULTS", grants);
            dispatchActivityResult(targetToken, resultWho, reqCode, Activity.RESULT_OK, data);
            return;
        }
        Activity act = findActivityByToken(targetToken);
        if (act != null) {
            act.onRequestPermissionsResult(reqCode >= 0 ? reqCode : 0, perms, grants);
        }
    }

    @SuppressWarnings("unchecked")
    private static Activity findActivityByToken(IBinder token) {
        try {
            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Object at = atCls.getMethod("currentActivityThread").invoke(null);
            Field mActs = atCls.getDeclaredField("mActivities");
            mActs.setAccessible(true);
            Object map = mActs.get(at);
            if (map == null) return null;
            Method getM = map.getClass().getMethod("get", Object.class);
            Object record = getM.invoke(map, token);
            if (record == null) return null;
            Field actField = record.getClass().getDeclaredField("activity");
            actField.setAccessible(true);
            return (Activity) actField.get(record);
        } catch (Throwable t) {
            return null;
        }
    }

    private static Object currentActivityThread() throws ReflectiveOperationException {
        return Class.forName("android.app.ActivityThread")
                .getMethod("currentActivityThread").invoke(null);
    }

    private static Object defaultCompatInfo() throws ReflectiveOperationException {
        Class<?> compatCls = Class.forName("android.content.res.CompatibilityInfo");
        Field def = compatCls.getDeclaredField("DEFAULT_COMPATIBILITY_INFO");
        def.setAccessible(true);
        return def.get(null);
    }

    private static Object currentConfiguration(Object at) throws ReflectiveOperationException {
        Field boundF = at.getClass().getDeclaredField("mBoundApplication");
        boundF.setAccessible(true);
        Object bound = boundF.get(at);
        if (bound != null) {
            Field cfgF = bound.getClass().getDeclaredField("config");
            cfgF.setAccessible(true);
            Object cfg = cfgF.get(bound);
            if (cfg != null) return cfg;
        }
        return sHost != null ? sHost.getResources().getConfiguration() : new Configuration();
    }

    private static Object makeClientTransaction(Object appThread, IBinder token)
            throws ReflectiveOperationException {
        Class<?> ctCls = Class.forName("android.app.servertransaction.ClientTransaction");
        for (Method m : ctCls.getDeclaredMethods()) {
            if ("obtain".equals(m.getName()) && Modifier.isStatic(m.getModifiers())
                    && m.getParameterCount() == 2) {
                m.setAccessible(true);
                return m.invoke(null, appThread, token);
            }
        }
        for (Constructor<?> c : ctCls.getDeclaredConstructors()) {
            if (c.getParameterCount() == 1) {
                c.setAccessible(true);
                Object ct = c.newInstance(appThread);
                try {
                    Method setTok = ctCls.getDeclaredMethod("setActivityTokenIfNotSet", IBinder.class);
                    setTok.setAccessible(true);
                    setTok.invoke(ct, token);
                } catch (NoSuchMethodException ignored) {
                }
                return ct;
            }
        }
        throw new NoSuchMethodException("ClientTransaction factory not found");
    }

    private static boolean hasParcelParam(Class<?>[] types) {
        for (Class<?> t : types) {
            if ("android.os.Parcel".equals(t.getName())) return true;
        }
        return false;
    }

    private static Object makeItem(String className, String factoryName, IBinder token,
                                   Intent intent, ActivityInfo info, Configuration config,
                                   Object compatInfo, boolean finished)
            throws ReflectiveOperationException {
        Class<?> cls = Class.forName(className);
        Object winInfo = null;
        try {
            Class<?> awi = Class.forName("android.window.ActivityWindowInfo");
            Constructor<?> awiC = awi.getDeclaredConstructor();
            awiC.setAccessible(true);
            winInfo = awiC.newInstance();
        } catch (Throwable ignored) {
        }

        Method bestMethod = null;
        for (Method m : cls.getDeclaredMethods()) {
            if (!factoryName.equals(m.getName()) || !Modifier.isStatic(m.getModifiers())) continue;
            if (hasParcelParam(m.getParameterTypes())) continue;
            if (bestMethod == null || m.getParameterCount() > bestMethod.getParameterCount()) {
                bestMethod = m;
            }
        }
        if (bestMethod != null) {
            bestMethod.setAccessible(true);
            Object[] args = fillArgs(bestMethod.getParameterTypes(), token, intent, info, config,
                    compatInfo, winInfo, finished);
            return bestMethod.invoke(null, args);
        }

        Constructor<?> bestCtor = null;
        for (Constructor<?> c : cls.getDeclaredConstructors()) {
            if (hasParcelParam(c.getParameterTypes())) continue;
            if (bestCtor == null || c.getParameterCount() > bestCtor.getParameterCount()) {
                bestCtor = c;
            }
        }
        if (bestCtor != null) {
            bestCtor.setAccessible(true);
            Object[] args = fillArgs(bestCtor.getParameterTypes(), token, intent, info, config,
                    compatInfo, winInfo, finished);
            return bestCtor.newInstance(args);
        }
        throw new NoSuchMethodException(className + "." + factoryName);
    }

    private static Object[] fillArgs(Class<?>[] types, IBinder token, Intent intent,
                                     ActivityInfo info, Configuration config,
                                     Object compatInfo, Object winInfo, boolean finished) {
        Object[] args = new Object[types.length];
        int boolIdx = 0;
        boolean tokenUsed = false;
        for (int i = 0; i < types.length; ++i) {
            Class<?> t = types[i];
            if (t == int.class) {
                args[i] = Integer.valueOf(0);
            } else if (t == boolean.class) {
                args[i] = Boolean.valueOf(boolIdx == 0 ? finished : false);
                ++boolIdx;
            } else if (t == IBinder.class) {
                args[i] = tokenUsed ? null : token;
                tokenUsed = true;
            } else if (t == Intent.class) {
                args[i] = intent;
            } else if (t == ActivityInfo.class) {
                args[i] = info;
            } else if (t == Configuration.class) {
                args[i] = config;
            } else if (t.getName().equals("android.content.res.CompatibilityInfo")) {
                args[i] = compatInfo;
            } else if (t.getName().equals("android.window.ActivityWindowInfo")) {
                args[i] = winInfo;
            } else {
                args[i] = null;
            }
        }
        return args;
    }

    private static void addTransactionItem(Object ct, Object item) throws ReflectiveOperationException {
        try {
            Method add = ct.getClass().getMethod("addTransactionItem",
                    Class.forName("android.app.servertransaction.ClientTransactionItem"));
            add.invoke(ct, item);
            return;
        } catch (NoSuchMethodException ignored) {
        }
        try {
            Method add = ct.getClass().getMethod("addCallback",
                    Class.forName("android.app.servertransaction.ClientTransactionItem"));
            add.invoke(ct, item);
            return;
        } catch (NoSuchMethodException ignored) {
        }
        Method set = ct.getClass().getMethod("setLifecycleStateRequest",
                Class.forName("android.app.servertransaction.ActivityLifecycleItem"));
        set.invoke(ct, item);
    }

    private static void addLifecycleItem(Object ct, Object item) throws ReflectiveOperationException {
        try {
            Method add = ct.getClass().getMethod("addTransactionItem",
                    Class.forName("android.app.servertransaction.ClientTransactionItem"));
            add.invoke(ct, item);
            return;
        } catch (NoSuchMethodException ignored) {
        }
        Method set = ct.getClass().getMethod("setLifecycleStateRequest",
                Class.forName("android.app.servertransaction.ActivityLifecycleItem"));
        set.invoke(ct, item);
    }

    private static void schedule(Object ct, Object appThread) throws ReflectiveOperationException {
        try {
            Method m = ct.getClass().getMethod("schedule");
            m.invoke(ct);
            return;
        } catch (NoSuchMethodException ignored) {
        }
        Method m = appThread.getClass().getMethod("scheduleTransaction", ct.getClass());
        m.invoke(appThread, ct);
    }

    private static void dispatchLaunchTransaction(IBinder token, Intent intent, ActivityInfo info)
            throws ReflectiveOperationException {
        Object at = currentActivityThread();
        Object appThread = at.getClass().getMethod("getApplicationThread").invoke(at);
        Configuration config = (Configuration) currentConfiguration(at);
        Object compat = defaultCompatInfo();
        Object ct = makeClientTransaction(appThread, token);
        Object launchItem = makeItem("android.app.servertransaction.LaunchActivityItem",
                "obtain", token, intent, info, config, compat, true);
        addTransactionItem(ct, launchItem);
        Object resumeItem = makeItem("android.app.servertransaction.ResumeActivityItem",
                "obtain", token, null, null, null, compat, true);
        addLifecycleItem(ct, resumeItem);
        schedule(ct, appThread);
    }

    private static void dispatchResumeTransaction(IBinder token) throws ReflectiveOperationException {
        Object at = currentActivityThread();
        Object appThread = at.getClass().getMethod("getApplicationThread").invoke(at);
        Object ct = makeClientTransaction(appThread, token);
        Object item = makeItem("android.app.servertransaction.ResumeActivityItem",
                "obtain", token, null, null, null, defaultCompatInfo(), true);
        addLifecycleItem(ct, item);
        schedule(ct, appThread);
    }

    private static void dispatchPauseTransaction(IBinder token) throws ReflectiveOperationException {
        Object at = currentActivityThread();
        Object appThread = at.getClass().getMethod("getApplicationThread").invoke(at);
        Object ct = makeClientTransaction(appThread, token);
        Object item = makeItem("android.app.servertransaction.PauseActivityItem",
                "obtain", token, null, null, null, defaultCompatInfo(), false);
        addLifecycleItem(ct, item);
        schedule(ct, appThread);
    }

    private static void dispatchDestroyTransaction(IBinder token, boolean finished)
            throws ReflectiveOperationException {
        Object at = currentActivityThread();
        Object appThread = at.getClass().getMethod("getApplicationThread").invoke(at);
        Object ct = makeClientTransaction(appThread, token);
        Object item = makeItem("android.app.servertransaction.DestroyActivityItem",
                "obtain", token, null, null, null, defaultCompatInfo(), finished);
        addLifecycleItem(ct, item);
        schedule(ct, appThread);
    }

    private static void dispatchActivityResult(IBinder token, String who, int reqCode,
                                               int resCode, Intent data) {
        Activity act = findActivityByToken(token);
        if (act == null) return;
        try {
            Method m = Activity.class.getDeclaredMethod("dispatchActivityResult",
                    String.class, int.class, int.class, Intent.class);
            m.setAccessible(true);
            m.invoke(act, who, Integer.valueOf(reqCode), Integer.valueOf(resCode), data);
            Log.i(TAG, "Delivered activity result req=" + reqCode + " res=" + resCode
                    + " to " + act.getClass().getName());
            return;
        } catch (NoSuchMethodException ignored) {
        } catch (Throwable t) {
            Log.w(TAG, "dispatchActivityResult(4) failed: " + t.getMessage());
        }
        // API 35/36 added ComponentCaller (and optional trailing params) to dispatchActivityResult.
        for (Method m : Activity.class.getDeclaredMethods()) {
            if (!"dispatchActivityResult".equals(m.getName())) continue;
            Class<?>[] pt = m.getParameterTypes();
            if (pt.length < 4 || pt[0] != String.class || pt[1] != int.class
                    || pt[2] != int.class || pt[3] != Intent.class) continue;
            try {
                Object[] args = new Object[pt.length];
                args[0] = who;
                args[1] = Integer.valueOf(reqCode);
                args[2] = Integer.valueOf(resCode);
                args[3] = data;
                for (int i = 4; i < pt.length; ++i) {
                    if (pt[i] == int.class) args[i] = Integer.valueOf(0);
                    else if (pt[i] == boolean.class) args[i] = Boolean.FALSE;
                    else args[i] = null;
                }
                m.setAccessible(true);
                m.invoke(act, args);
                Log.i(TAG, "Delivered activity result(" + pt.length + ") req=" + reqCode
                        + " res=" + resCode + " to " + act.getClass().getName());
                return;
            } catch (Throwable t) {
                Log.w(TAG, "dispatchActivityResult(" + pt.length + ") failed: " + t.getMessage());
            }
        }
        try {
            Method m = Activity.class.getDeclaredMethod("onActivityResult",
                    int.class, int.class, Intent.class);
            m.setAccessible(true);
            m.invoke(act, Integer.valueOf(reqCode), Integer.valueOf(resCode), data);
            Log.i(TAG, "Delivered onActivityResult fallback req=" + reqCode
                    + " res=" + resCode + " to " + act.getClass().getName());
        } catch (Throwable t) {
            Log.w(TAG, "onActivityResult fallback failed: " + t.getMessage());
        }
    }
}
