// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.os.IBinder;
import android.os.Process;
import android.util.Log;
import dalvik.system.BaseDexClassLoader;
import dalvik.system.PathClassLoader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Collection;
import java.util.Collections;
import java.util.Map;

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
    private static String sHostPackage;

    // Native seccomp-bpf exports (seccomp.c).
    static native void installGuestFilter();
    static native void registerSaveDirectory(String host, String guest);
    static native void registerPathPrefix(String from, String to, boolean skipVenture);
    static native void registerExactFile(String from, String to);
    static native void registerReadOnlyPrefix(String path);
    static native void registerExpansion(String marker, String source);
    static native void registerExpansionFd(String marker, int fd);
    static native void registerLinkerRedirect(String guestSo, String hostShim);
    static native void mountVirtualFs();
    static native void reportVirtualFs();

    private SandboxRuntime() {}

    static synchronized boolean isStarted() { return sStarted; }

    static String hostPackage() { return sHostPackage; }

    static synchronized void startGuest(StubActivity host) {
        if (sStarted) return;
        sStarted = true;
        IBinder hostToken = SandboxGuestBinder.readActivityToken(host);
        ClassLoader guestLoader = bootstrapGuestProcess(host, host, hostToken, host.isVrMode(), null, true);

        // 7) Launch guest's main Activity (DEX or NativeActivity) via ClientTransaction.
        String guestPkg = SandboxPackageStore.guestPackage();
        String mainActivity = SandboxPackageStore.primaryActivity();
        if (mainActivity == null || mainActivity.isEmpty()) {
            throw new IllegalStateException("Missing main Activity for " + guestPkg);
        }
        Log.i(TAG, "Starting Sanbuff-virtualized guest " + guestPkg + "/" + mainActivity);
        SandboxLifecycle.launchMainActivity(guestPkg, mainActivity);
        PhotonMedia.attachIfNeeded(host.getApplicationContext(), guestPkg, guestLoader);
    }

    static synchronized void startGuestChildProcess(Context serviceCtx, String targetProcessName) {
        if (sStarted) return;
        sStarted = true;
        bootstrapGuestProcess(serviceCtx, null, null, false, targetProcessName, false);
        Log.i(TAG, "Started sandboxed guest child process " + targetProcessName);
    }

    private static ClassLoader bootstrapGuestProcess(Context hostCtx, StubActivity hostActivity,
                                                     IBinder hostToken, boolean vrMode,
                                                     String targetProcessName, boolean isMainProcess) {
        Context appCtx = hostCtx.getApplicationContext();
        String hostPkg = hostCtx.getPackageName();
        sHostPackage = hostPkg;
        ApplicationInfo hostAi = appCtx.getApplicationInfo();

        File buildDir = GameStore.active(new File(hostAi.dataDir, "files"));
        File guestApk = new File(buildDir, "base.apk");
        String guestPkg = buildDir.getParentFile().getName();
        String buildKey = guestPkg + "/" + buildDir.getName();
        String effectiveProc = (targetProcessName != null && !targetProcessName.isEmpty())
                ? targetProcessName : guestPkg;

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
        mountVirtualFilesystem(appCtx, buildDir, guestApk, guestPkg, effectiveProc, layout);

        // 2) Guest PackageInfo (with real signing certs) + PICO OS AppSpatialConfig inheritance.
        PackageInfo guestInfo = SandboxPackageStore.load(appCtx, buildDir, guestApk, vrMode);
        SandboxCompat.nativeInheritHostAppInfo(hostAi, guestInfo.applicationInfo);

        // 3) Native libbinder_ndk AIBinder proxies (zero Java reflect Proxy).
        if (hostActivity != null) {
            SandboxHostCoordinator.attachHost(hostActivity, hostToken);
        }
        SandboxBinderBridge.install(appCtx, guestPkg, hostPkg, hostToken);
        SandboxCompat.nativeClearSettingsCaches();
        SandboxCompat.nativeInstallAudioHooks();

        // 4) Pre-create genuine guest LoadedApk and use Android's real PathClassLoader.
        ClassLoader guestLoader;
        try {
            Object at = Class.forName("android.app.ActivityThread")
                    .getMethod("currentActivityThread").invoke(null);
            Object compat = SandboxTransactions.defaultCompatInfo();
            Method getPkgNoCheck = at.getClass().getMethod("getPackageInfoNoCheck",
                    ApplicationInfo.class, Class.forName("android.content.res.CompatibilityInfo"));
            Object loadedApk = getPkgNoCheck.invoke(at, guestInfo.applicationInfo, compat);
            if (loadedApk == null) {
                throw new IllegalStateException("getPackageInfoNoCheck returned null");
            }
            guestLoader = (ClassLoader) loadedApk.getClass().getMethod("getClassLoader").invoke(loadedApk);
            if (guestLoader == null) {
                throw new IllegalStateException("LoadedApk.getClassLoader() returned null");
            }
            Log.i(TAG, "Guest LoadedApk classLoader=" + guestLoader.getClass().getName()
                    + " sharedJars=" + SandboxPackageStore.sharedLibraryCount());
            if (guestLoader instanceof BaseDexClassLoader) {
                try {
                    Method addDexPath = BaseDexClassLoader.class.getMethod("addDexPath", String.class);
                    addDexPath.invoke(guestLoader, hostAi.sourceDir);
                } catch (Throwable t) {
                    Log.w(TAG, "BaseDexClassLoader.addDexPath(hostApk) failed", t);
                    throw t;
                }
                try {
                    Method addNativePath = BaseDexClassLoader.class.getMethod("addNativePath", Collection.class);
                    addNativePath.invoke(guestLoader, Collections.singletonList(hostAi.nativeLibraryDir));
                } catch (Throwable t) {
                    Log.w(TAG, "BaseDexClassLoader.addNativePath(hostLibDir) skipped: " + t.getMessage());
                }
            }
            ClassLoader boot = Object.class.getClassLoader();
            File metaJar = SandboxGuestBinder.prepareMetaFrameworkJar(appCtx);
            if (metaJar != null) {
                PathClassLoader metaLoader = new PathClassLoader(metaJar.getPath(), boot);
                SandboxGuestBinder.installMetaFrameworkFallback(guestLoader, metaLoader);
                SandboxGuestBinder.installMetaFrameworkFallback(ClassLoader.getSystemClassLoader(), metaLoader);
                try {
                    ClassLoader.getSystemClassLoader().loadClass("com.oculus.os.AnalyticsEvent");
                    Log.i(TAG, "Meta framework fallback installed (guest + system)");
                } catch (ClassNotFoundException e) {
                    Log.w(TAG, "Meta framework fallback check failed", e);
                }
            }

            String factoryName = guestInfo.applicationInfo.appComponentFactory;
            if (factoryName != null && !factoryName.isEmpty()) {
                Object existingFactory = null;
                try {
                    Field f = loadedApk.getClass().getDeclaredField("mAppComponentFactory");
                    f.setAccessible(true);
                    existingFactory = f.get(loadedApk);
                } catch (Throwable ignored) {
                }
                if (existingFactory == null) {
                    try {
                        Object factory = guestLoader.loadClass(factoryName).getDeclaredConstructor().newInstance();
                        SandboxGuestBinder.setField(loadedApk, "mAppComponentFactory", factory);
                    } catch (Throwable t) {
                        Log.w(TAG, "Guest AppComponentFactory unavailable: " + factoryName, t);
                    }
                }
            }

            // 5) Attach Venture OpenXR & Meta Platform inside the guest's single linker namespace
            //    (main guest process only; child Service processes do not run OpenXR/Platform).
            if (isMainProcess) {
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
            }

            // 6) Dispatch real ActivityThread.handleBindApplication (BIND_APPLICATION).
            SandboxGuestBinder.invokeBindApplication(
                    at, guestInfo, loadedApk, compat, hostCtx, effectiveProc, isMainProcess);
            SandboxCompat.nativeFinalizeGuestProcess(effectiveProc);
            return guestLoader;
        } catch (Throwable t) {
            throw new IllegalStateException("Guest BIND_APPLICATION failed for " + effectiveProc, t);
        }
    }

    private static void mountVirtualFilesystem(Context appCtx, File buildDir, File guestApk,
                                               String guestPkg, String processName,
                                               XrGuestLayout layout) {
        File hostFiles = appCtx.getFilesDir();
        if (!hostFiles.isDirectory()) hostFiles.mkdirs();
        registerSaveDirectory(hostFiles.getPath(), layout.files.getPath());
        registerOptionalDir(appCtx.getCacheDir(), layout.cache);
        File hostExtFiles = appCtx.getExternalFilesDir(null);
        File hostExtCache = appCtx.getExternalCacheDir();
        registerOptionalDir(hostExtFiles, layout.externalFiles);
        registerOptionalDir(hostExtCache, layout.externalCache);

        registerOptionalPrefix("/data/user/0/" + guestPkg, layout.root, false);
        registerOptionalPrefix("/data/data/" + guestPkg, layout.root, false);
        registerOptionalPrefix("/data/user_de/0/" + guestPkg, layout.root, false);
        registerOptionalPrefix("/data/app/" + guestPkg, buildDir, false);
        registerOptionalPrefix("/data/app/" + guestPkg + "-1", buildDir, false);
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
        // Redirect /proc/self/cmdline and /proc/<pid>/cmdline -> .cmdline.<pid>.
        try {
            File cmdFile = new File(layout.tmpDir, ".cmdline." + Process.myPid());
            byte[] cmdBytes = (processName + "\0").getBytes(StandardCharsets.UTF_8);
            Files.write(cmdFile.toPath(), cmdBytes);
            registerExactFile("/proc/self/cmdline", cmdFile.getPath());
            registerExactFile("/proc/thread-self/cmdline", cmdFile.getPath());
            registerExactFile("/proc/" + Process.myPid() + "/cmdline", cmdFile.getPath());
        } catch (IOException e) {
            Log.w(TAG, "Cannot prepare virtual cmdline: " + e.getMessage());
        }

        // Redirect /proc/self/environ and /proc/<pid>/environ -> sanitized .environ.<pid>.
        try {
            String hostPkg = appCtx.getPackageName();
            ByteArrayOutputStream envOut = new ByteArrayOutputStream();
            for (Map.Entry<String, String> entry : System.getenv().entrySet()) {
                String k = entry.getKey();
                String v = entry.getValue();
                if (k == null || v == null) continue;
                if (containsHostArtifact(k) || containsHostArtifact(v)) continue;
                String cleanVal = (hostPkg != null && !hostPkg.isEmpty())
                        ? v.replace(hostPkg, guestPkg) : v;
                envOut.write((k + "=" + cleanVal).getBytes(StandardCharsets.UTF_8));
                envOut.write(0);
            }
            if (envOut.size() == 0) {
                envOut.write("ANDROID_DATA=/data\0".getBytes(StandardCharsets.UTF_8));
            }
            File envFile = new File(layout.tmpDir, ".environ." + Process.myPid());
            Files.write(envFile.toPath(), envOut.toByteArray());
            registerExactFile("/proc/self/environ", envFile.getPath());
            registerExactFile("/proc/thread-self/environ", envFile.getPath());
            registerExactFile("/proc/" + Process.myPid() + "/environ", envFile.getPath());
        } catch (IOException e) {
            Log.w(TAG, "Cannot prepare virtual environ: " + e.getMessage());
        }

        File externalObbDir = GameDataDirs.mountForGuest(appCtx, guestPkg);
        if (externalObbDir != null) {
            registerOptionalPrefix("/storage/emulated/0/Android/obb/" + guestPkg, externalObbDir, false);
            registerOptionalPrefix("/sdcard/Android/obb/" + guestPkg, externalObbDir, false);
        } else {
            File obbDir = new File(buildDir, "obb_view");
            // A metadata-only install creates an empty view under the read-only APK
            // tree. Let the guest create its own files (e.g. DASH manifests) in its
            // writable OBB directory. Keep populated views and their markers intact.
            if (!obbDir.isDirectory()) {
                obbDir = layout.obb;
            } else if (layout.obb != null) {
                try (java.nio.file.DirectoryStream<java.nio.file.Path> entries =
                             Files.newDirectoryStream(obbDir.toPath())) {
                    if (!entries.iterator().hasNext()) obbDir = layout.obb;
                } catch (IOException e) {
                    Log.w(TAG, "Cannot inspect OBB view, keeping mounted view", e);
                }
            }
            if (obbDir != null) {
                registerOptionalPrefix("/storage/emulated/0/Android/obb/" + guestPkg, obbDir, false);
                registerOptionalPrefix("/sdcard/Android/obb/" + guestPkg, obbDir, false);
            }

            // Register real guest-named OBB markers inside obbDir (or legacy layout.obb).
            File index = new File(buildDir, "expansions");
            if (index.isFile() && (obbDir != null || layout.obb != null)) {
                try {
                    for (String path : Files.readAllLines(index.toPath())) {
                        File source = new File(path);
                        if (!source.isAbsolute() || !source.getName().endsWith(".obb")) continue;
                        File marker = obbDir != null ? new File(obbDir, source.getName()) : null;
                        if ((marker == null || !marker.isFile()) && layout.obb != null) {
                            marker = new File(layout.obb, source.getName());
                        }
                        if (marker != null && marker.isFile()) registerExpansion(marker.getPath(), path);
                    }
                } catch (IOException e) {
                    throw new IllegalStateException("Cannot prepare OBB view", e);
                }
            }
        }

        // Register linker64-only HLE shim redirects for APK-provided libraries
        // while keeping nativeLibraryDir verbatim for guest self-integrity checks.
        try {
            for (Map.Entry<String, String> entry : GuestArchive.linkerRedirects(appCtx, buildDir).entrySet()) {
                registerLinkerRedirect(entry.getKey(), entry.getValue());
            }
        } catch (IOException | IllegalStateException e) {
            Log.w(TAG, "Linker redirect registration skipped: " + e.getMessage());
        }

        // Protect the guest APK directory as read-only (while leaving sibling oat/ writable).
        try {
            registerReadOnlyPrefix(buildDir.getPath());
        } catch (IllegalStateException e) {
            Log.w(TAG, "Read-only APK prefix skipped: " + e.getMessage());
        }

        // Mount seccomp-bpf filter (guest already reads its own guestApk).
        mountVirtualFs();
    }

    private static boolean containsHostArtifact(String s) {
        return s.contains("libxrdroid_seccomp.so")
                || s.contains("libxrdroid_ignored.so")
                || s.contains("libventure_")
                || s.contains("com.xrdroid.venture");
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
}
