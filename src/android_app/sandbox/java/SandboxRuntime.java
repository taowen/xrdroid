// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.os.IBinder;
import android.os.Process;
import android.util.Log;
import dalvik.system.PathClassLoader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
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

    // Native seccomp-bpf exports (seccomp.c).
    static native void installGuestFilter();
    static native void registerSaveDirectory(String host, String guest);
    static native void registerPathPrefix(String from, String to, boolean skipVenture);
    static native void registerExactFile(String from, String to);
    static native void registerReadOnlyPrefix(String path);
    static native void registerExpansion(String marker, String source);
    static native void registerExpansionFd(String marker, int fd);
    static native void mountVirtualFs();
    static native void reportVirtualFs();

    private SandboxRuntime() {}

    private static final class GuestClassLoader extends PathClassLoader {
        private final String entryLib;
        private final File entryFile;
        private final File ignoredStub;

        GuestClassLoader(String dexPath, String libraryPath, ClassLoader parent,
                         String entryLib, File entryFile, File ignoredStub) {
            super(dexPath, libraryPath, parent);
            this.entryLib = (entryLib != null && !entryLib.isEmpty()) ? entryLib : "main";
            this.entryFile = entryFile;
            this.ignoredStub = ignoredStub;
        }

        @Override public String findLibrary(String name) {
            String actual = "guest_entry".equals(name) ? entryLib : name;
            if (GuestArchive.excludedLibrary(actual)) {
                if (ignoredStub != null && ignoredStub.isFile()) {
                    Log.i(TAG, "Redirected excluded guest library " + actual + " to no-op stub");
                    return ignoredStub.getPath();
                }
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
        IBinder hostToken = SandboxGuestBinder.readActivityToken(host);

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
            Object compat = SandboxTransactions.defaultCompatInfo();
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
            File ignoredStub = new File(hostAi.nativeLibraryDir, "libxrdroid_ignored.so");
            guestLoader = new GuestClassLoader(
                    dexPath, libPath, boot, SandboxPackageStore.nativeLibName(), entrySo, ignoredStub);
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
            SandboxGuestBinder.setField(loadedApk, "mClassLoader", guestLoader);
            SandboxGuestBinder.setField(loadedApk, "mDefaultClassLoader", guestLoader);

            String factoryName = guestInfo.applicationInfo.appComponentFactory;
            if (factoryName != null && !factoryName.isEmpty()) {
                try {
                    Object factory = guestLoader.loadClass(factoryName).getDeclaredConstructor().newInstance();
                    SandboxGuestBinder.setField(loadedApk, "mAppComponentFactory", factory);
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
            SandboxGuestBinder.invokeBindApplication(at, guestInfo, loadedApk, compat, host);
            SandboxCompat.nativeFinalizeGuestProcess(guestPkg);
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
            byte[] cmdBytes = (guestPkg + "\0").getBytes(StandardCharsets.UTF_8);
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
            if (!obbDir.isDirectory()) obbDir = layout.obb;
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
        return s.contains("libnative.so") || s.contains("libvhost.so") || s.contains("sanbuff");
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
