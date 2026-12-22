// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.ResolveInfo;
import java.io.IOException;

/** Typed boundary. A library process can publish/read a selection, never own its slots. */
final class XrRuntime {
    static { System.loadLibrary("venture"); }
    private XrRuntime() {}

    // Engine JNI bootstrap (libnative JNI_OnLoad + host attach equivalent).
    // Returns "ok ..." or "failed: ..."; failures are retryable and never
    // cached as initialized.
    private static native String initEngineNative();
    // Publish the selected XRDroid Session target to the ported C++ engine:
    // package, private runtime APK/lib dir, application class, guest data
    // root, and the host application identity/data directory.
    static native boolean configureEngineTarget(String pkg, String apk, String libDir,
            String application, String guestDataDir, String hostPackage, String hostDataDir,
            String deviceProfile);
    // Per-process guest identity for /proc/<pid>/cmdline (primary = package,
    // worker = mapped guest process name such as pkg:push).
    static native boolean setProcessCmdline(String processName);
    // Guest process name of a session role (-1 primary, >=0 worker index).
    static native String processName(String files, int worker);
    private static native boolean restrictProcess();

    // ART rebind stage (libart Runtime::SetJavaDebuggable and optional noverify).
    // Both native calls return "ok ...", "partial ...", "unavailable ..." or
    // "failed: ..."; no failure is reported as plain success.
    private static native String prepareArtNative(String libraries);
    // Framework class/member cache (Sanbuff 0x1816dc / 0x182460 / 0x189aac).
    private static native String prepareFrameworkCacheNative();
    static native int frameworkCacheLookups();
    // Virtual storage/memory quotas (Sanbuff 0x3380ac); MiB, 0 disables.
    static native void configureQuota(int statfsDataMb, int statfsSystemMb, int memoryMb);
    // Unified Activity slot/instance registry owned by native code.  Native
    // allocates and validates every Activity index, stores the live object
    // table and tracks the current lifecycle slot; Java only forwards Android
    // callbacks. registerActivity returns the index now owned by the instance
    // (existing or newly assigned), or 0 on failure.
    static native int registerActivity(android.app.Activity activity, int hintIndex);
    // Registered index for a live Activity, or 0 when unknown/detached.
    static native int activityIndex(android.app.Activity activity);
    // Removes the slot owned by this exact Activity instance; returns its index.
    static native int unregisterActivity(android.app.Activity activity);
    // Marks a registered Activity as the current lifecycle/result target.
    static native int setCurrentActivity(android.app.Activity activity);
    static native void setPendingRootSlot(int slot);
    static native android.app.Activity[] registeredActivities();
    // Result of the last target_host_launch() in this process (StubActivity
    // nativeStubReentry path).
    static native boolean stubLaunchOk();
    // Delivers a stub-routed broadcast to the target receiver in the stub
    // receiver process (original StubReceiverRcvN/SvcN dispatch).
    static native boolean dispatchStubReceiver(Context context, String receiverClass,
            Intent original, Intent envelope);
    static native void exemptHiddenApi();
    // Original request table (Sanbuff 0x2580c0 / 0x257bf8): eight entries
    // keyed by requestCode, updated in place for an existing code.
    static native void beginRequest(int activityIndex, int requestCode);
    static native boolean consumeRequest(int activityIndex, int requestCode);
    static native boolean consumePermissionRequest(int activityIndex, int requestCode);

    static void prepareArt(String libraries) {
        String engine;
        try {
            engine = initEngineNative();
        } catch (RuntimeException error) {
            engine = "failed: " + error;
        }
        logStatus("Native engine", engine);
        String cache;
        try {
            cache = prepareFrameworkCacheNative();
        } catch (RuntimeException error) {
            cache = "failed: " + error;
        }
        logStatus("Framework cache", cache);
        String art;
        try {
            art = prepareArtNative(libraries);
        } catch (RuntimeException error) {
            art = "failed: " + error;
        }
        logStatus("ART rebind", art);
    }

    private static void logStatus(String stage, String status) {
        if (status != null && status.startsWith("ok")) {
            android.util.Log.i("XrGame", stage + " " + status);
        } else {
            android.util.Log.w("XrGame", stage + " " + status);
        }
    }

    static void restrict(String role) {
        try {
            boolean installed = restrictProcess();
            android.util.Log.i("XrGame", "seccomp TSYNC " + (installed ? "installed" : "already active")
                    + " before guest loading: " + role);
        } catch (IllegalStateException error) {
            android.util.Log.e("XrGame", "Cannot restrict " + role, error);
            throw error;
        }
    }

    static native int[] rankCandidates(ResolveInfo[] matches, int[] components);
    static native boolean preferredActivity(ResolveInfo first, ResolveInfo second);
    static native void publishComponents(int kind, String[] names, boolean[] enabled);
    static native int componentIndex(int kind, String name, boolean includeDisabled);

    static native int[] registerProviders(String host, android.content.pm.ProviderInfo[] providers);
    static native int providerIndex(String authority, boolean includeDisabled);
    static native String providerAuthorities(int index);

    static final class Session {
        final String pkg, entry, implementation, application, category, imageId, id, root;
        final String factory, profile;

        // Log correlation only. Never publish the full session token.
        String trace() {
            return "session=" + id.substring(0, Math.min(10, id.length()))
                    + " image=" + imageId.substring(0, Math.min(12, imageId.length()));
        }

        private Session(String pkg, String entry, String implementation, String application,
                        String category, String imageId, String id, String root,
                        String factory, String profile) {
            this.pkg = pkg;
            this.entry = entry;
            this.implementation = implementation;
            this.application = application;
            this.category = category;
            this.imageId = imageId;
            this.id = id;
            this.root = root;
            this.factory = factory == null ? "" : factory;
            this.profile = profile == null || profile.isEmpty() ? "default" : profile;
        }
    }

    static Session publish(Context host, PackageInfo game, XrInspection.Entry launch,
                           String imageId, int mode, String profile, String root) throws IOException {
        String app = game.applicationInfo.className;
        String primary = game.applicationInfo.processName;
        String factory = game.applicationInfo.appComponentFactory;
        return select(host.getFilesDir().getPath(), game.packageName, launch.name, launch.implementation,
                app == null ? "" : app, launch.matchedCategory, imageId, launch.panel, mode,
                primary == null ? game.packageName : primary, XrProcesses.providers(game),
                XrProcesses.services(game, false), XrProcesses.services(game, true),
                factory == null ? "" : factory, profile == null ? "" : profile,
                root == null ? "" : root);
    }

    private static native Session select(String files, String pkg, String entry, String implementation,
            String application, String category, String imageId, boolean panel, int mode, String primary,
            String[] providers, String[] regular, String[] stopWithTask, String factory, String profile,
            String root) throws IOException;

    private static final int READ_ONLY = -2;
    static Session selected(Context host) throws IOException {
        return read(host.getFilesDir().getPath(), READ_ONLY);
    }
    // Reads the session snapshot without attaching the process runtime.
    static Session readOnly(String files) throws IOException {
        return read(files, READ_ONLY);
    }
    static native Session read(String files, int worker) throws IOException;
    static native int processIndex(String process);
    static native String activity(String name, int mode);
    static native String service(String name, boolean stopWithTask, int worker);
    static native String assigned(String name);
    static native String target(String slot);
    static native int[] taskIds(String files, String pkg) throws IOException;
    static native boolean requestExit(String session);
    // RuntimeDispatcher::Action
    static final int IDLE = 0, CHECK_TASK = 1, DISCONNECT = 2, CHECK_SERVICES = 3, STOP_SERVICES = 4,
            WAIT_ACTIVITY = 5;
    static native int pollShutdown();
    static native int taskChecked(boolean exists);
    static native int componentsChecked(boolean busy);
    static native void flushTasks() throws IOException;
    static native void created(int instance, int task) throws IOException;
    static native void resumed(int instance) throws IOException;
    static native void paused(int instance) throws IOException;
    static native boolean destroyed(int instance, boolean changing, boolean finishing) throws IOException;
    static native boolean beginExit();
    static native boolean exiting();
    static native int live();

    static native boolean servicesClosing();
    static native boolean reserveStart();
    static native long beginBind(long existing);
    static native boolean bindingActive(long id);
    // ServiceManager::Completion
    static final int RETAIN = 0, FORGET = 1, DETACH = 2;
    static native int finishBind(long id, boolean returned);
    static native boolean releaseBinding(long id, boolean countRequest);
    static native void bindingCollected(long id);
    static native boolean completeService();
    static native int pendingServices();
}
