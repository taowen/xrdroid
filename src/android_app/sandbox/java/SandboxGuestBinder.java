// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.ProviderInfo;
import android.content.res.Configuration;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Message;
import android.os.Process;
import android.util.Log;
import dalvik.system.BaseDexClassLoader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.Security;
import java.util.Arrays;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * Meta framework DEX fallback and ActivityThread.handleBindApplication helpers.
 * Split out of SandboxRuntime.java.
 */
final class SandboxGuestBinder {
    private static final String TAG = "XRdroid";

    private SandboxGuestBinder() {}

    // Supply Horizon/Oculus framework DEX shims (assets/game/meta/*.dex) as a
    // single read-only JAR (required by API 34+ DCL rules).
    static File prepareMetaFrameworkJar(Context appCtx) {
        try {
            String[] names = appCtx.getAssets().list("game/meta");
            if (names == null || names.length == 0) return null;
            Arrays.sort(names);
            File dir = new File(appCtx.getDataDir(), "files/virtual/meta-dex");
            Files.createDirectories(dir.toPath());
            File jar = new File(dir, "meta-framework.jar");
            long hostStamp = new File(appCtx.getPackageCodePath()).lastModified();
            if (!jar.isFile() || jar.length() == 0 || jar.lastModified() < hostStamp) {
                File temp = File.createTempFile("meta-framework-", ".tmp", dir);
                try {
                    try (ZipOutputStream zos = new ZipOutputStream(new FileOutputStream(temp))) {
                        int idx = 1;
                        byte[] buf = new byte[16384];
                        for (String name : names) {
                            if (!name.endsWith(".dex")) continue;
                            String entryName = idx == 1 ? "classes.dex" : ("classes" + idx + ".dex");
                            ++idx;
                            ZipEntry ze = new ZipEntry(entryName);
                            zos.putNextEntry(ze);
                            try (InputStream in = appCtx.getAssets().open("game/meta/" + name)) {
                                int n;
                                while ((n = in.read(buf)) != -1) zos.write(buf, 0, n);
                            }
                            zos.closeEntry();
                        }
                    }
                    if (!temp.setReadOnly()) {
                        Log.w(TAG, "Could not seal meta-framework.jar");
                    }
                    Files.move(temp.toPath(), jar.toPath(),
                            StandardCopyOption.ATOMIC_MOVE,
                            StandardCopyOption.REPLACE_EXISTING);
                } finally {
                    Files.deleteIfExists(temp.toPath());
                }
            }
            return jar;
        } catch (Throwable t) {
            Log.w(TAG, "Meta framework JAR fallback unavailable: " + t.getMessage());
            return null;
        }
    }

    // Native engine threads with no Java frame (e.g. libMetaXRAudioUnity.so)
    // resolve JNI FindClass calls against ClassLoader.getSystemClassLoader().
    // Append a filtered fallback loader after guest/device classes so real
    // implementations always win (mirrors arctrl QuestPlatformSupplements.kt).
    static void installMetaFrameworkFallback(ClassLoader target, final ClassLoader metaLoader) {
        if (!(target instanceof BaseDexClassLoader)) return;
        try {
            Field field = BaseDexClassLoader.class.getDeclaredField("sharedLibraryLoadersAfter");
            field.setAccessible(true);
            ClassLoader[] existing = (ClassLoader[]) field.get(target);
            int len = existing == null ? 0 : existing.length;
            ClassLoader[] updated = new ClassLoader[len + 1];
            if (len > 0) System.arraycopy(existing, 0, updated, 0, len);
            updated[len] = new ClassLoader(null) {
                @Override protected Class<?> loadClass(String name, boolean resolve)
                        throws ClassNotFoundException {
                    if (!name.startsWith("com.oculus.os.")
                            && !name.startsWith("horizonos.")
                            && !name.startsWith("metavr.os.")) {
                        throw new ClassNotFoundException(name);
                    }
                    return metaLoader.loadClass(name);
                }
            };
            field.set(target, updated);
        } catch (Throwable t) {
            Log.w(TAG, "Could not install meta fallback on " + target.getClass().getName()
                    + ": " + t.getMessage());
        }
    }

    static void invokeBindApplication(Object at, PackageInfo guestInfo, Object loadedApk,
                                      Object compat, StubActivity host)
            throws ReflectiveOperationException {
        try {
            Security.removeProvider("AndroidNSSP");
        } catch (Throwable ignored) {
        }
        Class<?> bindCls = Class.forName("android.app.ActivityThread$AppBindData");
        Constructor<?> ctor = bindCls.getDeclaredConstructor();
        ctor.setAccessible(true);
        Object bindData = ctor.newInstance();
        String pkg = guestInfo.packageName;
        Configuration cfg = new Configuration(host.getResources().getConfiguration());
        List<ProviderInfo> providers = SandboxPackageStore.providersForMainProcess();
        setField(bindData, "appInfo", guestInfo.applicationInfo);
        setField(bindData, "info", loadedApk);
        setField(bindData, "processName", pkg);
        setField(bindData, "providers", providers);
        setField(bindData, "compatInfo", compat);
        setField(bindData, "config", cfg);
        long[] emptyChanges = new long[0];
        setOptionalField(bindData, "disabledCompatChanges", emptyChanges);
        setOptionalField(bindData, "mLoggableCompatChanges", emptyChanges);

        try {
            Method setArgV0 = Process.class.getMethod("setArgV0", String.class);
            setArgV0.invoke(null, pkg);
        } catch (Throwable ignored) {
        }

        Field mHF = at.getClass().getDeclaredField("mH");
        mHF.setAccessible(true);
        Handler mH = (Handler) mHF.get(at);
        int bindWhat = 110; // ActivityThread.H.BIND_APPLICATION
        try {
            Field whatF = mH.getClass().getDeclaredField("BIND_APPLICATION");
            whatF.setAccessible(true);
            bindWhat = whatF.getInt(null);
        } catch (NoSuchFieldException ignored) {
        }
        if (Build.VERSION.SDK_INT > 32) {
            try {
                Class<?> tsCls = Class.forName("android.net.TrafficStats");
                try {
                    Field initF = tsCls.getDeclaredField("sInitialized");
                    initF.setAccessible(true);
                    initF.setBoolean(null, false);
                } catch (NoSuchFieldException ignored) {
                    Field svcF = tsCls.getDeclaredField("sStatsService");
                    svcF.setAccessible(true);
                    svcF.set(null, null);
                }
            } catch (Throwable ignored) {
            }
        }

        Message msg = Message.obtain();
        msg.what = bindWhat;
        msg.obj = bindData;
        mH.handleMessage(msg);
        msg.recycle();
        Log.i(TAG, "handleBindApplication completed for " + pkg
                + " (providers=" + providers.size() + ")");
    }

    static IBinder readActivityToken(StubActivity host) {
        try {
            Method m = android.app.Activity.class.getMethod("getActivityToken");
            Object t = m.invoke(host);
            return t instanceof IBinder ? (IBinder) t : null;
        } catch (Throwable ignored) {
            return null;
        }
    }

    static void setField(Object target, String name, Object value)
            throws ReflectiveOperationException {
        for (Class<?> c = target.getClass(); c != null; c = c.getSuperclass()) {
            try {
                Field f = c.getDeclaredField(name);
                f.setAccessible(true);
                f.set(target, value);
                return;
            } catch (NoSuchFieldException ignored) {
            }
        }
        throw new NoSuchFieldException(target.getClass().getName() + "." + name);
    }

    static void setOptionalField(Object target, String name, Object value) {
        for (Class<?> c = target.getClass(); c != null; c = c.getSuperclass()) {
            try {
                Field f = c.getDeclaredField(name);
                f.setAccessible(true);
                f.set(target, value);
                return;
            } catch (NoSuchFieldException ignored) {
            } catch (Throwable t) {
                return;
            }
        }
    }
}
