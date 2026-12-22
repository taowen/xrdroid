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
import java.util.WeakHashMap;

/**
 * Android callback adapter for the native Activity registry.
 *
 * Identity allocation, the live Activity table, the current lifecycle slot
 * and the request-code owner table all live in C++ (stub_activity.cpp).  This
 * class only reads Android state (Intent extras / saved bundle), forwards
 * object references through JNI and posts the original nativeExc events.
 */
public final class XrActivityBridge {
    private static final String TAG = "XrGame";
    static final String EXTRA_ACTIVITY_INDEX = "com.xrdroid.venture.ACTIVITY_INDEX";
    private static final String SAVED_ACTIVITY_INDEX =
            "com.xrdroid.venture.SAVED_ACTIVITY_INDEX";

    // Host Instrumentation wrapper -> its delegate / owning Activity.  These
    // records describe Java framework hooks, not component identity.
    private static final WeakHashMap<Object, Object> instrumentDelegates = new WeakHashMap<>();
    // Weak values: the Activity strongly owns its wrapper through
    // Activity.mInstrumentation, so a strong Activity value would keep the
    // weak map key alive forever and leak every destroyed Activity.
    private static final WeakHashMap<Object, java.lang.ref.WeakReference<Activity>>
            instrumentActivities = new WeakHashMap<>();
    private static final WeakHashMap<Object, Boolean> instrumentedActivities = new WeakHashMap<>();

    private XrActivityBridge() {}

    static void setPendingLaunchSlot(int slot) {
        try {
            XrRuntime.setPendingRootSlot(slot > 0 ? slot : 0);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "setPendingRootSlot unavailable: " + error);
        }
    }

    /** Snapshot of live registered Activities (private task teardown). */
    static java.util.List<Activity> liveActivities() {
        java.util.ArrayList<Activity> live = new java.util.ArrayList<>();
        try {
            Activity[] registered = XrRuntime.registeredActivities();
            if (registered != null) {
                for (Activity activity : registered) {
                    if (activity != null) live.add(activity);
                }
            }
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "registeredActivities unavailable: " + error);
        }
        return live;
    }

    /** Native index of a live registered Activity, or 0 if not registered. */
    static int activityIndex(Object component) {
        if (!(component instanceof Activity)) return 0;
        try {
            return XrRuntime.activityIndex((Activity) component);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "activityIndex unavailable: " + error);
            return 0;
        }
    }

    private static int launchHint(Activity activity, Bundle state) {
        if (state != null) {
            int saved = state.getInt(SAVED_ACTIVITY_INDEX, 0);
            if (saved > 0) return saved;
        }
        Intent intent = activity.getIntent();
        return intent == null ? 0 : intent.getIntExtra(EXTRA_ACTIVITY_INDEX, 0);
    }

    /** Ensures the Activity is registered and returns its native index. */
    private static int ensureRegistered(Activity activity, Bundle state) {
        if (activity == null) return 0;
        int existing = activityIndex(activity);
        if (existing > 0) return existing;
        int index = 0;
        try {
            index = XrRuntime.registerActivity(activity, launchHint(activity, state));
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Native activity registration unavailable: " + error);
        }
        if (index <= 0) {
            Log.w(TAG, "Native activity registration failed");
            return 0;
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
        return index;
    }

    /** Lifecycle pre-create hook: registers the instance in native state. */
    static int attach(Object activity, Bundle state) {
        if (!(activity instanceof Activity)) return 0;
        return ensureRegistered((Activity) activity, state);
    }

    static void detach(Object activity) {
        if (!(activity instanceof Activity)) return;
        Activity target = (Activity) activity;
        synchronized (instrumentedActivities) {
            instrumentedActivities.remove(target);
        }
        synchronized (instrumentDelegates) {
            instrumentActivities.values()
                    .removeIf(ref -> ref == null || ref.get() == null);
        }
        StubActivity.clearCurrent(target);
        try {
            XrRuntime.unregisterActivity(target);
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
            if (index <= 0) return;
            synchronized (instrumentDelegates) {
                instrumentDelegates.put(wrapper, current);
                instrumentActivities.put(wrapper,
                        new java.lang.ref.WeakReference<>(activity));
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
        if (ensureRegistered(target, state) <= 0) return;
        installHostInstrumentation(target);
    }

    /** Generated Activity.onSaveInstanceState hook. */
    public static void saveActivityOwner(Object activity, Bundle state) {
        if (!(activity instanceof Activity) || state == null) return;
        int index = activityIndex(activity);
        if (index > 0) state.putInt(SAVED_ACTIVITY_INDEX, index);
    }

    private static void noteInstrumentedRequest(Object instrumentation, int requestCode) {
        if (requestCode < 0) return;
        Activity activity = null;
        synchronized (instrumentDelegates) {
            java.lang.ref.WeakReference<Activity> ref =
                    instrumentActivities.get(instrumentation);
            if (ref != null) activity = ref.get();
        }
        int index = activityIndex(activity);
        if (index <= 0) return;
        try {
            XrRuntime.beginRequest(index, requestCode);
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
        int index = activityIndex(activity);
        if (index <= 0) return;
        try {
            XrRuntime.beginRequest(index, requestCode);
        } catch (RuntimeException | LinkageError ignored) {}
    }

    private static boolean makeCurrent(Activity activity, int expectedIndex) {
        int current = XrRuntime.setCurrentActivity(activity);
        if (current <= 0 || current != expectedIndex) return false;
        StubActivity.setCurrent(activity);
        return true;
    }

    /**
     * Generated Activity.onActivityResult hook: forwards the full original
     * payload through VApp.nativeExc(13).
     */
    public static boolean acceptActivityResult(Object activity, int requestCode,
            int resultCode, Intent data) {
        if (!(activity instanceof Activity)) return false;
        Activity target = (Activity) activity;
        int index = activityIndex(target);
        if (index <= 0) return false;
        try {
            if (!makeCurrent(target, index)) return false;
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
        if (expectedIndex <= 0 || activityIndex(activity) != expectedIndex) return;
        try {
            if (!makeCurrent(activity, expectedIndex)) return;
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
        final int index = activityIndex(target);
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
        int index = activityIndex(target);
        if (index <= 0) return;
        try {
            if (!makeCurrent(target, index)) return;
            XrEngine.nativeExc(com.sanbuff.virtual.VApp.NC_STUB_LIFECYCLE,
                    Integer.valueOf(event), null, null);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "native lifecycle dispatch unavailable: " + error);
        }
    }
}
