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

    // Publish the selected XRDroid Session target to the ported C++ engine:
    // package, private runtime APK/lib dir, application class, guest data
    // root, and the host application identity/data directory.
    static native boolean configureEngineTarget(String pkg, String apk, String libDir,
            String application, String guestDataDir, String hostPackage, String hostDataDir,
            String deviceProfile, String deviceDataDir, String externalFilesDir,
            String externalCacheDir, String obbDir);
    // Per-process guest identity for /proc/<pid>/cmdline (primary = package,
    // worker = mapped guest process name such as pkg:push).
    static native int requestWorkerExit(String root, String session, String pkg,
            String profile, int pid);
    // Zero reserves a dedicated worker. A positive slot confirms delivery.
    static native int receiverSlot(String root, String session, String pkg, String profile,
                                   String process, String receiver, int slot, String[][] filters);
    static native long receiverWorker(String root, String session, String pkg,
                                      String profile, String process, String receiver, String action);
    static native int reserveImmersiveSlot(String root, String pkg, String profile);
    static native boolean confirmActivitySlot(String root, int slot, String pkg, String profile,
            String session, boolean panel);
    static native int panelOwnerSlot(String root, String session, String pkg, String profile);
    static native int panelOwnerPid(String root, String session, String pkg, String profile,
            int slot, String receiver, String action);
    static int serviceSlot(String root, String session, String pkg,
            String profile, String process, String service, int count,
                                  boolean reserve, String[][] filters) {
        return reserveServiceSlot(root, session, pkg, profile, process, service, count, reserve, filters, null);
    }
    static native int reserveServiceSlot(String root, String session, String pkg, String profile,
            String process, String service, int count, boolean reserve, String[][] filters, String isolation);
    // -1 means the service worker accepted a shared stop notification.
    static native int requestServiceStop(String root, String session, String pkg,
            String profile, String process, String service, int count);
    static boolean claimServiceSlot(String root, String session, String pkg,
            String profile, String process, String service, int slot) {
        return claimServiceReservation(root, session, pkg, profile, process, service, slot, null);
    }
    static native boolean claimServiceReservation(String root, String session, String pkg,
            String profile, String process, String service, int slot, String isolation);

    static native boolean setProcessCmdline(String processName);
    static native boolean serviceActive(String root, String service);
    // Slot parsed from the original host stub cmdline; -1 outside a worker.
    static native int stubProcessSlot();
    // Virtual per-process UID exposed to guest code (pid%1000+99000).
    static native int virtualUid();

    // Virtual storage/memory quotas (Sanbuff 0x3380ac); MiB, 0 disables.
    static native void configureQuota(int statfsDataMb, int statfsSystemMb, int memoryMb);
    static native int rendererSlot(String service);
    static native boolean dispatchActivity(android.app.Activity stub);
    static native Object relayDispatcher(Context context, android.content.BroadcastReceiver receiver,
            android.os.Handler handler);
    static native boolean scopeReceiver(Object endpoint, String guest, String scope, String host, Context owner);
    static native void receiveRegistered(android.content.Context context,
            android.content.BroadcastReceiver bridge, android.content.BroadcastReceiver target,
            Intent intent, XrStubRuntime.OrderedToken continuation);
    static native Object orderedDispatcher(Object endpoint, Intent original);
    static native boolean receiverFinishMatches(android.content.BroadcastReceiver stub, android.os.IBinder token);
    static native Intent claimReceiver(android.content.BroadcastReceiver stub);
    // Delivers a stub-routed broadcast to the target receiver in the stub
    // receiver process (original StubReceiverRcvN/SvcN dispatch).
    static native boolean dispatchStubReceiver(Context context, String receiverClass,
            Intent original, Intent envelope, android.content.BroadcastReceiver stub);
    static native void exemptHiddenApi();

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
