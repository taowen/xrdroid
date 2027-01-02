// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.os.IBinder;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;

/**
 * Reflection helpers for dispatching ActivityThread ClientTransaction items
 * and API 30-36 Activity results. Split out of SandboxLifecycle.java.
 */
final class SandboxTransactions {
    private static final String TAG = "XRdroid";

    private SandboxTransactions() {}

    @SuppressWarnings("unchecked")
    static Activity findActivityByToken(IBinder token) {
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

    static Object defaultCompatInfo() throws ReflectiveOperationException {
        Class<?> compatCls = Class.forName("android.content.res.CompatibilityInfo");
        Field def = compatCls.getDeclaredField("DEFAULT_COMPATIBILITY_INFO");
        def.setAccessible(true);
        return def.get(null);
    }

    static void dispatchLaunchTransaction(StubActivity host, IBinder token, Intent intent,
                                          ActivityInfo info) throws ReflectiveOperationException {
        Object at = currentActivityThread();
        Object appThread = at.getClass().getMethod("getApplicationThread").invoke(at);
        Configuration config = (Configuration) currentConfiguration(at, host);
        Object compat = defaultCompatInfo();
        Object ct = makeClientTransaction(appThread, token);
        Object launchItem = makeItem("android.app.servertransaction.LaunchActivityItem",
                "obtain", token, intent, info, config, compat,
                info != null ? info.packageName : null, true, false);
        addTransactionItem(ct, launchItem);
        Object resumeItem = makeItem("android.app.servertransaction.ResumeActivityItem",
                "obtain", token, null, null, null, compat, null, true, false);
        addLifecycleItem(ct, resumeItem);
        tryAddTopResumedItem(ct, token, true);
        schedule(ct, appThread);
    }

    static void dispatchResumeTransaction(IBinder token) throws ReflectiveOperationException {
        Object at = currentActivityThread();
        Object appThread = at.getClass().getMethod("getApplicationThread").invoke(at);
        Object ct = makeClientTransaction(appThread, token);
        Object item = makeItem("android.app.servertransaction.ResumeActivityItem",
                "obtain", token, null, null, null, defaultCompatInfo(), null, true, false);
        addLifecycleItem(ct, item);
        tryAddTopResumedItem(ct, token, true);
        schedule(ct, appThread);
    }

    static void dispatchPauseTransaction(IBinder token) throws ReflectiveOperationException {
        Object at = currentActivityThread();
        Object appThread = at.getClass().getMethod("getApplicationThread").invoke(at);
        Object ct = makeClientTransaction(appThread, token);
        tryAddTopResumedItem(ct, token, false);
        Object item = makeItem("android.app.servertransaction.PauseActivityItem",
                "obtain", token, null, null, null, defaultCompatInfo(), null, false, true);
        addLifecycleItem(ct, item);
        schedule(ct, appThread);
    }

    private static void tryAddTopResumedItem(Object ct, IBinder token, boolean onTop) {
        try {
            Object topItem = makeItem("android.app.servertransaction.TopResumedActivityChangeItem",
                    "obtain", token, null, null, null, defaultCompatInfo(), null, onTop, false);
            addTransactionItem(ct, topItem);
        } catch (Throwable ignored) {
        }
    }

    static void dispatchDestroyTransaction(IBinder token, boolean finished)
            throws ReflectiveOperationException {
        Object at = currentActivityThread();
        Object appThread = at.getClass().getMethod("getApplicationThread").invoke(at);
        Object ct = makeClientTransaction(appThread, token);
        Object item = makeItem("android.app.servertransaction.DestroyActivityItem",
                "obtain", token, null, null, null, defaultCompatInfo(), null, finished, false);
        addLifecycleItem(ct, item);
        schedule(ct, appThread);
    }

    static void dispatchActivityResult(IBinder token, String who, int reqCode,
                                       int resCode, Intent data) {
        Activity act = findActivityByToken(token);
        if (act == null) return;
        if (data != null) data.setExtrasClassLoader(act.getClassLoader());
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

    static void dispatchNewIntent(final IBinder token, final Intent intent) {
        new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                Activity act = findActivityByToken(token);
                if (act == null) return;
                if (intent != null) intent.setExtrasClassLoader(act.getClassLoader());
                try {
                    Method m = Activity.class.getDeclaredMethod("onNewIntent", Intent.class);
                    m.setAccessible(true);
                    m.invoke(act, intent);
                    Log.i(TAG, "Delivered onNewIntent to " + act.getClass().getName());
                } catch (Throwable t) {
                    Log.w(TAG, "dispatchNewIntent failed: " + t.getMessage());
                }
            }
        });
    }

    private static Object currentActivityThread() throws ReflectiveOperationException {
        return Class.forName("android.app.ActivityThread")
                .getMethod("currentActivityThread").invoke(null);
    }

    private static Object currentConfiguration(Object at, StubActivity host)
            throws ReflectiveOperationException {
        if (host != null) {
            return new Configuration(host.getResources().getConfiguration());
        }
        Field boundF = at.getClass().getDeclaredField("mBoundApplication");
        boundF.setAccessible(true);
        Object bound = boundF.get(at);
        if (bound != null) {
            Field cfgF = bound.getClass().getDeclaredField("config");
            cfgF.setAccessible(true);
            Object cfg = cfgF.get(bound);
            if (cfg != null) return cfg;
        }
        return new Configuration();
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
                                   Object compatInfo, String referrer, boolean finished,
                                   boolean dontReport)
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
                    compatInfo, winInfo, referrer, finished, dontReport);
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
                    compatInfo, winInfo, referrer, finished, dontReport);
            return bestCtor.newInstance(args);
        }
        throw new NoSuchMethodException(className + "." + factoryName);
    }

    private static Object[] fillArgs(Class<?>[] types, IBinder token, Intent intent,
                                     ActivityInfo info, Configuration config,
                                     Object compatInfo, Object winInfo, String referrer,
                                     boolean finished, boolean dontReport) {
        Object[] args = new Object[types.length];
        int boolIdx = 0;
        boolean tokenUsed = false;
        boolean strUsed = false;
        for (int i = 0; i < types.length; ++i) {
            Class<?> t = types[i];
            if (t == int.class) {
                args[i] = Integer.valueOf(0);
            } else if (t == boolean.class) {
                if (boolIdx == 0) args[i] = Boolean.valueOf(finished);
                else if (boolIdx == 2) args[i] = Boolean.valueOf(dontReport);
                else args[i] = Boolean.FALSE;
                ++boolIdx;
            } else if (t == IBinder.class) {
                args[i] = tokenUsed ? null : token;
                tokenUsed = true;
            } else if (t == String.class) {
                args[i] = strUsed ? null : referrer;
                strUsed = true;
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
}
