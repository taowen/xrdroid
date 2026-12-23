// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.os.IBinder;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;

/** Process-local adapter for single-Activity starts from registered guest tokens. */
final class XrActivityLaunch implements InvocationHandler {
    private static final String ORIGINAL = "com.xrdroid.venture.ACTIVITY_INTENT";
    private final Object system;

    private XrActivityLaunch(Object system) { this.system = system; }

    private static void install() throws ReflectiveOperationException {
        Class<?> manager = Class.forName("android.app.ActivityTaskManager");
        Class<?> api = Class.forName("android.app.IActivityTaskManager");
        Field field = manager.getDeclaredField("IActivityTaskManagerSingleton");
        field.setAccessible(true);
        Object singleton = field.get(null);
        Class<?> type = Class.forName("android.util.Singleton");
        Field instance = type.getDeclaredField("mInstance");
        instance.setAccessible(true);
        synchronized (singleton) {
            Object current = type.getMethod("get").invoke(singleton);
            if (!api.isInstance(current)) throw new IllegalStateException("ActivityTaskManager unavailable");
            if (Proxy.isProxyClass(current.getClass())
                    && Proxy.getInvocationHandler(current) instanceof XrActivityLaunch) return;
            instance.set(singleton, Proxy.newProxyInstance(api.getClassLoader(),
                    new Class<?>[]{api}, new XrActivityLaunch(current)));
        }
    }

    private static native int slotForToken(IBinder token);
    private static native Activity resolveHost(int slot);
    private static native boolean reuseTop(IBinder token, int slot, String pkg, String cls,
                                           boolean singleTop, Intent intent);
    private static native Object forward(Object system, Method method, Object[] args,
                                         IBinder token, int slot, int request) throws InvocationTargetException;

    // API 29 lacks callingFeatureId. Require the complete result tuple before
    // interpreting any arguments. Unknown overloads stay with the system.
    private static int intentIndex(Method method) {
        String name = method.getName();
        if (!("startActivity".equals(name) || "startActivityAsUser".equals(name))
                || method.getReturnType() != int.class) return -1;
        Class<?>[] types = method.getParameterTypes();
        if (types.length < 10 || types[1] != String.class) return -1;
        int i = types[2] == String.class ? 3 : 2;
        return types[i] == Intent.class && types[i + 1] == String.class
                && types[i + 2] == IBinder.class && types[i + 3] == String.class
                && types[i + 4] == int.class && types[i + 5] == int.class ? i : -1;
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        try {
            int i = intentIndex(method);
            if (i >= 0 && args[i] instanceof Intent && args[i + 2] instanceof IBinder) {
                IBinder token = (IBinder) args[i + 2];
                int slot = slotForToken(token);
                Activity host = slot > 0 ? resolveHost(slot) : null;
                if (host != null) {
                    Intent original = (Intent) args[i];
                    int request = (Integer) args[i + 4];
                    ComponentName target = original.getComponent();
                    int flags = original.getFlags();
                    int taskFlags = Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NEW_DOCUMENT
                            | Intent.FLAG_ACTIVITY_CLEAR_TASK | Intent.FLAG_ACTIVITY_MULTIPLE_TASK
                            | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT | Intent.FLAG_ACTIVITY_FORWARD_RESULT;
                    if (request < 0 && target != null && (flags & taskFlags) == 0
                            && method.getName().equals("startActivity")
                            && android.os.Looper.getMainLooper().isCurrentThread()
                            && !host.isFinishing() && !host.isDestroyed()
                            && reuseTop(token, slot, target.getPackageName(), target.getClassName(),
                                    (flags & Intent.FLAG_ACTIVITY_SINGLE_TOP) != 0, original))
                        return 0;
                    Intent launch = route(host, original);
                    if (launch != original) {
                        args = args.clone();
                        args[i] = launch;
                    }
                    if (request >= 0) return forward(system, method, args, token, slot, request);
                }
            }
            return method.invoke(system, args);
        } catch (InvocationTargetException error) {
            throw error.getCause();
        }
    }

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
}
