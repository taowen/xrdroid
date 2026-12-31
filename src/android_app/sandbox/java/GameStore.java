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
    // The native registration table in seccomp.c has 16 entries.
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
            if (archives.size() > 16) throw new IOException("Too many OBB mappings");
        }
        return archives;
    }

    static String hostObbAlias(String obbName, String guestPkg) {
        if (obbName == null || guestPkg == null || HOST.equals(guestPkg)) return null;
        if (!obbName.startsWith("main.") && !obbName.startsWith("patch.")) return null;
        String suffix = "." + guestPkg + ".obb";
        if (!obbName.endsWith(suffix)) return null;
        return obbName.substring(0, obbName.length() - suffix.length()) + "." + HOST + ".obb";
    }

    static void expansions(Context context, File guest, String pkg, JSONArray files) throws Exception {
        boolean dex = new File(guest, "activity").isFile();
        Path index = guest.toPath().resolve("expansions");
        File obb = dex ? context.getObbDir()
                : new XrGuestLayout(context, pkg).obb;
        boolean hasPlan = false;
        for (int i = 0; i < files.length(); ++i) {
            if ("plan.json".equals(new File(files.getString(i)).getName())) {
                hasPlan = true;
                break;
            }
        }
        if (!hasPlan && obb != null) {
            Files.deleteIfExists(new File(obb, "plan.json").toPath());
        }
        if (files.length() == 0) {
            Files.deleteIfExists(index);
            return;
        }
        if (obb == null) throw new IOException("Expansion storage unavailable");
        Path folder = Files.createDirectories(obb.toPath());
        java.util.Map<Path, BasicFileAttributes> copies = new java.util.HashMap<>();
        TreeMap<String, String> archives = planExpansions(folder, files, copies);
        java.util.HashSet<String> wantedAliases = new java.util.HashSet<>();
        Path isolatedObb = null;
        if (dex) {
            isolatedObb = Files.createDirectories(new XrGuestLayout(context, pkg).obb.toPath());
            for (String obbName : archives.keySet()) {
                String alias = hostObbAlias(obbName, pkg);
                wantedAliases.add(alias != null ? alias : obbName);
            }
            String hostSuffix = "." + HOST + ".obb";
            try (java.nio.file.DirectoryStream<Path> entries = Files.newDirectoryStream(folder)) {
                for (Path existing : entries) {
                    String name = existing.getFileName().toString();
                    if (name.endsWith(hostSuffix)
                            && Files.isRegularFile(existing, LinkOption.NOFOLLOW_LINKS)
                            && Files.size(existing) == 0) {
                        Files.deleteIfExists(existing);
                    }
                }
            }
            try (java.nio.file.DirectoryStream<Path> entries = Files.newDirectoryStream(isolatedObb)) {
                for (Path existing : entries) {
                    String name = existing.getFileName().toString();
                    if (name.endsWith(".obb") && !wantedAliases.contains(name)
                            && Files.isRegularFile(existing, LinkOption.NOFOLLOW_LINKS)
                            && Files.size(existing) == 0) {
                        Files.deleteIfExists(existing);
                    }
                }
            }
        }
        for (int i = 0; i < files.length(); ++i) {
            File source = new File(files.getString(i));
            Path dest = folder.resolve(source.getName());
            if (source.getName().endsWith(".obb")) {
                if (!archives.containsKey(source.getName())) continue;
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
                if (dex && isolatedObb != null) {
                    String alias = hostObbAlias(source.getName(), pkg);
                    Path aliasPath = isolatedObb.resolve(alias != null ? alias : source.getName());
                    if (!Files.exists(aliasPath, LinkOption.NOFOLLOW_LINKS)) Files.createFile(aliasPath);
                }
                continue;
            }
            if (Files.isRegularFile(dest) && dest.toFile().length() == source.length()
                    && dest.toFile().lastModified() == source.lastModified()) continue;
            Path temp = Files.createTempFile(folder, ".venture-", ".tmp");
            try {
                Files.copy(source.toPath(), temp, StandardCopyOption.REPLACE_EXISTING);
                temp.toFile().setLastModified(source.lastModified());
                Files.move(temp, dest, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } finally {
                Files.deleteIfExists(temp);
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
