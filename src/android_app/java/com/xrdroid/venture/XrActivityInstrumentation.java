// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.os.IBinder;
import android.os.UserHandle;
import java.lang.reflect.InvocationTargetException;

/** Translate explicit guest components at the Android launch boundary. */
public final class XrActivityInstrumentation extends Instrumentation {
    private static final String ORIGINAL = "com.xrdroid.venture.ACTIVITY_INTENT";
    private final int owner;
    private final Instrumentation delegate;

    public XrActivityInstrumentation(int owner, Instrumentation delegate) {
        this.owner = owner;
        this.delegate = delegate;
    }

    private static native Activity resolveHost(int owner);
    private static native void recordRequest(int owner, int request);

    private Intent route(Activity host, Intent intent) {
        ComponentName target = intent.getComponent();
        Intent source = host.getIntent();
        if (target == null || source == null
                || !target.getPackageName().equals(source.getStringExtra("TARGET_PACKAGE")))
            return intent;
        // Keep the guest payload separate from trusted launch configuration.
        // Each start creates a framework ActivityRecord in this worker.
        Intent launch = new Intent().setComponent(host.getComponentName());
        launch.setDataAndType(intent.getData(), intent.getType());
        launch.setClipData(intent.getClipData());
        for (String key : new String[]{"TARGET_PACKAGE", "TARGET_APK", "TARGET_NATIVE_DIR",
                "TARGET_APP_CLASS", "TARGET_PROFILE", "TARGET_SESSION"})
            if (source.hasExtra(key)) launch.putExtra(key, source.getStringExtra(key));
        launch.putExtra("TARGET_PANEL", source.getBooleanExtra("TARGET_PANEL", false));
        launch.putExtra("TARGET_DISPLAY", source.getIntExtra("TARGET_DISPLAY", 0));
        launch.putExtra("TARGET_FLOAT_MODE", source.getIntExtra("TARGET_FLOAT_MODE", 0));
        launch.putExtra("TARGET_CLASS", target.getClassName());
        launch.putExtra(ORIGINAL, new Intent(intent));
        // These flags identify a guest class, while the system component is
        // shared by different guest classes. Do not collapse unrelated pages.
        launch.setFlags(intent.getFlags() & ~(Intent.FLAG_ACTIVITY_SINGLE_TOP
                | Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT));
        return launch;
    }

    public static Intent guestIntent(Intent source, ClassLoader loader) {
        String pkg = source.getStringExtra("TARGET_PACKAGE");
        String name = source.getStringExtra("TARGET_CLASS");
        Intent original = source.getParcelableExtra(ORIGINAL);
        if (original != null) {
            ComponentName target = original.getComponent();
            if (target == null || !target.getPackageName().equals(pkg)
                    || !target.getClassName().equals(name)) return null;
            original.setExtrasClassLoader(loader);
            return original;
        }
        Intent launch = new Intent(source);
        for (String key : new String[]{"TARGET_PACKAGE", "TARGET_APK", "TARGET_CLASS",
                "TARGET_LABEL", "TARGET_APP_CLASS", "TARGET_NATIVE_DIR", "TARGET_PROFILE",
                "TARGET_PANEL", "TARGET_DISPLAY", "TARGET_FLOAT_MODE", "TARGET_SESSION"})
            launch.removeExtra(key);
        if (name.startsWith(".")) name = pkg + name;
        launch.setClassName(pkg, name);
        if (launch.getAction() == null)
            launch.setAction(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER);
        launch.setExtrasClassLoader(loader);
        return launch;
    }

    private ActivityResult start(IBinder thread, IBinder token, Object target, Class<?> type,
                                 Intent intent, int request, Bundle options, UserHandle user) {
        Activity host = resolveHost(owner);
        if (host == null) throw new IllegalStateException("Activity already destroyed");
        Intent launch = route(host, intent);
        Class<?>[] types = {Context.class, IBinder.class, IBinder.class, type,
                            Intent.class, int.class, Bundle.class};
        Object[] args = {host, thread, token, target, launch, request, options};
        if (user != null) {
            types = java.util.Arrays.copyOf(types, 8);
            args = java.util.Arrays.copyOf(args, 8);
            types[7] = UserHandle.class;
            args[7] = user;
        }
        try {
            java.lang.reflect.Method method = Instrumentation.class.getDeclaredMethod("execStartActivity", types);
            method.setAccessible(true);
            ActivityResult result = (ActivityResult) method.invoke(delegate, args);
            // Register only after Android accepted the start. An exception
            // must not replace a valid request with the same code.
            if (request >= 0) recordRequest(owner, request);
            return result;
        } catch (InvocationTargetException error) {
            Throwable cause = error.getCause();
            if (cause instanceof RuntimeException) throw (RuntimeException) cause;
            if (cause instanceof Error) throw (Error) cause;
            throw new IllegalStateException(cause);
        } catch (ReflectiveOperationException error) {
            throw new IllegalStateException(error);
        }
    }

    public ActivityResult execStartActivity(Context who, IBinder thread, IBinder token, Activity target,
                                            Intent intent, int request, Bundle options) {
        return start(thread, token, target, Activity.class, intent, request, options, null);
    }

    public ActivityResult execStartActivity(Context who, IBinder thread, IBinder token, String target,
                                            Intent intent, int request, Bundle options) {
        return start(thread, token, target, String.class, intent, request, options, null);
    }

    public ActivityResult execStartActivity(Context who, IBinder thread, IBinder token, String target,
                                            Intent intent, int request, Bundle options, UserHandle user) {
        return start(thread, token, target, String.class, intent, request, options, user);
    }
}
