// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.zip.*;
import static java.nio.charset.StandardCharsets.UTF_8;

public final class AssetLayoutTest {
    private static void check(boolean value) {
        if (!value) throw new AssertionError();
    }

    private static File archive(Path dir, String name, String... pairs) throws IOException {
        Path path = dir.resolve(name);
        try (ZipOutputStream out = new ZipOutputStream(Files.newOutputStream(path))) {
            out.setComment("test footer");
            for (int i = 0; i < pairs.length; i += 2) {
                ZipEntry entry = new ZipEntry(pairs[i]);
                byte[] data = pairs[i + 1].getBytes(UTF_8);
                if (i == 0) {
                    CRC32 crc = new CRC32();
                    crc.update(data);
                    entry.setMethod(ZipEntry.STORED);
                    entry.setCrc(crc.getValue());
                    entry.setSize(data.length);
                }
                out.putNextEntry(entry);
                out.write(data);
                out.closeEntry();
            }
        }
        return path.toFile();
    }

    private static void reject(File apk, File bad) throws IOException {
        try (AssetLayout ignored = new AssetLayout(apk, List.of(bad))) {
            throw new AssertionError("Accepted " + bad);
        } catch (IOException expected) {}
    }

    private static void exercise(Path dir) throws Exception {
        String guid = "assets/bin/Data/unity_app_guid", settings = "assets/aa/settings.json";
        String bundle = "assets/aa/Android/test.bundle", extra = "assets/aa/Android/extra";
        File apk = archive(dir, "base.apk", guid, "guid", "classes.dex", "ignored", bundle, "old");
        File main = archive(dir, "main.obb", settings, "config", bundle, "main", extra, "extra");
        File patch = archive(dir, "patch.obb", bundle, "patch", "assets/new", "new");
        reject(apk, patch);
        reject(apk, Files.writeString(dir.resolve("bad.obb"), "invalid").toFile());
        byte[] a = Files.readAllBytes(apk.toPath()), b = Files.readAllBytes(main.toPath());
        byte[] c = Files.readAllBytes(patch.toPath());
        try (AssetLayout view = new AssetLayout(apk, List.of(main, patch))) {
            byte[] bytes = new byte[Math.toIntExact(view.size())];
            check(view.read(0, bytes.length, bytes) == bytes.length);
            byte[] expected = Arrays.copyOf(a, 32768 + c.length);
            System.arraycopy(b, 0, expected, 16384, b.length);
            System.arraycopy(c, 0, expected, 32768, c.length);
            check(Arrays.equals(expected, Arrays.copyOf(bytes, bytes.length - view.directorySize())));
            File merged = Files.write(dir.resolve("tiny.zip"), bytes).toFile();
            try (ZipFile zip = new ZipFile(merged)) {
                var entries = Map.of(guid, "guid", settings, "config", bundle, "patch",
                                     extra, "extra", "assets/new", "new");
                check(zip.size() == entries.size());
                for (var pair : entries.entrySet()) {
                    try (var in = zip.getInputStream(zip.getEntry(pair.getKey()))) {
                        check(pair.getValue().equals(new String(in.readAllBytes(), UTF_8)));
                    }
                }
            }
            try (var pool = Executors.newFixedThreadPool(8)) {
                List<Future<?>> tasks = new ArrayList<>();
                for (int i = 0; i < 32; i++) {
                    Random rnd = new Random(i);
                    tasks.add(pool.submit(() -> {
                        byte[] buf = new byte[4096];
                        for (int j = 0; j < 250; j++) {
                            int off = rnd.nextInt(bytes.length + 128);
                            int size = rnd.nextInt(buf.length + 1);
                            int n = view.read(off, size, buf);
                            check(n == Math.max(0, Math.min(size, bytes.length - off)));
                            if (n > 0) check(Arrays.equals(buf, 0, n, bytes, off, off + n));
                        }
                        return null;
                    }));
                }
                for (var task : tasks) task.get();
            }
        }
        check(Arrays.equals(a, Files.readAllBytes(apk.toPath())));
        check(Arrays.equals(b, Files.readAllBytes(main.toPath())));
        check(Arrays.equals(c, Files.readAllBytes(patch.toPath())));
    }

    public static void main(String[] args) throws Exception {
        Path dir = Files.createTempDirectory("asset-layout-");
        try {
            exercise(dir);
            System.out.println("PASS: APK/main/patch, invalid inputs, 8000 reads, unchanged sources");
        } finally {
            try (var files = Files.list(dir)) {
                for (Path file : files.toList()) Files.delete(file);
            }
            Files.delete(dir);
        }
    }
}
