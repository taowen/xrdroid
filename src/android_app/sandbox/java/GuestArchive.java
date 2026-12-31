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
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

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
        ActivityInfo entry = launcher(context.getPackageManager(), apk);
        if (!expectedPackage.equals(entry.packageName))
            throw new IOException("Venture APK does not match the selected game");
        extractNativeLibs(apk, stage);
        if ("android.app.NativeActivity".equals(entry.name)) {
            File library = new File(stage, "lib" + nativeEntry(entry) + ".so");
            if (!library.isFile()) throw new IOException("Missing ARM64 entry " + library.getName());
            if (!isArm64Elf(library)) throw new IOException("Invalid ARM64 entry " + library.getName());
            Files.move(library.toPath(), new File(stage, "entry.so").toPath());
        } else {
            try (ZipFile archive = new ZipFile(apk)) {
                if (archive.getEntry("classes.dex") == null) throw new IOException("Missing guest DEX");
            }
            Files.write(new File(stage, "activity").toPath(), entry.name.getBytes(java.nio.charset.StandardCharsets.UTF_8));
        }
        if (destination.exists() || !stage.renameTo(destination)) throw new IOException("Cannot publish guest");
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
    private static void extractNativeLibs(File apk, File stage) throws IOException {
        try (ZipFile archive = new ZipFile(apk)) {
            Enumeration<? extends ZipEntry> entries = archive.entries();
            while (entries.hasMoreElements()) {
                ZipEntry item = entries.nextElement();
                if (item.isDirectory() || !item.getName().startsWith(ABI)) continue;
                String name = item.getName().substring(ABI.length());
                if (!name.matches("lib[A-Za-z0-9_+.~-]+[.]so")) continue;
                // Use the host's XR adapters, including for guest dlopen calls.
                if (HOST_LIBRARIES.contains(name) || excludedFile(name, archive)) continue;
                try (InputStream in = archive.getInputStream(item)) {
                    copy(in, new File(stage, name));
                }
            }
        }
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

    private static ActivityInfo launcher(PackageManager pm, File apk) throws IOException {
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
