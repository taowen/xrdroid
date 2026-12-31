// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.CRC32;

/** Extract and validate one Venture library APK before publishing it. */
final class GuestArchive {
    private GuestArchive() {}

    private static final String ABI = "lib/arm64-v8a/";
    private static final List<String> HOST_LIBRARIES = Arrays.asList(
            "libopenxr_loader.so", "libvrapi.so", "libvrintegrationloader.so",
            "libventure_quest_layer.so", "libovrplatformloader.so", "libventure_gles.so");
    // Fixed import policy for bundled Frida Gadget. No inspection of
    // running processes or changes to the source APK.
    private static final List<String> EXCLUDED = Arrays.asList(
            "libfrda.so", "libfrda.config.so", "libfrida.so", "libfrida.config.so",
            "libfrida-gadget.so", "libfrida-gadget.config.so");

    static boolean excludedLibrary(String name) {
        return EXCLUDED.contains(System.mapLibraryName(name));
    }

    private static boolean excludedFile(String name, ZipFile zip) {
        return EXCLUDED.contains(name) || ("libscript.so".equals(name)
                && zip.getEntry(ABI + "libfrda.config.so") != null);
    }

    // Earlier imports may contain extracted copies. Remove just these cached
    // files before Android constructs a class loader for the new process.
    private static byte[] readExactEntry(ZipFile archive, ZipEntry item, byte[] buffer) throws IOException {
        int expected = (int) item.getSize();
        byte[] data = new byte[expected];
        int pos = 0;
        CRC32 crc = new CRC32();
        try (InputStream in = archive.getInputStream(item)) {
            int n;
            while ((n = in.read(buffer)) != -1) {
                if (pos + n > expected) throw new IOException("Oversized library " + item.getName());
                System.arraycopy(buffer, 0, data, pos, n);
                crc.update(buffer, 0, n);
                pos += n;
            }
        }
        if (pos != expected || crc.getValue() != item.getCrc())
            throw new IOException("Incomplete library " + item.getName());
        return data;
    }

    static void enforceLibraryPolicy(File guest) throws IOException {
        Path dir = guest.toPath();
        if (Files.isSymbolicLink(dir)) throw new IOException("Invalid guest directory");
        try (ZipFile zip = new ZipFile(dir.resolve("base.apk").toFile())) {
            for (String name : EXCLUDED) {
                boolean removed = Files.deleteIfExists(dir.resolve(name));
                if (removed || zip.getEntry(ABI + name) != null)
                    Log.i("XRdroid", "Excluded guest library " + name + " cached=" + removed);
            }
            if (excludedFile("libscript.so", zip) && Files.deleteIfExists(dir.resolve("libscript.so")))
                Log.i("XRdroid", "Excluded cached Frida script libscript.so");
        }
    }

    // AppComponentFactory is called before a Context is available in the
    // stub. Resolve class names here, including for already imported APKs.
    static void prepareComponents(Context context, File guest) throws IOException {
        Path dir = guest.toPath();
        if (!Files.isRegularFile(dir.resolve("activity"))) return;
        PackageInfo info = context.getPackageManager().getPackageArchiveInfo(dir.resolve("base.apk").toString(), 0);
        if (info == null || info.applicationInfo == null) throw new IOException("Missing guest application");
        String app = info.applicationInfo.className;
        String factory = info.applicationInfo.appComponentFactory;
        Path temp = Files.createTempFile(dir, "components", ".tmp");
        try {
            Files.write(temp, Arrays.asList(app == null ? "android.app.Application" : app,
                    factory == null ? "android.app.AppComponentFactory" : factory));
            Files.move(temp, dir.resolve("components"), StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    static void importGame(Context context, InputStream input, String expectedPackage,
                           File destination, String digest) throws IOException {
        File stage = new File(destination.getParentFile(), "importing");
        if (Files.isSymbolicLink(stage.toPath())) throw new IOException("Invalid import directory");
        if (stage.exists()) {
            File[] files = stage.listFiles();
            if (files == null) throw new IOException("Cannot inspect incomplete import");
            for (File file : files) Files.delete(file.toPath());
        } else {
            Files.createDirectory(stage.toPath());
        }
        File apk = new File(stage, "base.apk");
        copy(input, apk);
        if (!digest.equals(GameStore.sha256(apk)))
            throw new IOException("导入的 APK 校验失败");
        prepareCode(context, stage, expectedPackage);
        if (destination.exists() || !stage.renameTo(destination)) throw new IOException("Cannot publish guest");
    }

    // Both paths have already checked the private base.apk against the build digest.
    static void prepareCode(Context context, File dir, String expectedPackage) throws IOException {
        File apk = new File(dir, "base.apk");
        ActivityInfo entry = launcher(context.getPackageManager(), apk);
        if (!expectedPackage.equals(entry.packageName))
            throw new IOException("Venture APK does not match the selected game");
        prepareEntry(dir, entry);
    }

    static void prepareEntry(File dir, ActivityInfo entry) throws IOException {
        boolean nativeApp = "android.app.NativeActivity".equals(entry.name);
        String main = nativeApp ? "lib" + nativeEntry(entry) + ".so" : null;
        Path activity = dir.toPath().resolve("activity");
        try (ZipFile archive = new ZipFile(new File(dir, "base.apk"))) {
            if (!nativeApp && archive.getEntry("classes.dex") == null) throw new IOException("Missing guest DEX");
            extractNativeLibs(archive, dir.toPath(), main);
            if (nativeApp) {
                if (!isArm64Elf(new File(dir, "entry.so"))) throw new IOException("Invalid ARM64 entry " + main);
                if (Files.exists(activity, LinkOption.NOFOLLOW_LINKS))
                    throw new IOException("Unexpected DEX activity in native build");
                return;
            }
            byte[] bytes = entry.name.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            if (Files.isRegularFile(activity, LinkOption.NOFOLLOW_LINKS) && Files.size(activity) == bytes.length
                    && Arrays.equals(bytes, Files.readAllBytes(activity))) return;
            Path temp = Files.createTempFile(dir.toPath(), "activity", ".tmp");
            try {
                Files.write(temp, bytes);
                Files.move(temp, activity, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } finally {
                Files.deleteIfExists(temp);
            }
        }
    }

    // Unity resolves some libraries relative to the plugin's dladdr path,
    // outside ClassLoader.findLibrary. Link to the installed files so both
    // lookup routes use one loader instance. Android moves them on updates.
    static void linkAdapters(Context context, File guest) throws IOException {
        Path dir = guest.toPath();
        if (Files.isSymbolicLink(dir)) throw new IOException("Invalid guest directory");
        Path host = new File(context.getApplicationInfo().nativeLibraryDir).toPath();
        for (String name : HOST_LIBRARIES) {
            Path target = host.resolve(name);
            Path link = dir.resolve(name);
            if (!Files.isRegularFile(target)) throw new IOException("Missing adapter " + name);
            if (Files.isSymbolicLink(link) && Files.readSymbolicLink(link).equals(target)) continue;
            Path temp = dir.resolve("." + name + ".new");
            Files.deleteIfExists(temp);
            Files.createSymbolicLink(temp, target);
            Files.move(temp, link, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        }
    }

    // sanbuff-cpp AddAppActivity.extractNativeLibs, with strict basenames
    // and the XR libraries supplied by this host excluded.
    private static void extractNativeLibs(ZipFile archive, Path dir, String main) throws IOException {
        HashSet<String> seen = new HashSet<>();
        byte[] buffer = new byte[65536];
        Enumeration<? extends ZipEntry> entries = archive.entries();
        while (entries.hasMoreElements()) {
            ZipEntry item = entries.nextElement();
            if (item.isDirectory() || !item.getName().startsWith(ABI)) continue;
            String name = item.getName().substring(ABI.length());
            if (!name.matches("lib[A-Za-z0-9_+.~-]+[.]so")) continue;
            if (HOST_LIBRARIES.contains(name) || excludedFile(name, archive)) continue;
            if (!seen.add(name)) throw new IOException("Duplicate " + name);
            Path file = dir.resolve(name.equals(main) ? "entry.so" : name);
            if (intact(file, item, buffer, name)) continue;
            Path temp = Files.createTempFile(dir, "library", ".tmp");
            try {
            if (PhotonGlowPatcher.LIBRARY_NAME.equals(name)
                    && item.getSize() > 0 && item.getSize() <= PhotonGlowPatcher.MAX_BYTES) {
                byte[] data = readExactEntry(archive, item, buffer);
                PhotonGlowPatcher.patch(data);
                    try (FileOutputStream out = new FileOutputStream(temp.toFile())) {
                        if (!temp.toFile().setReadOnly()) throw new IOException("Could not seal " + name);
                        out.write(data);
                    }
                    if (Files.size(temp) != item.getSize())
                        throw new IOException("Incomplete library " + name);
                } else {
                    CRC32 crc = new CRC32();
                    try (InputStream in = archive.getInputStream(item);
                         FileOutputStream out = new FileOutputStream(temp.toFile())) {
                        if (!temp.toFile().setReadOnly()) throw new IOException("Could not seal " + name);
                        int n;
                        while ((n = in.read(buffer)) != -1) {
                            out.write(buffer, 0, n);
                            crc.update(buffer, 0, n);
                        }
                    }
                    if (Files.size(temp) != item.getSize() || crc.getValue() != item.getCrc())
                        throw new IOException("Incomplete library " + name);
                }
                Files.move(temp, file, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } finally {
                Files.deleteIfExists(temp);
            }
        }
        if (main != null && !seen.contains(main)) throw new IOException("Missing ARM64 entry " + main);
    }

    // ZIP CRC detects accidental cache damage. It is not an application identity.
    private static boolean intact(Path file, ZipEntry entry, byte[] buffer, String name) throws IOException {
        if (!Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS) || Files.size(file) != entry.getSize()
                || Files.isWritable(file)) return false;
        if (PhotonGlowPatcher.LIBRARY_NAME.equals(name)
                && entry.getSize() > 0 && entry.getSize() <= PhotonGlowPatcher.MAX_BYTES) {
            byte[] data = Files.readAllBytes(file);
            if (PhotonGlowPatcher.verifyCacheCrc(data, entry.getCrc())) return true;
            if (PhotonGlowPatcher.isPatchTarget(data)) return false;
        }
        CRC32 crc = new CRC32();
        try (InputStream in = Files.newInputStream(file, LinkOption.NOFOLLOW_LINKS)) {
            int n;
            while ((n = in.read(buffer)) != -1) crc.update(buffer, 0, n);
        }
        return crc.getValue() == entry.getCrc();
    }

    // sanbuff EngineSoLoader.isElf plus ELF64, little endian, EM_AARCH64.
    private static boolean isArm64Elf(File library) throws IOException {
        byte[] header = new byte[20];
        try (java.io.DataInputStream in = new java.io.DataInputStream(new FileInputStream(library))) {
            in.readFully(header);
        }
        return header[0] == 127 && header[1] == 'E' && header[2] == 'L' && header[3] == 'F'
                && header[4] == 2 && header[5] == 1 && (header[18] & 255) == 183 && header[19] == 0;
    }

    private static void copy(InputStream in, File file) throws IOException {
        if (!file.createNewFile()) throw new IOException("Duplicate " + file.getName());
        try (FileOutputStream out = new FileOutputStream(file)) {
            if (!file.setReadOnly()) throw new IOException("Could not seal " + file.getName());
            byte[] buffer = new byte[65536];
            int count;
            while ((count = in.read(buffer)) != -1) out.write(buffer, 0, count);
        }
    }

    static ActivityInfo launcher(PackageManager pm, File apk) throws IOException {
        PackageInfo info = pm.getPackageArchiveInfo(apk.getPath(),
                PackageManager.GET_ACTIVITIES | PackageManager.GET_META_DATA);
        if (info == null || info.activities == null) throw new IOException("Invalid game APK");
        ActivityInfo entry = ManifestFinder.findLauncher(pm, info, apk);
        Log.i("XRdroid", "Importing " + info.packageName + " / " + entry.name);
        return entry;
    }

    private static String nativeEntry(ActivityInfo activity) throws IOException {
        Bundle meta = activity.metaData == null ? Bundle.EMPTY : activity.metaData;
        String name = meta.getString("android.app.lib_name", "main");
        if (!name.matches("[A-Za-z0-9_+.~-]+") ||
                !"ANativeActivity_onCreate".equals(meta.getString("android.app.func_name", "ANativeActivity_onCreate")))
            throw new IOException("Unsupported NativeActivity entry");
        return name;
    }
}
