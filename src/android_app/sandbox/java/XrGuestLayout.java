// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

// From XRDroid 923a288e XrGuestLayout, using Sanbuff 1.6's
// virtual/<profile>/<package> convention inside Venture storage.
final class XrGuestLayout {
    final File files, cache, externalFiles, externalCache, obb;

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
        files = saveDirectory(base.getDataDir(), pkg);
        cache = directory(base.getCacheDir(), path);
        File external = base.getExternalFilesDir(null);
        File cacheRoot = base.getExternalCacheDir();
        externalFiles = external == null ? null : directory(external, path + "/files");
        externalCache = cacheRoot == null ? null : directory(cacheRoot, path);
        obb = external == null ? null : directory(external, path + "/obb");
    }
}
