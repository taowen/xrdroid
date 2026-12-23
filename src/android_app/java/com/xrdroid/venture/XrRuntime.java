// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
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
    static native int requestWorkerExit(String root, String session, String pkg,
            String profile, int pid);
    // Zero reserves a dedicated worker. A positive slot confirms delivery.
    static native int receiverSlot(String root, String session, String pkg, String profile,
                                   String process, String receiver, int slot, String[][] filters);
    static native long receiverWorker(String root, String session, String pkg,
                                      String profile, String process);
    static native int reserveImmersiveSlot(String root, String pkg, String profile);
    static native boolean confirmActivitySlot(String root, int slot, String pkg, String profile, String session);
    static native int activityReceiverPid(String root, String session, String pkg, String profile);
    static native int serviceSlot(String root, String session, String pkg,
            String profile, String process, String service, int count,
                                  boolean reserve, String[][] filters);
    // -1 means the service worker accepted a shared stop notification.
    static native int requestServiceStop(String root, String session, String pkg,
            String profile, String process, String service, int count);
    static native boolean claimServiceSlot(String root, String session, String pkg,
            String profile, String process, String service, int slot);

    static native boolean setProcessCmdline(String processName);
    private static native boolean restrictProcess();

    // ART rebind stage (libart Runtime::SetJavaDebuggable and optional noverify).
    // Both native calls return "ok ...", "partial ...", "unavailable ..." or
    // "failed: ..."; no failure is reported as plain success.
    private static native String prepareArtNative(String libraries);
    // Framework class/member cache (Sanbuff 0x1816dc / 0x182460 / 0x189aac).
    private static native String prepareFrameworkCacheNative();
    // Virtual storage/memory quotas (Sanbuff 0x3380ac); MiB, 0 disables.
    static native void configureQuota(int statfsDataMb, int statfsSystemMb, int memoryMb);
    static native boolean dispatchActivity(android.app.Activity stub);
    static native Object relayDispatcher(Context context, android.content.BroadcastReceiver receiver,
            android.os.Handler handler);
    static native boolean scopeReceiver(Object endpoint, String guest, String scope, String host);
    static native void receiveRegistered(android.content.Context context,
            android.content.BroadcastReceiver bridge, android.content.BroadcastReceiver target, Intent intent);
    static native Object orderedDispatcher(Object endpoint, Intent original);
    static native boolean receiverFinishMatches(android.content.BroadcastReceiver stub, android.os.IBinder token);
    static native Intent claimReceiver(android.content.BroadcastReceiver stub);
    // Delivers a stub-routed broadcast to the target receiver in the stub
    // receiver process (original StubReceiverRcvN/SvcN dispatch).
    static native boolean dispatchStubReceiver(Context context, String receiverClass,
            Intent original, Intent envelope, android.content.BroadcastReceiver stub);
    static native void exemptHiddenApi();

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
    static native Session read(String files, int worker) throws IOException;
    static native int[] taskIds(String files, String pkg) throws IOException;
}
