// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

// Sanbuff 1.6 virtual/<profile>/<package> directory layout inside Venture storage.
final class XrGuestLayout {
    final File root, files, cache, databases, sharedPrefs, codeCache, noBackup, tmpDir;
    final File externalRoot, externalFiles, externalCache, obb;

    private static File directory(File root, String child) throws IOException {
        File dir = new File(root, child);
        Files.createDirectories(dir.toPath());
        return dir;
    }

    private static String relative(String pkg) throws IOException {
        if (pkg == null || !pkg.matches("[A-Za-z0-9_]+(\\.[A-Za-z0-9_]+)+"))
            throw new IOException("Invalid game package");
        return "virtual/default/" + pkg;
    }

    static File saveDirectory(File dataDir, String pkg) throws IOException {
        return directory(dataDir, relative(pkg) + "/files");
    }

    XrGuestLayout(Context base, String pkg) throws IOException {
        String path = relative(pkg);
        File dataDir = base.getDataDir();
        root = directory(dataDir, path);
        files = saveDirectory(dataDir, pkg);
        cache = directory(base.getCacheDir(), path);
        databases = directory(root, "databases");
        sharedPrefs = directory(root, "shared_prefs");
        codeCache = directory(root, "code_cache");
        noBackup = directory(root, "no_backup");
        tmpDir = directory(root, "f_tmp_f");
        File external = base.getExternalFilesDir(null);
        File cacheRoot = base.getExternalCacheDir();
        externalRoot = external == null ? null : directory(external, path);
        externalFiles = external == null ? null : directory(external, path + "/files");
        externalCache = cacheRoot == null ? null : directory(cacheRoot, path);
        obb = external == null ? null : directory(external, path + "/obb");
    }
}
