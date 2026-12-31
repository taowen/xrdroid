// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.ProviderInfo;
import android.content.res.Configuration;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Message;
import android.os.Process;
import android.util.Log;
import dalvik.system.PathClassLoader;
import java.io.File;
import java.io.IOException;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.Security;
import java.util.List;

/**
 * Sanbuff-faithful guest bootstrap (vdesk_bootstrap.c + vdesk_app_bind.c +
 * vdesk_nssp_split.c):
 *  1) Pure seccomp-bpf filesystem & /proc/self/cmdline virtualization.
 *  2) Native libbinder_ndk AIBinder proxies (zero Java reflect Proxy).
 *  3) Real guest LoadedApk + AppBindData + ActivityThread.handleBindApplication.
 *  4) Single PathClassLoader shared by OpenXR, Meta Platform, and guest code.
 */
final class SandboxRuntime {
    private static final String TAG = "XRdroid";
    private static boolean sStarted;

    // Native seccomp-bpf exports (seccomp.c).
    static native void installGuestFilter();
    static native void registerSaveDirectory(String host, String guest);
    static native void registerPathPrefix(String from, String to, boolean skipVenture);
    static native void registerExactFile(String from, String to);
    static native void registerExpansion(String marker, String source);
    static native void mountArchive(String hostApk, String guestApk, int[] readers, boolean mapApk);
    static native void reportArchive();

    private SandboxRuntime() {}

    private static final class GuestClassLoader extends PathClassLoader {
        private final String entryLib;
        private final File entryFile;

        GuestClassLoader(String dexPath, String libraryPath, ClassLoader parent,
                         String entryLib, File entryFile) {
            super(dexPath, libraryPath, parent);
            this.entryLib = (entryLib != null && !entryLib.isEmpty()) ? entryLib : "main";
            this.entryFile = entryFile;
        }

        @Override public String findLibrary(String name) {
            String actual = "guest_entry".equals(name) ? entryLib : name;
            if (GuestArchive.excludedLibrary(actual)) {
                Log.w(TAG, "Rejected guest library " + actual);
                throw new UnsatisfiedLinkError(System.mapLibraryName(actual));
            }
            if (entryFile != null && entryFile.isFile()
                    && ("guest_entry".equals(name) || name.equals(entryLib))) {
                return entryFile.getPath();
            }
            return super.findLibrary(actual);
        }
    }

    static synchronized void startGuest(StubActivity host) {
        if (sStarted) return;
        sStarted = true;
        Context appCtx = host.getApplicationContext();
        String hostPkg = host.getPackageName();
        ApplicationInfo hostAi = appCtx.getApplicationInfo();
        IBinder hostToken = readActivityToken(host);

        File buildDir = GameStore.active(new File(hostAi.dataDir, "files"));
        File guestApk = new File(buildDir, "base.apk");
        String guestPkg = buildDir.getParentFile().getName();
        String buildKey = guestPkg + "/" + buildDir.getName();

        System.loadLibrary("xrdroid_seccomp");
        SandboxCompat.nativeEnableHiddenApiExemptions();
        installGuestFilter();
        SandboxCompat.nativeNormalizeTargetLibs(guestApk.getPath(), buildDir.getPath());

        XrGuestLayout layout;
        try {
            layout = new XrGuestLayout(appCtx, guestPkg);
        } catch (IOException e) {
            throw new IllegalStateException("Cannot prepare guest storage layout", e);
        }

        // 1) Pure seccomp-bpf virtual filesystem + /proc/self/cmdline redirection.
        mountVirtualFilesystem(appCtx, buildDir, guestApk, guestPkg, layout);

        // 2) Guest PackageInfo (with real signing certs) + PICO OS AppSpatialConfig inheritance.
        PackageInfo guestInfo = SandboxPackageStore.load(appCtx, buildDir, guestApk);
        SandboxCompat.nativeInheritHostAppInfo(hostAi, guestInfo.applicationInfo);

        // 3) Native libbinder_ndk AIBinder proxies (zero Java reflect Proxy).
        SandboxLifecycle.attachHost(host, hostToken);
        SandboxBinderBridge.install(appCtx, guestPkg, hostPkg, hostToken);
        SandboxCompat.nativeClearSettingsCaches();
        SandboxCompat.nativeInstallAudioHooks();

        // 4) Pre-create genuine guest LoadedApk + single shared PathClassLoader.
        ClassLoader guestLoader;
        try {
            Object at = Class.forName("android.app.ActivityThread")
                    .getMethod("currentActivityThread").invoke(null);
            Object compat = defaultCompatInfo();
            Method getPkgNoCheck = at.getClass().getMethod("getPackageInfoNoCheck",
                    ApplicationInfo.class, Class.forName("android.content.res.CompatibilityInfo"));
            Object loadedApk = getPkgNoCheck.invoke(at, guestInfo.applicationInfo, compat);
            if (loadedApk == null) {
                throw new IllegalStateException("getPackageInfoNoCheck returned null");
            }
            String dexPath = guestApk.getPath() + File.pathSeparator + hostAi.sourceDir;
            String libPath = hostAi.nativeLibraryDir + File.pathSeparator + buildDir.getPath()
                    + File.pathSeparator + guestApk.getPath() + "!/lib/arm64-v8a";
            ClassLoader boot = Object.class.getClassLoader();
            File entrySo = new File(buildDir, "entry.so");
            guestLoader = new GuestClassLoader(
                    dexPath, libPath, boot, SandboxPackageStore.nativeLibName(), entrySo);
            setField(loadedApk, "mClassLoader", guestLoader);
            setField(loadedApk, "mDefaultClassLoader", guestLoader);

            String factoryName = guestInfo.applicationInfo.appComponentFactory;
            if (factoryName != null && !factoryName.isEmpty()) {
                try {
                    Object factory = guestLoader.loadClass(factoryName).getDeclaredConstructor().newInstance();
                    setField(loadedApk, "mAppComponentFactory", factory);
                } catch (Throwable t) {
                    Log.w(TAG, "Guest AppComponentFactory unavailable: " + factoryName, t);
                }
            }

            // 5) Attach Venture OpenXR & Meta Platform inside the guest's single linker namespace.
            String extFiles = layout.externalFiles != null ? layout.externalFiles.getPath() : null;
            File hostObb = appCtx.getObbDir();
            if (hostObb != null && !hostObb.isDirectory()) hostObb.mkdirs();
            String obbDir = hostObb != null
                    ? hostObb.getPath()
                    : (layout.obb != null ? layout.obb.getPath() : null);
            Class<?> initCls = guestLoader.loadClass("com.xrdroid.sandbox.GuestPlatformInit");
            Method attachM = initCls.getMethod("attachInGuestLoader",
                    Context.class, String.class, String.class,
                    String.class, String.class, String.class);
            attachM.invoke(null, appCtx, layout.files.getPath(), layout.cache.getPath(),
                    extFiles, obbDir, buildKey);

            // 6) Dispatch real ActivityThread.handleBindApplication (BIND_APPLICATION).
            invokeBindApplication(at, guestInfo, loadedApk, compat, host);
        } catch (Throwable t) {
            throw new IllegalStateException("Guest BIND_APPLICATION failed for " + guestPkg, t);
        }

        // 7) Launch guest's main Activity (DEX or NativeActivity) via ClientTransaction.
        String mainActivity = SandboxPackageStore.primaryActivity();
        if (mainActivity == null || mainActivity.isEmpty()) {
            throw new IllegalStateException("Missing main Activity for " + guestPkg);
        }
        Log.i(TAG, "Starting Sanbuff-virtualized guest " + guestPkg + "/" + mainActivity);
        SandboxLifecycle.launchMainActivity(guestPkg, mainActivity);
        PhotonMedia.attachIfNeeded(appCtx, guestPkg, guestLoader);
    }

    private static void mountVirtualFilesystem(Context appCtx, File buildDir, File guestApk,
                                               String guestPkg, XrGuestLayout layout) {
        File hostFiles = appCtx.getFilesDir();
        if (!hostFiles.isDirectory()) hostFiles.mkdirs();
        registerSaveDirectory(hostFiles.getPath(), layout.files.getPath());
        registerOptionalDir(appCtx.getCacheDir(), layout.cache);
        File hostExtFiles = appCtx.getExternalFilesDir(null);
        File hostExtCache = appCtx.getExternalCacheDir();
        registerOptionalDir(hostExtFiles, layout.externalFiles);
        registerOptionalDir(hostExtCache, layout.externalCache);

        registerOptionalPrefix("/data/data/" + guestPkg, layout.root, false);
        registerOptionalPrefix("/data/user/0/" + guestPkg, layout.root, false);
        registerOptionalPrefix("/data/user_de/0/" + guestPkg, layout.root, false);
        registerOptionalPrefix("/data/app/" + guestPkg, buildDir, false);
        if (layout.externalFiles != null) {
            registerOptionalPrefix("/storage/emulated/0/Android/data/" + guestPkg + "/files",
                    layout.externalFiles, false);
            registerOptionalPrefix("/sdcard/Android/data/" + guestPkg + "/files",
                    layout.externalFiles, false);
        }
        if (layout.externalCache != null) {
            registerOptionalPrefix("/storage/emulated/0/Android/data/" + guestPkg + "/cache",
                    layout.externalCache, false);
            registerOptionalPrefix("/sdcard/Android/data/" + guestPkg + "/cache",
                    layout.externalCache, false);
        }
        if (layout.obb != null) {
            registerOptionalPrefix("/storage/emulated/0/Android/obb/" + guestPkg, layout.obb, false);
            registerOptionalPrefix("/sdcard/Android/obb/" + guestPkg, layout.obb, false);
        }

        // Redirect /proc/self/cmdline and /proc/<pid>/cmdline -> .cmdline.<pid>.
        try {
            File cmdFile = new File(layout.tmpDir, ".cmdline." + Process.myPid());
            byte[] cmdBytes = (guestPkg + "\0").getBytes(StandardCharsets.UTF_8);
            Files.write(cmdFile.toPath(), cmdBytes);
            registerExactFile("/proc/self/cmdline", cmdFile.getPath());
            registerExactFile("/proc/" + Process.myPid() + "/cmdline", cmdFile.getPath());
        } catch (IOException e) {
            Log.w(TAG, "Cannot prepare virtual cmdline: " + e.getMessage());
        }

        // Register real guest-named OBB markers inside layout.obb.
        File index = new File(buildDir, "expansions");
        if (index.isFile() && layout.obb != null) {
            try {
                for (String path : Files.readAllLines(index.toPath())) {
                    File source = new File(path);
                    if (!source.isAbsolute() || !source.getName().endsWith(".obb")) continue;
                    File marker = new File(layout.obb, source.getName());
                    if (marker.isFile()) registerExpansion(marker.getPath(), path);
                }
            } catch (IOException e) {
                throw new IllegalStateException("Cannot prepare OBB view", e);
            }
        }

        // Mount seccomp-bpf filter (do NOT mask host Venture APK — guest reads its own guestApk).
        mountArchive(appCtx.getPackageCodePath(), guestApk.getPath(), new int[0], false);
    }

    private static void registerOptionalDir(File hostDir, File guestDir) {
        if (hostDir == null || guestDir == null) return;
        if (!hostDir.isDirectory()) hostDir.mkdirs();
        if (!guestDir.isDirectory()) guestDir.mkdirs();
        String hp = hostDir.getPath();
        String gp = guestDir.getPath();
        if (hp.equals(gp)) return;
        try {
            registerSaveDirectory(hp, gp);
            if (hp.startsWith("/storage/emulated/0/")) {
                registerPathPrefix("/sdcard/" + hp.substring("/storage/emulated/0/".length()),
                        gp, true);
            }
        } catch (IllegalStateException e) {
            Log.w(TAG, "Optional save dir skipped " + hp + ": " + e.getMessage());
        }
    }

    private static void registerOptionalPrefix(String from, File to, boolean skipVenture) {
        if (from == null || to == null) return;
        if (!to.isDirectory()) to.mkdirs();
        try {
            registerPathPrefix(from, to.getPath(), skipVenture);
        } catch (IllegalStateException e) {
            Log.w(TAG, "Optional prefix skipped " + from + ": " + e.getMessage());
        }
    }

    private static void invokeBindApplication(Object at, PackageInfo guestInfo, Object loadedApk,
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

    private static IBinder readActivityToken(StubActivity host) {
        try {
            Method m = android.app.Activity.class.getMethod("getActivityToken");
            Object t = m.invoke(host);
            return t instanceof IBinder ? (IBinder) t : null;
        } catch (Throwable ignored) {
            return null;
        }
    }

    private static Object defaultCompatInfo() throws ReflectiveOperationException {
        Class<?> compatCls = Class.forName("android.content.res.CompatibilityInfo");
        Field def = compatCls.getDeclaredField("DEFAULT_COMPATIBILITY_INFO");
        def.setAccessible(true);
        return def.get(null);
    }

    private static void setField(Object target, String name, Object value)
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

    private static void setOptionalField(Object target, String name, Object value) {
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
