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
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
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

    private static boolean ensureSymlink(Path link, Path target) throws IOException {
        if (Files.isSymbolicLink(link) && Files.readSymbolicLink(link).equals(target)) {
            return false;
        }
        boolean removed = Files.deleteIfExists(link);
        Path temp = link.resolveSibling("." + link.getFileName() + ".new");
        Files.deleteIfExists(temp);
        Files.createSymbolicLink(temp, target);
        Files.move(temp, link, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        return removed;
    }

    static void enforceLibraryPolicy(Context context, File guest) throws IOException {
        Path dir = guest.toPath();
        if (Files.isSymbolicLink(dir)) throw new IOException("Invalid guest directory");
        Path stubTarget = new File(context.getApplicationInfo().nativeLibraryDir,
                "libxrdroid_ignored.so").toPath();
        boolean hasStub = Files.isRegularFile(stubTarget);
        try (ZipFile zip = new ZipFile(dir.resolve("base.apk").toFile())) {
            for (String name : EXCLUDED) {
                Path link = dir.resolve(name);
                boolean inApk = zip.getEntry(ABI + name) != null;
                boolean removed = (inApk && hasStub)
                        ? ensureSymlink(link, stubTarget)
                        : Files.deleteIfExists(link);
                if (removed || inApk) {
                    Log.i("XRdroid", "Excluded guest library " + name + " cached=" + removed
                            + " stubbed=" + (inApk && hasStub));
                }
            }
            if (excludedFile("libscript.so", zip)) {
                Path link = dir.resolve("libscript.so");
                boolean removed = hasStub
                        ? ensureSymlink(link, stubTarget)
                        : Files.deleteIfExists(link);
                if (removed) Log.i("XRdroid", "Excluded cached Frida script libscript.so");
            }
        }
    }

    private static long hostUpdateTime(Context context) {
        try {
            PackageInfo self = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            return self == null ? 0L : self.lastUpdateTime;
        } catch (PackageManager.NameNotFoundException ignored) {
            return 0L;
        }
    }

    private static String expectedStamp(Context context, File apk) {
        return apk.length() + "\n" + apk.lastModified() + "\n" + hostUpdateTime(context);
    }

    static boolean isPrepared(Context context, File guest) {
        Path dir = guest.toPath();
        Path apkPath = dir.resolve("base.apk");
        Path readyPath = dir.resolve(".ready");
        try {
            if (!Files.isRegularFile(apkPath, LinkOption.NOFOLLOW_LINKS) || apkPath.toFile().canWrite()) return false;
            if (!Files.isRegularFile(readyPath, LinkOption.NOFOLLOW_LINKS)) return false;
            String actual = new String(Files.readAllBytes(readyPath), StandardCharsets.UTF_8);
            return expectedStamp(context, apkPath.toFile()).equals(actual);
        } catch (IOException ignored) {
            return false;
        }
    }

    static void markPrepared(Context context, File guest) throws IOException {
        Path dir = guest.toPath();
        Path readyPath = dir.resolve(".ready");
        String stamp = expectedStamp(context, dir.resolve("base.apk").toFile());
        Path temp = Files.createTempFile(dir, ".ready-", ".tmp");
        try {
            Files.write(temp, stamp.getBytes(StandardCharsets.UTF_8));
            Files.move(temp, readyPath, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    static void importGame(Context context, File source, String expectedPackage,
                           File destination) throws IOException {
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
        boolean linked = false;
        if (!Files.isSymbolicLink(source.toPath())) {
            try {
                // Android 14+ W^X requires DEX/APK files loaded by DexClassLoader to be read-only.
                source.setReadOnly();
                if (!source.canWrite()) {
                    Files.createLink(apk.toPath(), source.toPath());
                    linked = true;
                    Log.i("XRdroid", "Linked original APK zero-copy: " + source.getName());
                }
            } catch (IOException | SecurityException | UnsupportedOperationException ignored) {
                Files.deleteIfExists(apk.toPath());
            }
        }
        if (!linked) {
            copy(source, apk);
            Log.i("XRdroid", "Copied original APK into sandbox: " + source.getName());
        }
        prepareCode(context, stage, expectedPackage);
        enforceLibraryPolicy(context, stage);
        markPrepared(context, stage);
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
        try (ZipFile archive = new ZipFile(new File(dir, "base.apk"))) {
            if (!nativeApp && archive.getEntry("classes.dex") == null) throw new IOException("Missing guest DEX");
            extractNativeLibs(archive, dir.toPath(), main);
            Files.deleteIfExists(dir.toPath().resolve("entry.so"));
            if (nativeApp && !isArm64Elf(new File(dir, main))) {
                throw new IOException("Invalid ARM64 entry " + main);
            }
        }
    }

    private static final long PLATFORM_LOADER_SCAN_LIMIT = 16L << 20;
    private static final byte[] EXPORT_PLATFORM_INIT =
            "ovr_PlatformInitializeAndroid".getBytes(StandardCharsets.US_ASCII);
    private static final byte[] EXPORT_PLATFORM_INIT_ASYNC =
            "ovr_PlatformInitializeAndroidAsynchronous".getBytes(StandardCharsets.US_ASCII);

    private static int readU16(byte[] b, int off) {
        return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8);
    }

    private static long readU32(byte[] b, int off) {
        return (b[off] & 0xFFL)
                | ((b[off + 1] & 0xFFL) << 8)
                | ((b[off + 2] & 0xFFL) << 16)
                | ((b[off + 3] & 0xFFL) << 24);
    }

    private static long readI64(byte[] b, int off) {
        return (b[off] & 0xFFL)
                | ((b[off + 1] & 0xFFL) << 8)
                | ((b[off + 2] & 0xFFL) << 16)
                | ((b[off + 3] & 0xFFL) << 24)
                | ((b[off + 4] & 0xFFL) << 32)
                | ((b[off + 5] & 0xFFL) << 40)
                | ((b[off + 6] & 0xFFL) << 48)
                | ((b[off + 7] & 0xFFL) << 56);
    }

    private static boolean rangeOk(int len, long off, long size) {
        return off >= 0 && size >= 0 && off <= len && size <= len - off;
    }

    private static boolean matchesCString(byte[] b, int off, int limit, byte[] needle) {
        if (off < 0 || off + needle.length >= limit) return false;
        for (int i = 0; i < needle.length; i++) {
            if (b[off + i] != needle[i]) return false;
        }
        return b[off + needle.length] == 0;
    }

    // Mirrors src/common/android/native_host.cpp + elf.cpp (is_platform_loader).
    private static boolean hasPlatformInitExport(byte[] b) {
        if (b.length < 64 || b[0] != 0x7F || b[1] != 'E' || b[2] != 'L' || b[3] != 'F'
                || b[4] != 2 || b[5] != 1) {
            return false;
        }
        long shoff = readI64(b, 0x28);
        int shentsize = readU16(b, 0x3A);
        int shnum = readU16(b, 0x3C);
        if (shentsize < 64 || shnum <= 0 || !rangeOk(b.length, shoff, (long) shentsize * shnum)) {
            return false;
        }
        for (int i = 0; i < shnum; i++) {
            int sh = (int) (shoff + (long) i * shentsize);
            if (readU32(b, sh + 4) != 11L) continue; // SHT_DYNSYM
            int link = (int) readU32(b, sh + 0x28);
            long symOff = readI64(b, sh + 0x18);
            long symSize = readI64(b, sh + 0x20);
            long symEntSize = readI64(b, sh + 0x38);
            if (link < 0 || link >= shnum || symEntSize < 24 || !rangeOk(b.length, symOff, symSize)) {
                continue;
            }
            int strSh = (int) (shoff + (long) link * shentsize);
            if (readU32(b, strSh + 4) != 3L) continue; // SHT_STRTAB
            long strOff = readI64(b, strSh + 0x18);
            long strSize = readI64(b, strSh + 0x20);
            if (!rangeOk(b.length, strOff, strSize)) continue;
            int strLimit = (int) (strOff + strSize);
            long end = symOff + symSize;
            for (long at = symOff + symEntSize; at + symEntSize <= end; at += symEntSize) {
                int pos = (int) at;
                long stName = readU32(b, pos);
                int stInfo = b[pos + 4] & 0xFF;
                int stShndx = readU16(b, pos + 6);
                int binding = (stInfo >> 4) & 0xF;
                int type = stInfo & 0xF;
                if (stShndx == 0 || (binding != 1 && binding != 2) || (type != 1 && type != 2)) {
                    continue;
                }
                if (stName >= strSize) continue;
                int nameOff = (int) (strOff + stName);
                if (matchesCString(b, nameOff, strLimit, EXPORT_PLATFORM_INIT)
                        || matchesCString(b, nameOff, strLimit, EXPORT_PLATFORM_INIT_ASYNC)) {
                    return true;
                }
            }
        }
        return false;
    }

    private static boolean isBundledPlatformLoader(Path file, String name) {
        if (name.startsWith("libaot-")) return false;
        try {
            long size = Files.size(file);
            if (size <= 0 || size > PLATFORM_LOADER_SCAN_LIMIT) return false;
            return hasPlatformInitExport(Files.readAllBytes(file));
        } catch (IOException ignored) {
            return false;
        }
    }

    // Only link host adapters that are NOT declared inside base.apk.
    // APK-provided libraries stay verbatim on disk so guest self-integrity
    // checks see the real file; seccomp redirects linker64 opens to host shims.
    static void linkAdapters(Context context, File guest) throws IOException {
        Path dir = guest.toPath();
        if (Files.isSymbolicLink(dir)) throw new IOException("Invalid guest directory");
        Path host = new File(context.getApplicationInfo().nativeLibraryDir).toPath();
        HashSet<String> inApk = new HashSet<>();
        File apk = dir.resolve("base.apk").toFile();
        if (apk.isFile()) {
            try (ZipFile archive = new ZipFile(apk)) {
                Enumeration<? extends ZipEntry> entries = archive.entries();
                while (entries.hasMoreElements()) {
                    ZipEntry item = entries.nextElement();
                    if (item.isDirectory() || !item.getName().startsWith(ABI)) continue;
                    inApk.add(item.getName().substring(ABI.length()));
                }
            }
        }
        for (String name : HOST_LIBRARIES) {
            if (inApk.contains(name)) continue;
            Path target = host.resolve(name);
            Path link = dir.resolve(name);
            if (!Files.isRegularFile(target)) throw new IOException("Missing adapter " + name);
            ensureSymlink(link, target);
        }
        Path platformTarget = host.resolve("libovrplatformloader.so");
        if (Files.isRegularFile(platformTarget) && !inApk.contains("libovrplatform.so")) {
            ensureSymlink(dir.resolve("libovrplatform.so"), platformTarget);
        }
    }

    // Map verbatim APK-provided host/platform libraries to host HLE shims
    // for linker64-only seccomp redirection (leaving filesystem views untouched).
    static Map<String, String> linkerRedirects(Context context, File buildDir) throws IOException {
        Map<String, String> redirects = new LinkedHashMap<>();
        if (context == null || buildDir == null || !buildDir.isDirectory()) return redirects;
        Path dir = buildDir.toPath();
        Path host = new File(context.getApplicationInfo().nativeLibraryDir).toPath();
        Path platformTarget = host.resolve("libovrplatformloader.so");
        boolean hasPlatformTarget = Files.isRegularFile(platformTarget);
        File apk = dir.resolve("base.apk").toFile();
        if (!apk.isFile()) return redirects;
        try (ZipFile archive = new ZipFile(apk)) {
            Enumeration<? extends ZipEntry> entries = archive.entries();
            while (entries.hasMoreElements()) {
                ZipEntry item = entries.nextElement();
                if (item.isDirectory() || !item.getName().startsWith(ABI)) continue;
                String name = item.getName().substring(ABI.length());
                if (!name.matches("lib[A-Za-z0-9_+.~-]+[.]so") || excludedFile(name, archive)) continue;
                Path guestFile = dir.resolve(name);
                if (!Files.isRegularFile(guestFile, LinkOption.NOFOLLOW_LINKS)) continue;
                Path target = null;
                if (HOST_LIBRARIES.contains(name)) {
                    Path candidate = host.resolve(name);
                    if (Files.isRegularFile(candidate)) target = candidate;
                } else if (hasPlatformTarget && isBundledPlatformLoader(guestFile, name)) {
                    target = platformTarget;
                }
                if (target != null) {
                    redirects.put(guestFile.toString(), target.toString());
                    Log.i("XRdroid", "Linker redirect " + name + " -> " + target.getFileName());
                }
            }
        }
        return redirects;
    }

    // sanbuff-cpp AddAppActivity.extractNativeLibs, with strict basenames.
    // Keep all non-excluded APK libraries verbatim on disk for integrity checks.
    private static void extractNativeLibs(ZipFile archive, Path dir, String main) throws IOException {
        HashSet<String> seen = new HashSet<>();
        byte[] buffer = new byte[65536];
        Enumeration<? extends ZipEntry> entries = archive.entries();
        while (entries.hasMoreElements()) {
            ZipEntry item = entries.nextElement();
            if (item.isDirectory() || !item.getName().startsWith(ABI)) continue;
            String name = item.getName().substring(ABI.length());
            if (!name.matches("lib[A-Za-z0-9_+.~-]+[.]so")) continue;
            if (excludedFile(name, archive)) continue;
            if (!seen.add(name)) throw new IOException("Duplicate " + name);
            Path file = dir.resolve(name);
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

    private static void copy(File source, File file) throws IOException {
        if (!file.createNewFile()) throw new IOException("Duplicate " + file.getName());
        try (InputStream in = new FileInputStream(source); FileOutputStream out = new FileOutputStream(file)) {
            if (!file.setReadOnly()) throw new IOException("Could not seal " + file.getName());
            byte[] buffer = new byte[131072];
            int count;
            while ((count = in.read(buffer)) != -1) {
                out.write(buffer, 0, count);
            }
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
