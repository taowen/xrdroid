// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import com.android.dx.Code;
import com.android.dx.DexMaker;
import com.android.dx.Local;
import com.android.dx.TypeId;
import dalvik.system.InMemoryDexClassLoader;
import java.lang.reflect.Modifier;
import java.nio.ByteBuffer;
import java.util.HashMap;
import java.util.Map;

/** Android owns construction, attachment and lifecycle. Bind only the
 * component base context and the public Activity navigation callback. */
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

    static synchronized Class<?> bind(Class<?> type) throws ClassNotFoundException {
        Class<?> cached = bindings.get(type);
        if (cached != null) return cached;
        try { type.getConstructor(); }
        catch (NoSuchMethodException e) { throw new ClassNotFoundException("Missing public constructor: " + type, e); }
        if (Modifier.isFinal(type.getModifiers())) {
            android.util.Log.w("XrGame", "Framework-only binding for final component " + type);
            bindings.put(type, type);
            return type;
        }
        boolean activity = Activity.class.isAssignableFrom(type);
        String method = "startActivityForResult";
        boolean navigation = activity && overridable(type, method, Intent.class, int.class, Bundle.class);
        boolean attachBase = overridable(type, "attachBaseContext", Context.class);
        if (!attachBase || (activity && !navigation))
            android.util.Log.w("XrGame", "Limited binding " + type + " context=" + attachBase + " navigation=" + navigation);
        if (!navigation && !attachBase) return type;
        String name = "com.xrdroid.venture.guest.Bound" + bindings.size();
        DexMaker dex = new DexMaker();
        TypeId<Object> guest = TypeId.get("L" + name.replace('.', '/') + ";");
        TypeId<Object> parent = TypeId.get("L" + type.getName().replace('.', '/') + ";");
        dex.declare(guest, "BoundComponent.java", Modifier.PUBLIC, parent);
        Code init = dex.declare(guest.getConstructor(), Modifier.PUBLIC);
        init.invokeDirect(parent.getConstructor(), null, init.getThis(guest));
        init.returnVoid();

        TypeId<XrComponentFactory> factory = TypeId.get(XrComponentFactory.class);
        if (navigation) {
            TypeId<Intent> intent = TypeId.get(Intent.class);
            TypeId<Bundle> bundle = TypeId.get(Bundle.class);
            Code start = dex.declare(guest.getMethod(TypeId.VOID, method, intent, TypeId.INT, bundle), Modifier.PUBLIC);
            Local<Intent> routed = start.newLocal(intent);
            start.invokeStatic(factory.getMethod(intent, "route", intent), routed, start.getParameter(0, intent));
            start.invokeSuper(parent.getMethod(TypeId.VOID, method, intent, TypeId.INT, bundle), null,
                              start.getThis(guest), routed, start.getParameter(1, TypeId.INT), start.getParameter(2, bundle));
            start.returnVoid();
        }
        if (attachBase) {
            method = "attachBaseContext";
            TypeId<Context> context = TypeId.get(Context.class);
            Code attach = dex.declare(guest.getMethod(TypeId.VOID, method, context), Modifier.PUBLIC);
            Local<Context> wrapped = attach.newLocal(context);
            attach.invokeStatic(factory.getMethod(context, "guestContext", context), wrapped, attach.getParameter(0, context));
            attach.invokeSuper(parent.getMethod(TypeId.VOID, method, context), null, attach.getThis(guest), wrapped);
            attach.returnVoid();
        }
        ClassLoader loader = new InMemoryDexClassLoader(ByteBuffer.wrap(dex.generate()), type.getClassLoader());
        Class<?> bound = loader.loadClass(name);
        bindings.put(type, bound);
        return bound;
    }
}
