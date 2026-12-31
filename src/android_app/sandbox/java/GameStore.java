// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.List;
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

    private static void expansions(Context context, File guest, String pkg, JSONArray files) throws Exception {
        if (files.length() == 0) return;
        File obb = new File(guest, "activity").isFile() ? context.getObbDir()
                : new XrGuestLayout(context, pkg).obb;
        if (obb == null) throw new IOException("Expansion storage unavailable");
        Path folder = Files.createDirectories(obb.toPath());
        for (int i = 0; i < files.length(); ++i) {
            File source = new File(files.getString(i));
            if (!source.isFile() || source.getName().isEmpty()) throw new IOException("Missing expansion");
            Path dest = folder.resolve(source.getName());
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
            if (!guest.isDirectory()) {
                try (InputStream input = new FileInputStream(source)) {
                    GuestArchive.importGame(context, input, pkg, guest, digest);
                }
            } else if (!digest.equals(sha256(new File(guest, "base.apk")))) {
                throw new IOException("沙盒 APK 校验失败，请重新导入游戏");
            }
            GuestArchive.enforceLibraryPolicy(guest);
            GuestArchive.linkAdapters(context, guest);
            GuestArchive.prepareComponents(context, guest);
            expansions(context, guest, pkg, info.getJSONArray("files"));
            boolean launch = info.getBoolean("launch");
            Log.i("XRdroid", "Venture game ready " + pkg + " launch=" + launch);
            if (launch) {
                select(context, key);
                context.startActivity(new Intent(context, StubActivity.class).setAction(Intent.ACTION_MAIN)
                        .addCategory("org.khronos.openxr.intent.category.IMMERSIVE_HMD")
                        .addCategory("com.picovr.intent.category.VR").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            }
            return null;
        } catch (Exception e) {
            Log.e("XRdroid", "Venture game installation failed", e);
            return "游戏安装或启动失败 " + e.getMessage();
        }
    }
}
