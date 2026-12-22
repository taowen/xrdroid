// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.Window;
import com.sanbuff.stub.StubActivity;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.Map;
import java.util.WeakHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Single Activity identity and callback bridge.
 *
 * One positive index per live Activity instance is shared by:
 *  - the Java lifecycle/task tracker (XrGameLifecycle->XrRuntime.created/resumed...),
 *  - the native stub registry (stub_register_activity/g_stub_activities),
 *  - Activity/permission request ownership (the original request table).
 *
 * Generated guest subclasses and XrGameLifecycle call these entry points;
 * nativeExc 13, 14 and 20 receive the same original event payloads.
 */
public final class XrActivityBridge {
    private static final String TAG = "XrGame";
    static final String EXTRA_ACTIVITY_INDEX = "com.xrdroid.venture.ACTIVITY_INDEX";
    private static final String SAVED_ACTIVITY_INDEX =
            "com.xrdroid.venture.SAVED_ACTIVITY_INDEX";

    private static final WeakHashMap<Object, Integer> activityIndices = new WeakHashMap<>();
    // Root launch slots come from nativeAllocateActIdx (1..10); every other
    // instance uses a disjoint monotonic range.
    private static final AtomicInteger nextActivityIndex = new AtomicInteger(16);
    private static final WeakHashMap<Object, Integer> nativeRegistered = new WeakHashMap<>();
    private static final WeakHashMap<Object, Object> instrumentDelegates = new WeakHashMap<>();
    private static final WeakHashMap<Object, Integer> instrumentSlots = new WeakHashMap<>();
    private static final WeakHashMap<Object, Boolean> instrumentedActivities = new WeakHashMap<>();
    // Root launch slot returned by nativeAllocateActIdx in the process that
    // owns the configured engine (original MainActivity.doLaunch value).
    private static volatile int pendingLaunchSlot;

    private XrActivityBridge() {}

    static void setPendingLaunchSlot(int slot) {
        pendingLaunchSlot = slot > 0 ? slot : 0;
    }

    private static int allocateIndex() {
        int index = nextActivityIndex.getAndIncrement();
        if (index <= 0) {
            nextActivityIndex.set(17);
            return 16;
        }
        return index;
    }

    private static boolean indexInUse(int index, Object except) {
        for (Map.Entry<Object, Integer> entry : activityIndices.entrySet()) {
            if (entry.getKey() != except && entry.getValue() != null
                    && entry.getValue() == index) return true;
        }
        return false;
    }

    /** Snapshot of live Activity instances (used by the private task teardown). */
    static java.util.List<Activity> liveActivities() {
        synchronized (activityIndices) {
            java.util.ArrayList<Activity> live = new java.util.ArrayList<>();
            for (Object key : activityIndices.keySet())
                if (key instanceof Activity) live.add((Activity) key);
            return live;
        }
    }

    /** Index of an Activity instance; allocates one if called before attach. */
    static int activityIndex(Object component) {
        if (component == null) return 1;
        synchronized (activityIndices) {
            Integer existing = activityIndices.get(component);
            if (existing != null) return existing;
            int assigned = allocateIndex();
            activityIndices.put(component, assigned);
            return assigned;
        }
    }

    /** Current index of a live attached Activity, or 0 once detached. */
    private static int attachedIndex(Activity activity) {
        if (activity == null) return 0;
        synchronized (activityIndices) {
            Integer index = activityIndices.get(activity);
            return index == null ? 0 : index;
        }
    }

    private static int ensureIndex(Activity activity, Bundle state) {
        synchronized (activityIndices) {
            Integer existing = activityIndices.get(activity);
            if (existing != null) return existing;
            int index = 0;
            if (state != null) index = state.getInt(SAVED_ACTIVITY_INDEX, 0);
            if (index <= 0) {
                Intent intent = activity.getIntent();
                int launched = intent == null ? 0
                        : intent.getIntExtra(EXTRA_ACTIVITY_INDEX, 0);
                if (launched > 0 && !indexInUse(launched, activity)) index = launched;
            }
            if (index <= 0) {
                int slot = pendingLaunchSlot;
                if (slot > 0 && !indexInUse(slot, activity)) {
                    index = slot;
                    pendingLaunchSlot = 0;
                }
            }
            if (index <= 0) index = allocateIndex();
            if (index >= nextActivityIndex.get())
                nextActivityIndex.set(Math.max(16, index + 1));
            activityIndices.put(activity, index);
            return index;
        }
    }

    /** Unified registration: native stub table + original StubActivity statics.
     * The native call returns the slot it actually registered; Java state is
     * updated only after success so a rejected registration can be retried. */
    private static boolean registerNative(Activity activity, int index) {
        synchronized (nativeRegistered) {
            Integer registered = nativeRegistered.get(activity);
            if (registered != null && registered == index) return true;
        }
        int registered = 0;
        try {
            registered = XrRuntime.registerActivity(activity, index);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Native activity registration unavailable: " + error);
        }
        if (registered != index) {
            Log.w(TAG, "Native activity registration failed index=" + index
                    + " registered=" + registered);
            return false;
        }
        synchronized (nativeRegistered) {
            nativeRegistered.put(activity, index);
        }
        StubActivity.bindCurrent(activity);
        try {
            // Original StubActivity.onCreate call: prepares the engine and
            // refreshes the native current stub binding.  XRDroid activities
            // are hosted directly by Android, so target_host_launch keeps the
            // current Activity instead of creating a second virtual host.
            XrEngine.nativeStubReentry();
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "nativeStubReentry unavailable: " + error);
        }
        return true;
    }

    /** Lifecycle pre-create hook: assigns identity and registers natively. */
    static int attach(Object activity, Bundle state) {
        if (!(activity instanceof Activity)) return 1;
        Activity target = (Activity) activity;
        int index = ensureIndex(target, state);
        registerNative(target, index);
        return index;
    }

    static void detach(Object activity) {
        if (!(activity instanceof Activity)) return;
        Activity target = (Activity) activity;
        Integer index;
        synchronized (activityIndices) {
            index = activityIndices.remove(target);
        }
        synchronized (nativeRegistered) {
            nativeRegistered.remove(target);
        }
        StubActivity.clearCurrent(target);
        if (index == null) return;
        try {
            XrRuntime.unregisterActivity(index, target);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Native activity unregister unavailable: " + error);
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
            int index = activityIndex(activity);
            synchronized (instrumentDelegates) {
                instrumentDelegates.put(wrapper, current);
                instrumentSlots.put(wrapper, index);
            }
            field.set(activity, wrapper);
            synchronized (instrumentedActivities) {
                instrumentedActivities.put(activity, Boolean.TRUE);
            }
            Log.i(TAG, "Host instrumentation installed index=" + index);
        } catch (Throwable error) {
            Log.w(TAG, "Host instrumentation unavailable: " + error);
        }
    }

    /** Generated Activity.onCreate hook. */
    public static void installHostInstrumentation(Object activity, Bundle state) {
        if (!(activity instanceof Activity)) return;
        Activity target = (Activity) activity;
        int index = ensureIndex(target, state);
        registerNative(target, index);
        installHostInstrumentation(target);
    }

    /** Generated Activity.onSaveInstanceState hook. */
    public static void saveActivityOwner(Object activity, Bundle state) {
        if (!(activity instanceof Activity) || state == null) return;
        int index = attachedIndex((Activity) activity);
        if (index > 0) state.putInt(SAVED_ACTIVITY_INDEX, index);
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
     * delegates using the original hidden signatures and records the request
     * once, only after the framework accepted the start.
     */
    public static Object delegateExecStartActivity(Object instrumentation,
            Object who, Object contextThread, Object token, Object targetActivity,
            Object targetString, Object intent, int requestCode, Object options,
            Object user, int overload) throws Throwable {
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
        noteInstrumentedRequest(instrumentation, requestCode);
        return result;
    }

    /**
     * Generated Activity.startActivityForResult fallback hook for Activities
     * without the host Instrumentation wrapper; runs after super so a failed
     * start leaves no pending ownership record.
     */
    public static void trackActivityRequest(Object activity, int requestCode) {
        if (!(activity instanceof Activity) || requestCode < 0) return;
        synchronized (instrumentedActivities) {
            if (instrumentedActivities.containsKey(activity)) return;
        }
        int index = attachedIndex((Activity) activity);
        if (index <= 0 || !registerNative((Activity) activity, index)) return;
        try {
            XrRuntime.beginRequest(index, requestCode);
        } catch (RuntimeException | LinkageError ignored) {}
    }

    /**
     * Generated Activity.onActivityResult hook: forwards the full original
     * payload through VApp.nativeExc(13).
     */
    public static boolean acceptActivityResult(Object activity, int requestCode,
            int resultCode, Intent data) {
        if (!(activity instanceof Activity)) return false;
        Activity target = (Activity) activity;
        int index = attachedIndex(target);
        if (index <= 0 || !registerNative(target, index)) return false;
        StubActivity.setCurrent(target);
        try {
            XrEngine.nativeExc(com.sanbuff.virtual.VApp.NC_STUB_ACTIVITY_RESULT,
                    Integer.valueOf(requestCode), Integer.valueOf(resultCode), data);
            return true;
        } catch (RuntimeException | LinkageError error) {
            try {
                return XrRuntime.consumeRequest(index, requestCode);
            } catch (RuntimeException | LinkageError ignored) {
                return true;
            }
        }
    }

    private static void dispatchPermissionResult(Activity activity, int expectedIndex,
            int requestCode, String[] permissions, int[] grants) {
        if (expectedIndex <= 0 || attachedIndex(activity) != expectedIndex) return;
        if (!registerNative(activity, expectedIndex)) return;
        StubActivity.setCurrent(activity);
        try {
            XrEngine.nativeExc(com.sanbuff.virtual.VApp.NC_STUB_PERMISSION_RESULT,
                    Integer.valueOf(requestCode), permissions, grants);
        } catch (RuntimeException | LinkageError error) {
            try {
                XrRuntime.consumePermissionRequest(expectedIndex, requestCode);
            } catch (RuntimeException | LinkageError ignored) {}
        }
    }

    /**
     * Generated Activity.onRequestPermissionsResult hook: mirrors original
     * StubActivity, posting nativeExc(20, requestCode, permissions, grants)
     * after the super call.
     */
    public static boolean acceptPermissionResult(final Object activity,
            final int requestCode, final String[] permissions, final int[] grants) {
        if (!(activity instanceof Activity) || requestCode < 0) return false;
        final Activity target = (Activity) activity;
        final int index = attachedIndex(target);
        if (index <= 0) return false;
        Window window = target.getWindow();
        View decor = window == null ? null : window.getDecorView();
        if (decor != null && decor.post(new Runnable() {
                @Override public void run() {
                    dispatchPermissionResult(target, index, requestCode,
                            permissions, grants);
                }
            })) {
            return true;
        }
        dispatchPermissionResult(target, index, requestCode, permissions, grants);
        return true;
    }

    /** Original StubActivity.onResume/onPause -> nativeExc(14) for this slot. */
    static void dispatchLifecycle(Object activity, int event) {
        if (!(activity instanceof Activity)) return;
        Activity target = (Activity) activity;
        int index = attachedIndex(target);
        if (index <= 0 || !registerNative(target, index)) return;
        StubActivity.setCurrent(target);
        try {
            XrRuntime.setCurrentActivity(index);
            XrEngine.nativeExc(com.sanbuff.virtual.VApp.NC_STUB_LIFECYCLE,
                    Integer.valueOf(event), null, null);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "native lifecycle dispatch unavailable: " + error);
        }
    }
}
