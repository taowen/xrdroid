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

    private static boolean isStubRoot(String name) {
        return name.startsWith("com.sanbuff.stub.StubActivity")
                || XrImmersiveActivity.class.getName().equals(name);
    }

    static java.util.List<ActivityManager.AppTask> tasks(Context host, String pkg) throws IOException {
        java.util.List<ActivityManager.AppTask> tasks = new java.util.ArrayList<>();
        // The native launcher can have no recorded task IDs. Only the selected
        // package may use the fallback that enumerates host stub tasks.
        XrRuntime.Session current = selection(host);
        if (current == null || !current.pkg.equals(pkg)) return tasks;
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

    private static boolean isWorker(int uid, int pid, String name) {
        if (uid != android.os.Process.myUid() || pid <= 0 || pid == android.os.Process.myPid()
                || name == null) return false;
        return name.equals(PROCESS + ":stub1")
                || name.matches(java.util.regex.Pattern.quote(PROCESS) + ":(act|svc|rcv)stub[0-9]+");
    }

    private static java.util.Map<Integer, String> guestWorkers(Context host) {
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        java.util.Map<Integer, String> workers = new java.util.HashMap<>();
        java.util.List<ActivityManager.RunningAppProcessInfo> processes = manager.getRunningAppProcesses();
        if (processes != null) for (ActivityManager.RunningAppProcessInfo process : processes) {
            if (isWorker(process.uid, process.pid, process.processName))
                workers.put(process.pid, process.processName);
        }
        // ProcessList excludes ANRs from getRunningAppProcesses. A stalled
        // worker still owns its slot, even when the task has been removed.
        try {
            java.util.List<ActivityManager.ProcessErrorStateInfo> errors = manager.getProcessesInErrorState();
            if (errors != null) for (ActivityManager.ProcessErrorStateInfo error : errors) {
                if (error.condition == ActivityManager.ProcessErrorStateInfo.NOT_RESPONDING
                        && isWorker(error.uid, error.pid, error.processName)) {
                    workers.put(error.pid, error.processName);
                    Log.i(TAG, "Found unresponsive guest worker " + error.processName + " pid=" + error.pid);
                }
            }
        } catch (SecurityException denied) {
            Log.w(TAG, "Worker error state unavailable");
        }
        return workers;
    }

    static boolean guestRunning(Context host) {
        return !guestWorkers(host).isEmpty();
    }

    // Closes stub-hosted tasks belonging to the selected session.
    static int finishSession(Context host, String sessionId) {
        int closed = 0;
        try {
            XrRuntime.Session current = selection(host);
            if (current == null || !current.id.equals(sessionId)) return 0;
            String pkg = current.pkg;
            java.util.Map<Integer, String> original = guestWorkers(host);
            for (ActivityManager.AppTask task : new java.util.ArrayList<>(tasks(host, pkg))) {
                try { task.finishAndRemoveTask(); closed++; }
                catch (IllegalArgumentException gone) { /* already removed */ }
                catch (RuntimeException error) { Log.w(TAG, "finish task failed", error); }
            }
            // Only invoked by the explicit library Exit command on its worker thread.
            // Allow onDestroy to finish. Cached guest workers retain a process-wide
            // filter and class loader and cannot be reused for the next package.
            if (!original.isEmpty()) {
                // A wedged UI may keep the original task in getAppTasks until
                // system_server times out its pause/destroy transaction.
                long deadline = android.os.SystemClock.uptimeMillis() + 15000;
                android.os.SystemClock.sleep(1500);
                while (true) {
                    XrRuntime.Session selected = selection(host);
                    if (selected == null || !sessionId.equals(selected.id)) return closed;
                    if (tasks(host, pkg).isEmpty()) break;
                    if (android.os.SystemClock.uptimeMillis() >= deadline) {
                        Log.w(TAG, "Exit deferred: task still present after 15 seconds");
                        return closed;
                    }
                    android.os.SystemClock.sleep(250);
                }
                java.util.Map<Integer, String> remaining = guestWorkers(host);
                XrRuntime.Session latest = selection(host);
                if (latest == null || !sessionId.equals(latest.id)) return closed;
                // A worker can bind to its own service through the Application
                // context. Let that looper release clients before stopService.
                java.util.Set<Integer> pending = new java.util.HashSet<>();
                for (java.util.Map.Entry<Integer, String> worker : remaining.entrySet()) {
                    if (worker.getValue().equals(original.get(worker.getKey())) &&
                            XrStubRoutes.registeredServiceForWorker(PROCESS, worker.getValue()) != null)
                        pending.add(worker.getKey());
                }
                String poolRoot = host.getNoBackupFilesDir().getPath();
                long releaseDeadline = android.os.SystemClock.uptimeMillis() + 1500;
                while (!pending.isEmpty()) {
                    XrRuntime.Session active = selection(host);
                    if (active == null || !sessionId.equals(active.id) || !tasks(host, pkg).isEmpty())
                        return closed;
                    java.util.Iterator<Integer> workers = pending.iterator();
                    while (workers.hasNext()) {
                        int pid = workers.next();
                        int state = XrRuntime.requestWorkerExit(poolRoot, sessionId, pkg, current.profile, pid);
                        if (state == 0 || state >= 3) {
                            workers.remove();
                            Log.i(TAG, "Service worker exit pid=" + pid + " state=" + state);
                        }
                    }
                    if (pending.isEmpty()) break;
                    if (android.os.SystemClock.uptimeMillis() >= releaseDeadline) {
                        Log.w(TAG, "Worker release timeout count=" + pending.size());
                        break;
                    }
                    android.os.SystemClock.sleep(40);
                }
                remaining = guestWorkers(host);
                // A release acknowledgement does not imply service destruction.
                boolean requested = false;
                for (java.util.Map.Entry<Integer, String> process : remaining.entrySet()) {
                    if (!process.getValue().equals(original.get(process.getKey()))) continue;
                    String cls = XrStubRoutes.registeredServiceForWorker(PROCESS, process.getValue());
                    if (cls == null) continue;
                    XrRuntime.Session selected = selection(host);
                    if (selected == null || !sessionId.equals(selected.id)) return closed;
                    try {
                        boolean stopped = host.stopService(new Intent().setClassName(host, cls));
                        requested |= stopped;
                        Log.i(TAG, "Stop stub " + cls + " accepted=" + stopped);
                    } catch (RuntimeException error) {
                        Log.w(TAG, "Stop stub failed " + cls, error);
                    }
                }
                if (requested) {
                    // stopService returns before ActivityThread dispatches STOP.
                    // Bound the grace period even for a stalled worker.
                    android.os.SystemClock.sleep(1000);
                    remaining = guestWorkers(host);
                }
                latest = selection(host);
                if (latest == null || !sessionId.equals(latest.id) || !tasks(host, pkg).isEmpty())
                    return closed;
                // Android releases the client's bindings on process death. A stalled
                // Activity cannot unbind on its main looper. Keep service workers
                // alive across that death notification, even for bind-only stubs.
                boolean retiredClient = false;
                boolean hasService = false;
                for (java.util.Map.Entry<Integer, String> process : remaining.entrySet()) {
                    String name = process.getValue();
                    if (!name.equals(original.get(process.getKey()))) continue;
                    if (XrStubRoutes.registeredServiceForWorker(PROCESS, name) != null) {
                        hasService = true;
                        continue;
                    }
                    Log.i(TAG, "Retiring guest worker after exit " + name);
                    android.os.Process.killProcess(process.getKey());
                    retiredClient = true;
                }
                if (hasService && retiredClient) {
                    // A bounded grace period, not an acknowledgement of onDestroy.
                    android.os.SystemClock.sleep(1000);
                    remaining = guestWorkers(host);
                }
                if (hasService) {
                    latest = selection(host);
                    if (latest == null || !sessionId.equals(latest.id) || !tasks(host, pkg).isEmpty())
                        return closed;
                    for (java.util.Map.Entry<Integer, String> process : remaining.entrySet()) {
                        String name = process.getValue();
                        if (!name.equals(original.get(process.getKey()))
                                || XrStubRoutes.registeredServiceForWorker(PROCESS, name) == null) continue;
                        Log.i(TAG, "Retiring guest worker after exit " + name);
                        android.os.Process.killProcess(process.getKey());
                    }
                }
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
            return com.sanbuff.virtual.VApp.nativeAllocateActIdx(pkg, profileId);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "nativeAllocateActIdx unavailable: " + error);
            return 0;
        }
    }

    static synchronized JSONObject guestConfig(File packageFolder) {
        if (packageFolder == null) return new JSONObject();
        File file = new File(packageFolder, "xr-config.json");
        if (!file.isFile()) return new JSONObject();
        try {
            if (file.length() > 64 * 1024) throw new IOException("Private config too large");
            return new JSONObject(readText(file));
        } catch (Exception error) {
            Log.w(TAG, "Ignoring invalid private config: " + file, error);
            return new JSONObject();
        }
    }

    static String deviceProfileId(File folder) {
        return profileKey(guestConfig(folder));
    }

    static String profileKey(JSONObject config) {
        String id = config.optString("deviceProfileId", "").trim();
        return id.isEmpty() ? DEFAULT_DEVICE_PROFILE_ID : id;
    }

    public static synchronized void saveDeviceProfile(Context context, String apk, String id, boolean renderer)
            throws IOException {
        if (id == null || !id.matches("p[0-9]") || apk == null) throw new IOException("无效档案");
        File source = new File(apk).getCanonicalFile();
        File folder = source.getParentFile();
        File root = new File(context.getFilesDir(), "xrdroid").getCanonicalFile();
        if (!"base.apk".equals(source.getName()) || !source.isFile() || folder == null
                || !root.equals(folder.getParentFile())) throw new IOException("私有库应用不存在");
        File file = new File(folder, "xr-config.json");
        if (!file.equals(file.getCanonicalFile())) throw new IOException("无效配置路径");
        if (file.length() > 64 * 1024) throw new IOException("配置文件过大");
        byte[] bytes;
        try {
            JSONObject config = file.exists() ? new JSONObject(readText(file)) : new JSONObject();
            // Preserve the existing native slot identity when restoring the default.
            if ("p0".equals(id)) config.remove("deviceProfileId");
            else config.put("deviceProfileId", id);
            if (renderer) config.put("webViewRenderer", true);
            else config.remove("webViewRenderer");
            bytes = config.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8);
        } catch (org.json.JSONException invalid) {
            throw new IOException("配置文件损坏，已保留原文件", invalid);
        }
        if (bytes.length > 64 * 1024) throw new IOException("配置文件过大");
        android.util.AtomicFile output = new android.util.AtomicFile(file);
        java.io.FileOutputStream stream = output.startWrite();
        try {
            stream.write(bytes);
            output.finishWrite(stream);
        } catch (IOException | RuntimeException error) {
            output.failWrite(stream);
            throw error;
        }
        String expected = "p0".equals(id) ? DEFAULT_DEVICE_PROFILE_ID : id;
        JSONObject saved = guestConfig(folder);
        if (!expected.equals(profileKey(saved)) || renderer != saved.optBoolean("webViewRenderer"))
            throw new IOException("未能保存档案");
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

    private static void mirrorNativeLibraries(File source, File target) {
        if (source == null || !source.isDirectory()) return;
        File[] files = source.listFiles();
        if (files == null) return;
        if (!target.isDirectory() && !target.mkdirs() && !target.isDirectory()) return;
        for (File file : files) {
            File out = new File(target, file.getName());
            if (file.isDirectory()) { mirrorNativeLibraries(file, out); continue; }
            long size = file.length();
            if (out.isFile() && out.length() == size) continue;
            try (java.io.InputStream in = new java.io.FileInputStream(file);
                 java.io.OutputStream os = new java.io.FileOutputStream(out)) {
                byte[] buffer = new byte[65536];
                for (int n; (n = in.read(buffer)) > 0; ) os.write(buffer, 0, n);
            } catch (java.io.IOException ignored) {
            }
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
        mirrorNativeLibraries(new File(packageFolder, ".runtime/lib"), new File(packageFolder, "lib"));
        String profile = deviceProfileId(packageFolder);
        // XrImmersiveActivity always runs in :actstub1.
        int actIdx = panel ? allocateRootSlot(pkg, profile)
                : XrRuntime.reserveImmersiveSlot(host.getNoBackupFilesDir().getPath(), pkg, profile);
        if (!panel && actIdx != 1) throw new IOException("沉浸式应用进程正在使用中，请稍后重试");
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
                .putExtra("TARGET_SESSION", next.id)
                .putExtra(TARGET_CLASS, entry)
                .putExtra(TARGET_LABEL, labelOf(host, game))
                .putExtra(TARGET_APK, new File(new File(packageFolder, ".runtime"), "game.apk").getPath())
                .putExtra(TARGET_PACKAGE, pkg)
                .putExtra(TARGET_APP_CLASS, next.application == null ? "" : next.application)
                .putExtra(TARGET_NATIVE_DIR, new File(packageFolder, "lib").getPath())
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
        JSONObject config = guestConfig(folder);
        XrStubRoutes.enableRendererRoute(config.optBoolean("webViewRenderer", false));
        if (config.length() != 0)
            XrRuntime.configureQuota(config.optInt("quotaDataMb", 0),
                    config.optInt("quotaSystemMb", 0), config.optInt("quotaMemoryMb", 0));
    }
}
