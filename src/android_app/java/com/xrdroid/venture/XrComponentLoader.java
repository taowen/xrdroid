// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import com.android.dx.Code;
import com.android.dx.Comparison;
import com.android.dx.Label;
import com.android.dx.DexMaker;
import com.android.dx.Local;
import com.android.dx.TypeId;
import dalvik.system.InMemoryDexClassLoader;
import java.lang.reflect.Modifier;
import java.nio.ByteBuffer;
import java.util.HashMap;
import java.util.Map;

/** Android owns construction, attachment and lifecycle. Bind only the
 * component contexts and the framework callbacks used for private routing. */
final class XrComponentLoader {
    private static final Map<Class<?>, Class<?>> bindings = new HashMap<>();

    private static boolean overridable(Class<?> type, String method, Class<?>... args) {
        for (Class<?> c = type; c != null; c = c.getSuperclass()) {
            try {
                return !Modifier.isFinal(c.getDeclaredMethod(method, args).getModifiers());
            } catch (NoSuchMethodException ignored) {}
        }
        return false;
    }

    // A reused Activity bypasses AppComponentFactory.instantiateActivity.
    // Validate both framework entry points before forwarding to guest code.
    private static void guardNewIntent(DexMaker dex, TypeId<Object> guest,
                                       TypeId<Object> parent, Class<?>... parameters) {
        TypeId<?>[] types = new TypeId<?>[parameters.length];
        for (int i = 0; i < types.length; i++) types[i] = TypeId.get(parameters[i]);
        Code code = dex.declare(guest.getMethod(TypeId.VOID, "onNewIntent", types), Modifier.PUBLIC);
        Local<?>[] args = new Local<?>[types.length];
        for (int i = 0; i < types.length; i++) args[i] = code.getParameter(i, types[i]);
        Local<Intent> delivered = code.newLocal(TypeId.get(Intent.class));
        Local<Object> self = code.getThis(guest);
        Label done = new Label();
        code.invokeStatic(TypeId.get(XrComponentFactory.class).getMethod(TypeId.get(Intent.class), "deliver",
                TypeId.get(Activity.class), TypeId.get(Intent.class)), delivered, self, args[0]);
        code.compareZ(Comparison.EQ, done, delivered);
        args[0] = delivered;
        code.invokeSuper(parent.getMethod(TypeId.VOID, "onNewIntent", types), null, self, args);
        code.mark(done);
        code.returnVoid();
    }

    private static <T> void serviceCallback(DexMaker dex, TypeId<Object> guest, TypeId<Object> parent,
            Class<?> type, String method, TypeId<T> resultType, T rejected, Class<?>... parameters) {
        if (!overridable(type, method, parameters)) return;
        TypeId<?>[] types = new TypeId<?>[parameters.length];
        for (int i = 0; i < parameters.length; i++) types[i] = TypeId.get(parameters[i]);
        Code code = dex.declare(guest.getMethod(resultType, method, types), Modifier.PUBLIC);
        Local<?>[] args = new Local<?>[types.length];
        for (int i = 0; i < types.length; i++) args[i] = code.getParameter(i, types[i]);
        TypeId<Intent> intent = TypeId.get(Intent.class);
        Local<Intent> delivered = code.newLocal(intent);
        Local<T> result = resultType.equals(TypeId.VOID) ? null : code.newLocal(resultType);
        Local<Object> self = code.getThis(guest);
        boolean task = method.equals("onTaskRemoved");
        String delivery = task ? "deliverRemovedTask" : "deliverService";
        code.invokeStatic(TypeId.get(XrComponentFactory.class).getMethod(intent, delivery, intent),
                delivered, args[0]);
        // A null input is a legitimate sticky restart. A non-null envelope
        // rejected by the dispatcher must never become a sticky restart.
        Label forward = new Label();
        if (!task) code.compareZ(Comparison.EQ, forward, args[0]);
        code.compareZ(Comparison.NE, forward, delivered);
        if (result == null) code.returnVoid();
        else {
            code.loadConstant(result, rejected);
            code.returnValue(result);
        }
        code.mark(forward);
        args[0] = delivered;
        code.invokeSuper(parent.getMethod(resultType, method, types), result, self, args);
        if (result == null) code.returnVoid();
        else code.returnValue(result);
    }

    private static String loaderId(Class<?> type) {
        ClassLoader loader = type.getClassLoader();
        return loader == null ? "boot" : loader.getClass().getSimpleName() + "@"
                + Integer.toHexString(System.identityHashCode(loader));
    }

    private static Class<?> record(Class<?> target, Class<?> actual, String outcome) {
        Class<?> parent = target.getSuperclass();
        String message = "Binding " + outcome + " target=" + target.getName() + " loader=" + loaderId(target)
                + " parent=" + parent.getName() + "@" + loaderId(parent)
                + " actual=" + actual.getName() + " loader=" + loaderId(actual)
                + " " + XrComponentFactory.trace();
        if (target == actual) android.util.Log.w("XrGame", message);
        else android.util.Log.i("XrGame", message);
        bindings.put(target, actual);
        return actual;
    }

    static synchronized Class<?> bind(Class<?> type) throws ClassNotFoundException {
        Class<?> cached = bindings.get(type);
        if (cached != null) return cached;
        try { type.getConstructor(); }
        catch (NoSuchMethodException e) { throw new ClassNotFoundException("Missing public constructor: " + type, e); }
        // For member classes getModifiers() reflects the InnerClass annotation,
        // which can still say final after the private image changed class_def.
        // ART checks the actual class flags when linking the generated subclass.
        // A final class_def in the original APK may have been rewritten for
        // the private image; let ART link the generated subclass and only fall
        // back to the original class if the linker rejects it.
        boolean reportedFinal = Modifier.isFinal(type.getModifiers());
        boolean activity = Activity.class.isAssignableFrom(type);
        String method = "startActivityForResult";
        boolean navigation = activity && overridable(type, method, Intent.class, int.class, Bundle.class);
        boolean attachBase = overridable(type, "attachBaseContext", Context.class);
        boolean application = Application.class.isAssignableFrom(type) && overridable(type, "getBaseContext");
        boolean receiver = BroadcastReceiver.class.isAssignableFrom(type)
                && overridable(type, "onReceive", Context.class, Intent.class);
        if ((!attachBase && !receiver) || (activity && !navigation))
            android.util.Log.w("XrGame", "Limited binding " + type + " context=" + attachBase + " navigation=" + navigation);
        boolean newIntent = activity && overridable(type, "onNewIntent", Intent.class);
        boolean newIntentWithCaller = activity && android.os.Build.VERSION.SDK_INT >= 35
                && overridable(type, "onNewIntent", Intent.class, android.app.ComponentCaller.class);
        if (!application && !receiver && !navigation && !attachBase && !newIntent && !newIntentWithCaller
                && !android.app.Service.class.isAssignableFrom(type))
            return record(type, type, "fallback:no-overridable-callback");
        String name = "com.xrdroid.venture.guest.Bound" + bindings.size();
        DexMaker dex = new DexMaker();
        TypeId<Object> guest = TypeId.get("L" + name.replace('.', '/') + ";");
        TypeId<Object> parent = TypeId.get("L" + type.getName().replace('.', '/') + ";");
        dex.declare(guest, "BoundComponent.java", Modifier.PUBLIC, parent);
        Code init = dex.declare(guest.getConstructor(), Modifier.PUBLIC);
        init.invokeDirect(parent.getConstructor(), null, init.getThis(guest));
        init.returnVoid();

        TypeId<XrComponentFactory> factory = TypeId.get(XrComponentFactory.class);
        if (application) {
            TypeId<Context> context = TypeId.get(Context.class);
            Code base = dex.declare(guest.getMethod(context, "getBaseContext"), Modifier.PUBLIC);
            Local<Context> original = base.newLocal(context);
            Local<Context> unwrapped = base.newLocal(context);
            base.invokeSuper(parent.getMethod(context, "getBaseContext"), original, base.getThis(guest));
            base.invokeStatic(factory.getMethod(context, "applicationBase", context), unwrapped, original);
            base.returnValue(unwrapped);
        }
        if (receiver) {
            // Keep the real receiver instance and its Android PendingResult.
            // Wrap the restricted receiver context, never the unrestricted app.
            TypeId<Context> context = TypeId.get(Context.class);
            TypeId<Intent> intent = TypeId.get(Intent.class);
            Code receive = dex.declare(guest.getMethod(TypeId.VOID, "onReceive", context, intent), Modifier.PUBLIC);
            Local<Context> wrapped = receive.newLocal(context);
            receive.invokeStatic(factory.getMethod(context, "receiverContext", context), wrapped,
                    receive.getParameter(0, context));
            receive.invokeSuper(parent.getMethod(TypeId.VOID, "onReceive", context, intent), null,
                    receive.getThis(guest), wrapped, receive.getParameter(1, intent));
            receive.returnVoid();
        }
        if (android.app.Service.class.isAssignableFrom(type)) {
            serviceCallback(dex, guest, parent, type, "onStartCommand", TypeId.INT,
                    android.app.Service.START_NOT_STICKY, Intent.class, int.class, int.class);
            serviceCallback(dex, guest, parent, type, "onBind", TypeId.get(android.os.IBinder.class), null, Intent.class);
            serviceCallback(dex, guest, parent, type, "onUnbind", TypeId.BOOLEAN, false, Intent.class);
            serviceCallback(dex, guest, parent, type, "onRebind", TypeId.VOID, null, Intent.class);
            serviceCallback(dex, guest, parent, type, "onTaskRemoved", TypeId.VOID, null, Intent.class);
        }
        if (navigation) {
            TypeId<Intent> intent = TypeId.get(Intent.class);
            TypeId<Bundle> bundle = TypeId.get(Bundle.class);
            Code start = dex.declare(guest.getMethod(TypeId.VOID, method, intent, TypeId.INT, bundle), Modifier.PUBLIC);
            Local<Intent> routed = start.newLocal(intent);
            // Register request ownership before Android starts the target;
            // helper ignores negative request codes.
            start.invokeStatic(factory.getMethod(TypeId.VOID, "trackActivityRequest",
                    TypeId.get(Object.class), TypeId.INT), null,
                    start.getThis(guest), start.getParameter(1, TypeId.INT));
            start.invokeStatic(factory.getMethod(intent, "route", intent), routed, start.getParameter(0, intent));
            start.invokeSuper(parent.getMethod(TypeId.VOID, method, intent, TypeId.INT, bundle), null,
                              start.getThis(guest), routed, start.getParameter(1, TypeId.INT), start.getParameter(2, bundle));
            start.returnVoid();
        }
        if (activity && overridable(type, "onActivityResult", int.class, int.class, Intent.class)) {
            TypeId<Intent> intent = TypeId.get(Intent.class);
            Code result = dex.declare(guest.getMethod(TypeId.VOID, "onActivityResult",
                    TypeId.INT, TypeId.INT, intent), Modifier.PUBLIC);
            Local<Boolean> accepted = result.newLocal(TypeId.BOOLEAN);
            result.invokeStatic(factory.getMethod(TypeId.BOOLEAN, "acceptActivityResult",
                    TypeId.get(Object.class), TypeId.INT), accepted,
                    result.getThis(guest), result.getParameter(0, TypeId.INT));
            Label drop = new Label();
            result.compareZ(Comparison.EQ, drop, accepted);
            result.invokeSuper(parent.getMethod(TypeId.VOID, "onActivityResult",
                    TypeId.INT, TypeId.INT, intent), null,
                    result.getThis(guest), result.getParameter(0, TypeId.INT),
                    result.getParameter(1, TypeId.INT), result.getParameter(2, intent));
            result.mark(drop);
            result.returnVoid();
        }
        if (newIntent) guardNewIntent(dex, guest, parent, Intent.class);
        if (newIntentWithCaller)
            guardNewIntent(dex, guest, parent, Intent.class, android.app.ComponentCaller.class);
        if (attachBase) {
            method = "attachBaseContext";
            TypeId<Context> context = TypeId.get(Context.class);
            Code attach = dex.declare(guest.getMethod(TypeId.VOID, method, context), Modifier.PUBLIC);
            Local<Context> wrapped = attach.newLocal(context);
            attach.invokeStatic(factory.getMethod(context, "guestContext", context), wrapped, attach.getParameter(0, context));
            attach.invokeSuper(parent.getMethod(TypeId.VOID, method, context), null, attach.getThis(guest), wrapped);
            attach.returnVoid();
        }
        // Framework components such as NativeActivity are defined by the boot
        // loader, which cannot resolve the guest context bridge.
        ClassLoader parentLoader = type.getClassLoader();
        if (parentLoader == Activity.class.getClassLoader()) parentLoader = XrComponentFactory.class.getClassLoader();
        ClassLoader loader = new InMemoryDexClassLoader(ByteBuffer.wrap(dex.generate()), parentLoader);
        Class<?> bound;
        try {
            bound = loader.loadClass(name);
        } catch (IncompatibleClassChangeError e) {
            if (!reportedFinal) throw e;
            android.util.Log.w("XrGame", "Cannot subclass final component " + type, e);
            return record(type, type, "fallback:final-linkage");
        }
        if (bound.getSuperclass() != type || bound.getClassLoader() != loader)
            throw new ClassNotFoundException("Unexpected generated component identity: " + name);
        return record(type, bound, "subclass");
    }
}
