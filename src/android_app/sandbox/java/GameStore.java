// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.ActivityManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.os.Process;
import android.util.Log;
import com.xrdroid.venture.SandboxSession;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.List;
import java.util.TreeMap;
import org.json.JSONArray;
import org.json.JSONObject;

/** Venture library -> private game files -> the same APK's :stub1 process. */
public final class GameStore {
    private GameStore() {}
    private static final String HOST = "com.xrdroid.venture";
    private static final String PACKAGE = "[A-Za-z0-9_]+([.][A-Za-z0-9_]+)+";

    private static Path root(File files) {
        return files.toPath().resolve("virtual");
    }

    static File active(File files) {
        try {
            Path base = root(files);
            String key = new String(Files.readAllBytes(base.resolve("active")), StandardCharsets.UTF_8);
            if (!key.matches(PACKAGE + "/[0-9a-f-]+")) throw new IOException("Invalid game selection");
            File dir = base.resolve(key).toFile();
            if (!new File(dir, "base.apk").isFile()) throw new IOException("Missing game APK");
            return dir;
        } catch (IOException e) {
            throw new IllegalStateException("Cannot open Venture game", e);
        }
    }

    private static boolean isActiveBuild(File files, String key) {
        try {
            return active(files).toPath().equals(root(files).resolve(key));
        } catch (IllegalStateException ignored) {
            return false;
        }
    }

    private static boolean isGuestComponent(ComponentName cn) {
        return cn != null && cn.getClassName().startsWith("com.xrdroid.sandbox.");
    }

    private static void stopRunningGuest(Context context, String nextPkg) {
        ActivityManager am = context.getSystemService(ActivityManager.class);
        if (am == null) {
            SandboxSession.reset();
            return;
        }
        java.util.ArrayList<Integer> stubPids = new java.util.ArrayList<>();
        List<ActivityManager.RunningAppProcessInfo> running = am.getRunningAppProcesses();
        if (running != null) {
            for (ActivityManager.RunningAppProcessInfo process : running) {
                if ((HOST + ":stub1").equals(process.processName)
                        && process.uid == Process.myUid()) {
                    stubPids.add(process.pid);
                }
            }
        }
        List<ActivityManager.AppTask> tasks = am.getAppTasks();
        if (tasks != null) {
            for (ActivityManager.AppTask task : tasks) {
                try {
                    ActivityManager.RecentTaskInfo ti = task.getTaskInfo();
                    if (ti == null) continue;
                    boolean guestTask = isGuestComponent(ti.baseActivity)
                            || isGuestComponent(ti.topActivity)
                            || (ti.baseIntent != null && isGuestComponent(ti.baseIntent.getComponent()));
                    if (guestTask) task.finishAndRemoveTask();
                } catch (RuntimeException ignored) {
                }
            }
        }
        for (int pid : stubPids) {
            Process.killProcess(pid);
            Log.i("XRdroid", "Stopped previous guest process pid=" + pid + " before launching " + nextPkg);
        }
        SandboxSession.reset();
        if (stubPids.isEmpty()) return;
        for (int i = 0; i < 40; ++i) {
            boolean alive = false;
            List<ActivityManager.RunningAppProcessInfo> now = am.getRunningAppProcesses();
            if (now != null) {
                for (ActivityManager.RunningAppProcessInfo process : now) {
                    if ((HOST + ":stub1").equals(process.processName)
                            && process.uid == Process.myUid()) {
                        alive = true;
                        break;
                    }
                }
            }
            if (!alive) break;
            try {
                Thread.sleep(50);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
                break;
            }
        }
    }

    private static void select(Context context, String key) throws IOException {
        Path base = root(context.getFilesDir());
        List<ActivityManager.RunningAppProcessInfo> running =
                context.getSystemService(ActivityManager.class).getRunningAppProcesses();
        if (running != null) {
            for (ActivityManager.RunningAppProcessInfo process : running) {
                if (!(HOST + ":stub1").equals(process.processName)) continue;
                if (active(context.getFilesDir()).toPath().equals(base.resolve(key))) return;
                throw new IOException("请先退出正在运行的游戏。");
            }
        }
        Path temp = Files.createTempFile(base, "active-", ".tmp");
        try {
            Files.write(temp, key.getBytes(StandardCharsets.UTF_8));
            Files.move(temp, base.resolve("active"), StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    // Validate the whole plan before converting any previous installation.
    // The native registration table in seccomp_internal.h has 48 entries.
    private static TreeMap<String, String> planExpansions(Path folder, JSONArray files,
            java.util.Map<Path, BasicFileAttributes> copies) throws Exception {
        TreeMap<String, String> archives = new TreeMap<>();
        java.util.HashSet<String> names = new java.util.HashSet<>();
        for (int i = 0; i < files.length(); ++i) {
            File source = new File(files.getString(i));
            String name = source.getName();
            if (!source.isFile() || name.isEmpty()) throw new IOException("Missing expansion");
            if (!names.add(name)) throw new IOException("Duplicate expansion name: " + name);
            if (!name.endsWith(".obb")) continue;
            if (source.getPath().contains("\n") || source.getPath().contains("\r")
                    || !source.isAbsolute() || Files.isSymbolicLink(source.toPath()) || source.length() == 0)
                throw new IOException("Invalid OBB source");
            Path dest = folder.resolve(name);
            if (Files.isSymbolicLink(dest)) throw new IOException("Invalid OBB destination");
            if (Files.exists(dest)) {
                if (!Files.isRegularFile(dest)) throw new IOException("Invalid OBB destination");
                if (Files.isSameFile(source.toPath(), dest)) continue;
                BasicFileAttributes before = Files.readAttributes(dest, BasicFileAttributes.class,
                        LinkOption.NOFOLLOW_LINKS);
                if (before.size() != 0) {
                    if (before.size() != source.length() || !sha256(source).equals(sha256(dest.toFile())))
                        throw new IOException("Existing OBB differs from the library: " + name);
                    copies.put(dest, before);
                }
            }
            archives.put(name, source.getPath());
            if (archives.size() > 48) throw new IOException("Too many OBB mappings");
        }
        return archives;
    }

    private static void pruneObbView(Path obbView, java.util.Set<String> wantedNames) throws IOException {
        if (!Files.isDirectory(obbView)) return;
        try (java.nio.file.DirectoryStream<Path> entries = Files.newDirectoryStream(obbView)) {
            for (Path existing : entries) {
                String name = existing.getFileName().toString();
                if (wantedNames != null && wantedNames.contains(name)) continue;
                if (Files.isSymbolicLink(existing)) {
                    Files.deleteIfExists(existing);
                } else if (name.endsWith(".obb")
                        && Files.isRegularFile(existing, LinkOption.NOFOLLOW_LINKS)
                        && Files.size(existing) == 0) {
                    Files.deleteIfExists(existing);
                }
            }
        }
    }

    static void expansions(Context context, File guest, String pkg, JSONArray files) throws Exception {
        Path index = guest.toPath().resolve("expansions");
        Path obbView = guest.toPath().resolve("obb_view");
        XrGuestLayout layout = new XrGuestLayout(context, pkg);
        File obb = layout.obb;
        File hostObb = context.getObbDir();
        if (obb != null) {
            Files.deleteIfExists(new File(obb, "plan.json").toPath());
            Files.deleteIfExists(new File(obb, "venture-settings.json").toPath());
        }
        boolean hasPlan = false;
        boolean hasSettings = false;
        for (int i = 0; i < files.length(); ++i) {
            String name = new File(files.getString(i)).getName();
            if ("plan.json".equals(name)) hasPlan = true;
            if ("venture-settings.json".equals(name)) hasSettings = true;
        }
        if (!hasPlan && hostObb != null) {
            Files.deleteIfExists(new File(hostObb, "plan.json").toPath());
        }
        if (!hasSettings && hostObb != null) {
            Files.deleteIfExists(new File(hostObb, "venture-settings.json").toPath());
        }
        if (files.length() == 0) {
            pruneObbView(obbView, null);
            Files.deleteIfExists(index);
            return;
        }
        Path folder = Files.createDirectories(obbView);
        java.util.Map<Path, BasicFileAttributes> copies = new java.util.HashMap<>();
        TreeMap<String, String> archives = planExpansions(folder, files, copies);
        java.util.HashSet<String> wantedNames = new java.util.HashSet<>(archives.keySet());
        for (int i = 0; i < files.length(); ++i) {
            String name = new File(files.getString(i)).getName();
            if (name.endsWith(".obb") || "plan.json".equals(name) || "venture-settings.json".equals(name)) continue;
            wantedNames.add(name);
        }
        pruneObbView(folder, wantedNames);
        // Clean legacy 0-byte OBB markers from layout.obb and Venture's top-level OBB directory.
        if (obb != null && obb.isDirectory() && !obb.toPath().equals(folder)) {
            try (java.nio.file.DirectoryStream<Path> entries = Files.newDirectoryStream(obb.toPath())) {
                for (Path existing : entries) {
                    String name = existing.getFileName().toString();
                    if (name.endsWith(".obb")
                            && Files.isRegularFile(existing, LinkOption.NOFOLLOW_LINKS)
                            && Files.size(existing) == 0) {
                        Files.deleteIfExists(existing);
                    }
                }
            }
        }
        if (hostObb != null && hostObb.isDirectory() && !hostObb.toPath().equals(folder)) {
            try (java.nio.file.DirectoryStream<Path> entries = Files.newDirectoryStream(hostObb.toPath())) {
                for (Path existing : entries) {
                    String name = existing.getFileName().toString();
                    if (name.endsWith(".obb")
                            && Files.isRegularFile(existing, LinkOption.NOFOLLOW_LINKS)
                            && Files.size(existing) == 0) {
                        Files.deleteIfExists(existing);
                    }
                }
            }
        }
        Path assetFolder = hostObb != null ? Files.createDirectories(hostObb.toPath()) : null;
        for (int i = 0; i < files.length(); ++i) {
            File source = new File(files.getString(i));
            String name = source.getName();
            if (name.endsWith(".obb")) {
                Path dest = folder.resolve(name);
                if (!archives.containsKey(name)) continue;
                BasicFileAttributes before = copies.get(dest);
                if (before == null && !Files.exists(dest)) Files.createFile(dest);
                BasicFileAttributes now = Files.readAttributes(dest, BasicFileAttributes.class,
                        LinkOption.NOFOLLOW_LINKS);
                if (!now.isRegularFile() || (before == null && now.size() != 0))
                    throw new IOException("OBB changed during import");
                if (before != null) {
                    if (now.size() != before.size() || !now.lastModifiedTime().equals(before.lastModifiedTime())
                            || !java.util.Objects.equals(now.fileKey(), before.fileKey()))
                        throw new IOException("OBB changed during import");
                    Path marker = Files.createTempFile(folder, ".venture-", ".tmp");
                    try {
                        Files.move(marker, dest, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
                    } finally {
                        Files.deleteIfExists(marker);
                    }
                }
                continue;
            }
            // Route plan.json and venture-settings.json strictly to Venture's host OBB directory
            // (never into obb_view, so games like Gorilla Tag see a clean OBB folder).
            if ("venture-settings.json".equals(name) || "plan.json".equals(name)) {
                if (assetFolder == null) continue;
                Path dest = assetFolder.resolve(name);
                Path temp = Files.createTempFile(assetFolder, ".venture-", ".tmp");
                try {
                    Files.copy(source.toPath(), temp, StandardCopyOption.REPLACE_EXISTING);
                    temp.toFile().setLastModified(source.lastModified());
                    Files.move(temp, dest, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
                } finally {
                    Files.deleteIfExists(temp);
                }
                continue;
            }
            // Zero-copy POSIX symlink in internal obb_view for non-.obb game data files
            // (e.g. Beat Saber DLC, Real VR Fishing bundles, ACNexusVR data, H3VR2 .hdog).
            if (!source.isAbsolute() || Files.isSymbolicLink(source.toPath())) continue;
            Path dest = folder.resolve(name);
            if (Files.isSymbolicLink(dest) && Files.readSymbolicLink(dest).equals(source.toPath())) continue;
            Path tempLink = folder.resolve(".lnk-" + i + "-" + System.nanoTime() + ".tmp");
            Files.deleteIfExists(tempLink);
            try {
                Files.createSymbolicLink(tempLink, source.toPath());
                Files.move(tempLink, dest, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } finally {
                Files.deleteIfExists(tempLink);
            }
        }
        if (!archives.isEmpty()) {
            Path temp = Files.createTempFile(guest.toPath(), "expansions-", ".tmp");
            try {
                Files.write(temp, archives.values());
                Files.move(temp, index, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } finally {
                Files.deleteIfExists(temp);
            }
        } else Files.deleteIfExists(index);
    }

    static String sha256(File file) throws IOException {
        MessageDigest digest;
        try {
            digest = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
        try (InputStream in = new FileInputStream(file)) {
            byte[] buffer = new byte[131072];
            int n;
            while ((n = in.read(buffer)) != -1) digest.update(buffer, 0, n);
        }
        StringBuilder result = new StringBuilder(64);
        for (byte b : digest.digest())
            result.append(Character.forDigit((b & 255) >>> 4, 16)).append(Character.forDigit(b & 15, 16));
        return result.toString();
    }

    public static synchronized String install(Context context, String request) {
        try {
            if (!HOST.equals(context.getPackageName())) throw new IOException("Invalid launcher");
            JSONObject info = new JSONObject(request);
            File source = new File(info.getString("apk"));
            String pkg = info.getString("package");
            PackageInfo archive = context.getPackageManager().getPackageArchiveInfo(source.getPath(), 0);
            if (archive == null || !pkg.matches(PACKAGE) || !pkg.equals(archive.packageName))
                throw new IOException("APK 与游戏库记录不匹配");
            long size = info.getLong("size");
            String version = info.getString("versionCode");
            if ((size > 0 && source.length() != size) || (!version.isEmpty() && !"0".equals(version)
                    && !version.equals(Long.toString(archive.getLongVersionCode()))))
                throw new IOException("APK 大小或版本与游戏库记录不匹配");
            // Import checksums identify content, not store ownership. Store
            // downloads may have no recorded digest, so hash their actual bytes.
            String digest = info.getString("sha256");
            if (digest.isEmpty()) digest = sha256(source);
            if (!digest.matches("[a-f0-9]{64}")) throw new IOException("Invalid APK checksum");
            // Install to a new directory before switching builds. Keep the last
            // usable version available if an update fails or is interrupted.
            String key = pkg + "/" + Long.toHexString(archive.getLongVersionCode()) + "-"
                    + digest;
            Path base = root(context.getFilesDir());
            Files.createDirectories(base.resolve(pkg));
            File guest = base.resolve(key).toFile();
            if (Files.isSymbolicLink(base.resolve(pkg)) || Files.isSymbolicLink(guest.toPath()))
                throw new IOException("Invalid guest directory");
            if (!guest.isDirectory()) {
                try (InputStream input = new FileInputStream(source)) {
                    GuestArchive.importGame(context, input, pkg, guest, digest);
                }
            } else {
                File cached = new File(guest, "base.apk");
                if (!Files.isRegularFile(cached.toPath(), LinkOption.NOFOLLOW_LINKS)
                        || !digest.equals(sha256(cached)))
                    throw new IOException("沙盒 APK 校验失败，请重新导入游戏");
                GuestArchive.prepareCode(context, guest, pkg);
            }
            GuestArchive.enforceLibraryPolicy(guest);
            GuestArchive.linkAdapters(context, guest);
            GuestArchive.prepareComponents(context, guest);
            expansions(context, guest, pkg, info.getJSONArray("files"));
            boolean launch = info.getBoolean("launch");
            Log.i("XRdroid", "Venture game ready " + pkg + " launch=" + launch);
            if (launch) {
                String scope = info.getString("ownerScope");
                if (!isActiveBuild(context.getFilesDir(), key) || !SandboxSession.canReuse(key, scope)) {
                    stopRunningGuest(context, pkg);
                }
                SandboxSession session = scope.isEmpty()
                        ? SandboxSession.beginLocal(key, info, archive.getLongVersionCode())
                        : SandboxSession.beginStore(key, scope, info, archive.getLongVersionCode());
                try {
                    select(context, key);
                    context.startActivity(new Intent(context, StubActivity.class).setAction(Intent.ACTION_MAIN)
                            .addCategory("org.khronos.openxr.intent.category.IMMERSIVE_HMD")
                            .addCategory("com.picovr.intent.category.VR").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                } catch (Exception failure) {
                    SandboxSession.cancel(session);
                    throw failure;
                }
            }
            return null;
        } catch (Exception e) {
            Log.e("XRdroid", "Venture game installation failed", e);
            return "游戏安装或启动失败 " + e.getMessage();
        }
    }
}
