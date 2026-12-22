// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AppComponentFactory;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import org.json.JSONObject;

/** Host application entry helper: launches an imported package through the
 * original Sanbuff StubActivityActN contract and tracks its tasks.  Guest
 * components themselves are created by the native target host inside the stub
 * process; the host app never swaps its ClassLoader or hosts guest components. */
public final class XrComponentFactory extends AppComponentFactory {
    private static final String TAG = "XrGame";
    private static final String SELECTED = "xr-session.json";
    private static final String DEFAULT_DEVICE_PROFILE_ID = "default";
    private static final String TARGET_PACKAGE = "TARGET_PACKAGE";
    private static final String TARGET_CLASS = "TARGET_CLASS";
    private static final String TARGET_LABEL = "TARGET_LABEL";
    private static final String TARGET_APK = "TARGET_APK";
    private static final String TARGET_APP_CLASS = "TARGET_APP_CLASS";
    private static final String TARGET_NATIVE_DIR = "TARGET_NATIVE_DIR";
    private static final String TARGET_PROFILE = "TARGET_PROFILE";
    private static final String PROCESS = "com.xrdroid.venture";

    public XrComponentFactory() {}

    static native void pinGame(String path, String imageId);

    // Prepare the guest directory layout (Sanbuff 0x17e238) and install the
    // path table read by the native seccomp SIGSYS handler to map virtual
    // /data and external paths onto the private roots.  Called before the
    // process filter is armed and before any guest class is loaded.
    static native void configureGuest(String pkg, String dataDir, String deviceDataDir,
            String externalFilesDir, String externalCacheDir, String obbDir);

    private static boolean isStubRoot(String name) {
        return name.startsWith("com.sanbuff.stub.StubActivity");
    }

    static java.util.List<ActivityManager.AppTask> tasks(Context host, String pkg) throws IOException {
        java.util.List<ActivityManager.AppTask> tasks = new java.util.ArrayList<>();
        if (!new File(host.getFilesDir(), SELECTED).isFile()) return tasks;
        int[] ids = XrRuntime.taskIds(host.getFilesDir().getPath(), pkg);
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        android.util.SparseArray<ActivityManager.AppTask> available = new android.util.SparseArray<>();
        for (ActivityManager.AppTask task : manager.getAppTasks()) {
            ActivityManager.RecentTaskInfo info;
            try { info = task.getTaskInfo(); }
            catch (IllegalArgumentException gone) { continue; }
            ComponentName root = info.baseActivity;
            if (root == null || !PROCESS.equals(root.getPackageName())) continue;
            if (isStubRoot(root.getClassName())) available.put(info.taskId, task);
        }
        if (ids.length == 0) {
            // Native stub hosting does not register task ids in the Java task
            // ledger; the selected package has one stub task per allocation.
            for (int i = 0; i < available.size(); i++) tasks.add(available.valueAt(i));
            return tasks;
        }
        for (int id : ids) {
            ActivityManager.AppTask task = available.get(id);
            if (task != null) tasks.add(task);
        }
        return tasks;
    }

    static ActivityManager.AppTask activeTask(Context host, String pkg) throws IOException {
        java.util.List<ActivityManager.AppTask> tasks = tasks(host, pkg);
        return tasks.isEmpty() ? null : tasks.get(0);
    }

    static boolean resumeExisting(Activity host, String pkg) throws IOException {
        ActivityManager.AppTask task = activeTask(host, pkg);
        if (task != null) {
            task.moveToFront();
            host.finish();
            return true;
        }
        if (guestRunning(host)) throw new IOException("请先退出正在运行的应用，再启动其他应用。");
        return false;
    }

    static boolean guestRunning(Context host) {
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        java.util.List<ActivityManager.RunningAppProcessInfo> processes = manager.getRunningAppProcesses();
        if (processes != null) for (ActivityManager.RunningAppProcessInfo process : processes) {
            String name = process.processName;
            if (name == null) continue;
            if (name.equals(PROCESS)
                    || name.startsWith(PROCESS + ":actstub")
                    || name.startsWith(PROCESS + ":svcstub")
                    || name.startsWith(PROCESS + ":rcvstub")
                    || name.equals(PROCESS + ":stub1")) return true;
        }
        return false;
    }

    // Closes stub-hosted tasks belonging to the selected session.
    static int finishSession(Context host, String sessionId) {
        int closed = 0;
        try {
            String pkg = selectedPackage(host);
            for (ActivityManager.AppTask task : new java.util.ArrayList<>(tasks(host, pkg))) {
                try { task.finishAndRemoveTask(); closed++; }
                catch (IllegalArgumentException gone) { /* already removed */ }
                catch (RuntimeException error) { Log.w(TAG, "finish task failed", error); }
            }
        } catch (IOException | RuntimeException error) {
            Log.w(TAG, "Cannot finish private session", error);
        }
        return closed;
    }

    static String takeLaunchError(Context host) {
        if (android.os.Build.VERSION.SDK_INT < 30 || !new File(host.getFilesDir(), SELECTED).isFile())
            return null;
        try {
            XrRuntime.Session current = XrRuntime.selected(host);
            String message = XrLaunchStatus.take(host, current.id);
            return message == null ? null : current.pkg + "\n" + message;
        } catch (IOException e) {
            Log.w(TAG, "Cannot read private selection", e);
            return null;
        }
    }

    private static int allocateRootSlot(String pkg, String profileId) {
        try {
            return XrEngine.nativeAllocateActIdx(pkg, profileId);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "nativeAllocateActIdx unavailable: " + error);
            return 0;
        }
    }

    private static String deviceProfileId(File packageFolder) {
        if (packageFolder == null) return DEFAULT_DEVICE_PROFILE_ID;
        File file = new File(packageFolder, "xr-config.json");
        if (!file.isFile()) return DEFAULT_DEVICE_PROFILE_ID;
        try {
            if (file.length() > 64 * 1024) return DEFAULT_DEVICE_PROFILE_ID;
            JSONObject config = new JSONObject(readText(file));
            String id = config.optString("deviceProfileId", "").trim();
            return id.isEmpty() ? DEFAULT_DEVICE_PROFILE_ID : id;
        } catch (Exception error) {
            Log.w(TAG, "Ignoring invalid private config: " + file, error);
            return DEFAULT_DEVICE_PROFILE_ID;
        }
    }

    private static String readText(File file) throws IOException {
        byte[] raw = new byte[(int) file.length()];
        int offset = 0;
        try (InputStream in = new FileInputStream(file)) {
            while (offset < raw.length) {
                int read = in.read(raw, offset, raw.length - offset);
                if (read < 0) break;
                offset += read;
            }
        }
        return new String(raw, 0, offset, java.nio.charset.StandardCharsets.UTF_8);
    }

    private static String labelOf(Activity host, PackageInfo game) {
        try {
            CharSequence label = game.applicationInfo.loadLabel(host.getPackageManager());
            return label == null ? null : label.toString();
        } catch (RuntimeException error) {
            return null;
        }
    }

    static void launch(Activity host, PackageInfo game, XrInspection.Entry launch, String imageId)
            throws IOException {
        String entry = launch.name;
        boolean panel = launch.panel;
        String pkg = game.packageName;
        if (resumeExisting(host, pkg)) return;
        if (android.os.Build.VERSION.SDK_INT < 30) throw new IOException("需要 Android 11 或更新版本");
        int mode = -1;
        if (game.activities != null) for (ActivityInfo info : game.activities) {
            if (entry.equals(info.name)) {
                if (!info.enabled || !info.exported ||
                        !launch.implementation.equals(info.targetActivity == null ? info.name : info.targetActivity))
                    throw new IOException("Invalid private launcher: " + entry);
                mode = info.launchMode;
                break;
            }
        }
        File packageFolder = new File(new File(host.getFilesDir(), "xrdroid"), pkg);
        String profile = deviceProfileId(packageFolder);
        int actIdx = allocateRootSlot(pkg, profile);
        // Original MainActivity.doLaunch: a positive slot index selects
        // StubActivityActN; zero falls back to the base StubActivity.
        String stub = actIdx > 0 && actIdx <= 10
                ? "com.sanbuff.stub.StubActivityAct" + actIdx
                : "com.sanbuff.stub.StubActivity";
        if (!panel) stub = XrImmersiveActivity.class.getName();
        XrRuntime.Session next = XrRuntime.publish(host, game, launch, imageId, mode, profile, stub);
        Log.i(TAG, "Published " + next.trace() + " package=" + pkg + " entry=" + next.entry
                + " category=" + next.category + " profile=" + next.profile
                + " actSlot=" + actIdx + " stub=" + stub);
        Intent intent = new Intent().setComponent(new ComponentName(host, stub))
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                .putExtra("TARGET_PANEL", panel)
                .putExtra(TARGET_CLASS, entry)
                .putExtra(TARGET_LABEL, labelOf(host, game))
                .putExtra(TARGET_APK, new File(new File(packageFolder, ".runtime"), "game.apk").getPath())
                .putExtra(TARGET_PACKAGE, pkg)
                .putExtra(TARGET_APP_CLASS, next.application == null ? "" : next.application)
                .putExtra(TARGET_NATIVE_DIR, new File(new File(packageFolder, ".runtime"), "lib").getPath())
                .putExtra(TARGET_PROFILE, next.profile);
        if (!panel) intent.setAction(Intent.ACTION_MAIN)
                .addCategory("com.picovr.intent.category.VR")
                .addCategory("org.khronos.openxr.intent.category.IMMERSIVE_HMD");
        host.startActivity(intent);
        host.finish();
    }

    static XrRuntime.Session selection(Context host) throws IOException {
        return new File(host.getFilesDir(), SELECTED).isFile() ? XrRuntime.selected(host) : null;
    }

    static String selectedPackage(Context context) throws IOException {
        return XrRuntime.selected(context).pkg;
    }

    // Optional per-package launch config (<host files>/xrdroid/<pkg>/xr-config.json):
    //   {"quotaDataMb": N, "quotaSystemMb": N, "quotaMemoryMb": N,
    //    "deviceProfileId": "..."}
    // Quota values are in MiB; 0 disables the corresponding statfs/sysinfo
    // override.  deviceProfileId is an optional virtual device configuration
    // identity used for root Activity slot separation.
    static void applyGuestConfig(File folder) {
        File file = new File(folder, "xr-config.json");
        if (!file.isFile()) return;
        try {
            if (file.length() > 64 * 1024) throw new IOException("Private config too large");
            JSONObject config = new JSONObject(readText(file));
            XrRuntime.configureQuota(config.optInt("quotaDataMb", 0),
                    config.optInt("quotaSystemMb", 0), config.optInt("quotaMemoryMb", 0));
            Log.i(TAG, "Applied private config for " + folder.getName());
        } catch (Exception e) {
            Log.w(TAG, "Ignoring invalid private config: " + file, e);
        }
    }
}
