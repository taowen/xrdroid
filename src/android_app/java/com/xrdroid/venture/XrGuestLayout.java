// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.os.Environment;
import java.io.File;

/** Single source of truth for a private package's storage roots.
 *
 * Sanbuff 1.6 lays a guest out under the host data directory as
 *   <dataDir>/virtual/<profile>/<package>   (0x17e238 / 0x2bccf4)
 * with the same "virtual" segment under the external Android/data root.
 * XrStubRuntime prepares the directory tree and seccomp path table from this
 * layout, while XrStubContext maps the guest's Context directories to the
 * same File objects. Keeping both on one resolved layout prevents a
 * device-protected or external-storage discrepancy between launch time and
 * runtime. */
final class XrGuestLayout {
    final File dataRoot, deviceRoot, externalFilesRoot, externalCacheRoot, obbRoot;

    private XrGuestLayout(File dataRoot, File deviceRoot, File externalFilesRoot,
                          File externalCacheRoot, File obbRoot) {
        this.dataRoot = dataRoot;
        this.deviceRoot = deviceRoot;
        this.externalFilesRoot = externalFilesRoot;
        this.externalCacheRoot = externalCacheRoot;
        this.obbRoot = obbRoot;
    }

    private static File guestRoot(File virtualBase, String profile, String pkg) {
        File base = profile == null || profile.isEmpty() ? virtualBase : new File(virtualBase, profile);
        return new File(base, pkg);
    }

    static XrGuestLayout resolve(Context base, String pkg, File gameFolder, String profile) {
        String hostPackage = base.getPackageName();
        ApplicationInfo host = base.getApplicationInfo();
        if (host == null || hostPackage == null || hostPackage.isEmpty())
            throw new IllegalStateException("Host application info unavailable");
        if (pkg == null || !pkg.matches("[A-Za-z0-9_]+(\\.[A-Za-z0-9_]+)+"))
            throw new IllegalStateException("Invalid game");
        String deviceProfile = profile == null ? "" : profile.trim();
        if (!deviceProfile.isEmpty() && !deviceProfile.matches("[A-Za-z0-9._-]+"))
            throw new IllegalStateException("Invalid device profile");
        String dataBase = host.dataDir;
        if (dataBase == null || dataBase.isEmpty())
            throw new IllegalStateException("Host data directory unavailable");
        String deviceBase = host.deviceProtectedDataDir;
        if (deviceBase == null || deviceBase.isEmpty()) deviceBase = dataBase;
        File dataRoot = guestRoot(new File(dataBase, "virtual"), deviceProfile, pkg);
        File deviceRoot = guestRoot(new File(deviceBase, "virtual"), deviceProfile, pkg);
        File externalFiles = null, externalCache = null;
        if (Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState())) {
            // Let Android provision the installed package's scoped storage,
            // then mirror the original <externalRoot>/virtual/<profile>/<pkg>
            // tree with separate files and cache leaves.
            File files = base.getExternalFilesDir(null);
            base.getExternalCacheDir();  // provision the cache leaf as well
            if (files != null) {
                File scoped = files.getParentFile();
                if (scoped != null) {
                    File external = guestRoot(new File(scoped, "virtual"), deviceProfile, pkg);
                    externalFiles = new File(external, "files");
                    externalCache = new File(external, "cache");
                }
            }
        }
        XrGuestLayout layout = new XrGuestLayout(dataRoot, deviceRoot, externalFiles, externalCache,
                new File(gameFolder, "obb"));
        android.util.Log.i("XrGame", "Guest layout pkg=" + pkg + " profile=" + deviceProfile
                + " data=" + dataRoot.getPath() + " device=" + deviceRoot.getPath()
                + " extFiles=" + (externalFiles == null ? "" : externalFiles.getPath())
                + " extCache=" + (externalCache == null ? "" : externalCache.getPath()));
        return layout;
    }
}
