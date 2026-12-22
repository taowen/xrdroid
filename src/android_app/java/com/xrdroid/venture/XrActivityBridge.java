// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.WeakHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Guest Activity instrumentation and request ownership bridge.
 *
 * Generated guest subclasses call these public static methods.  The native
 * engine keeps the original single request table (request_code ->
 * activity_index); XRDroid assigns a unique positive index per Activity
 * instance and saves it in the instance state so recreated Activities keep
 * their pending requests.
 */
public final class XrActivityBridge {
    private static final String TAG = "XrGame";
    private static final String SAVED_ACTIVITY_INDEX =
            "com.xrdroid.venture.SAVED_ACTIVITY_INDEX";

    private static final WeakHashMap<Object, Integer> activityIndices = new WeakHashMap<>();
    private static final AtomicInteger nextActivityIndex = new AtomicInteger(1);
    private static final WeakHashMap<Object, Object> instrumentDelegates = new WeakHashMap<>();
    private static final WeakHashMap<Object, Integer> instrumentSlots = new WeakHashMap<>();
    private static final WeakHashMap<Object, Boolean> instrumentedActivities = new WeakHashMap<>();

    private XrActivityBridge() {}

    private static int activityIndex(Object component) {
        if (component == null) return 1;
        synchronized (activityIndices) {
            Integer existing = activityIndices.get(component);
            if (existing != null) return existing;
            int assigned = nextActivityIndex.getAndIncrement();
            if (assigned <= 0) assigned = 1;
            activityIndices.put(component, assigned);
            return assigned;
        }
    }

    private static void installHostInstrumentation(Activity activity) {
        if (activity == null) return;
        try {
            Field field = Activity.class.getDeclaredField("mInstrumentation");
            field.setAccessible(true);
            Object current = field.get(activity);
            if (current == null || XrComponentLoader.isHostInstrumentation(current)) return;
            Object wrapper = XrComponentLoader.newHostInstrumentation();
            if (wrapper == null) return;
            synchronized (instrumentDelegates) {
                instrumentDelegates.put(wrapper, current);
                instrumentSlots.put(wrapper, activityIndex(activity));
            }
            field.set(activity, wrapper);
            synchronized (instrumentedActivities) {
                instrumentedActivities.put(activity, Boolean.TRUE);
            }
            Log.i(TAG, "Host instrumentation installed index=" + activityIndex(activity));
        } catch (Throwable error) {
            Log.w(TAG, "Host instrumentation unavailable: " + error);
        }
    }

    /** Generated Activity.onCreate hook: restores the saved index and wraps Instrumentation. */
    public static void installHostInstrumentation(Object activity, Bundle state) {
        if (!(activity instanceof Activity)) return;
        Activity target = (Activity) activity;
        synchronized (activityIndices) {
            if (!activityIndices.containsKey(target)) {
                int restored = state == null ? 0 : state.getInt(SAVED_ACTIVITY_INDEX, 0);
                if (restored <= 0) restored = nextActivityIndex.getAndIncrement();
                else nextActivityIndex.set(Math.max(nextActivityIndex.get(), restored + 1));
                if (restored <= 0) restored = 1;
                activityIndices.put(target, restored);
            }
        }
        installHostInstrumentation(target);
    }

    /** Generated Activity.onSaveInstanceState hook. */
    public static void saveActivityOwner(Object activity, Bundle state) {
        if (activity == null || state == null) return;
        int index;
        synchronized (activityIndices) {
            index = activityIndex(activity);
        }
        state.putInt(SAVED_ACTIVITY_INDEX, index);
    }

    private static void noteInstrumentedRequest(Object instrumentation, int requestCode) {
        if (requestCode < 0) return;
        Integer slot;
        synchronized (instrumentDelegates) {
            slot = instrumentSlots.get(instrumentation);
        }
        if (slot == null) return;
        try {
            XrRuntime.beginRequest(slot, requestCode);
        } catch (RuntimeException | LinkageError ignored) {}
    }

    /**
     * Generated XrHostInstrumentation.execStartActivity calls this bridge: it
     * notes the request code in the original table, then delegates to the
     * wrapped framework Instrumentation using the original hidden signatures.
     */
    public static Object delegateExecStartActivity(Object instrumentation,
            Object who, Object contextThread, Object token, Object targetActivity,
            Object targetString, Object intent, int requestCode, Object options,
            Object user, int overload) throws Throwable {
        noteInstrumentedRequest(instrumentation, requestCode);
        Object delegate;
        synchronized (instrumentDelegates) {
            delegate = instrumentDelegates.get(instrumentation);
        }
        if (delegate == null) delegate = instrumentation;
        Class<?>[] types;
        Object[] args;
        if (overload == 1) {
            types = new Class<?>[]{Context.class, android.os.IBinder.class,
                    android.os.IBinder.class, Activity.class, Intent.class, int.class,
                    Bundle.class};
            args = new Object[]{who, contextThread, token, targetActivity, intent,
                    requestCode, options};
        } else if (overload == 2) {
            types = new Class<?>[]{Context.class, android.os.IBinder.class,
                    android.os.IBinder.class, String.class, Intent.class, int.class,
                    Bundle.class};
            args = new Object[]{who, contextThread, token, targetString, intent,
                    requestCode, options};
        } else {
            types = new Class<?>[]{Context.class, android.os.IBinder.class,
                    android.os.IBinder.class, String.class, Intent.class, int.class,
                    Bundle.class, android.os.UserHandle.class};
            args = new Object[]{who, contextThread, token, targetString, intent,
                    requestCode, options, user};
        }
        Object result;
        try {
            Method method = Instrumentation.class.getDeclaredMethod("execStartActivity", types);
            method.setAccessible(true);
            result = method.invoke(delegate, args);
        } catch (InvocationTargetException error) {
            throw error.getCause() == null ? error : error.getCause();
        }
        // Register only after the framework accepted the request, so a failed
        // start leaves no pending ownership record behind.
        noteInstrumentedRequest(instrumentation, requestCode);
        return result;
    }

    /**
     * Generated Activity.startActivityForResult hook.  Activities with the host
     * Instrumentation wrapper are recorded by delegateExecStartActivity(); this
     * is only the fallback when instrumentation is unavailable.
     */
    public static void trackActivityRequest(Object activity, int requestCode) {
        if (activity == null || requestCode < 0) return;
        synchronized (instrumentedActivities) {
            if (instrumentedActivities.containsKey(activity)) return;
        }
        try {
            XrRuntime.beginRequest(activityIndex(activity), requestCode);
        } catch (RuntimeException | LinkageError ignored) {}
    }

    /** Generated Activity.onActivityResult hook: bookkeeping after super. */
    public static boolean acceptActivityResult(Object activity, int requestCode) {
        if (activity == null) return false;
        try {
            return XrRuntime.consumeRequest(activityIndex(activity), requestCode);
        } catch (RuntimeException | LinkageError error) {
            return true;
        }
    }

    private static void consumePermissionResult(Object activity, int requestCode) {
        try {
            XrRuntime.consumePermissionRequest(activityIndex(activity), requestCode);
        } catch (RuntimeException | LinkageError ignored) {}
    }

    /**
     * Generated Activity.onRequestPermissionsResult hook: mirrors the original
     * StubActivity super call followed by a posted native permission result.
     */
    public static boolean acceptPermissionResult(final Object activity, final int requestCode) {
        if (activity == null || requestCode < 0) return false;
        if (activity instanceof Activity) {
            android.view.Window window = ((Activity) activity).getWindow();
            android.view.View decor = window == null ? null : window.getDecorView();
            if (decor != null) {
                decor.post(new Runnable() {
                    @Override public void run() { consumePermissionResult(activity, requestCode); }
                });
                return true;
            }
        }
        consumePermissionResult(activity, requestCode);
        return true;
    }
}
