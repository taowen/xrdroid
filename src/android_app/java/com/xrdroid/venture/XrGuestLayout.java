// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.os.Environment;
import java.io.File;

/** Single source of truth for a private package's storage roots.
 *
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

    static XrGuestLayout resolve(Context base, String pkg, File gameFolder) {
        String hostPackage = base.getPackageName();
        ApplicationInfo host = base.getApplicationInfo();
        if (host == null || hostPackage == null || hostPackage.isEmpty())
            throw new IllegalStateException("Host application info unavailable");
        if (pkg == null || !pkg.matches("[A-Za-z0-9_]+(\\.[A-Za-z0-9_]+)+"))
            throw new IllegalStateException("Invalid game");
        String dataBase = host.dataDir;
        if (dataBase == null || dataBase.isEmpty())
            throw new IllegalStateException("Host data directory unavailable");
        String deviceBase = host.deviceProtectedDataDir;
        if (deviceBase == null || deviceBase.isEmpty()) deviceBase = dataBase;
        File dataRoot = new File(new File(dataBase, "app_xrdroid"), pkg);
        File deviceRoot = new File(new File(deviceBase, "app_xrdroid"), pkg);
        File externalFiles = null, externalCache = null;
        if (Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState())) {
            // Let Android provision the installed package's scoped storage.
            File files = base.getExternalFilesDir(null);
            File cache = base.getExternalCacheDir();
            if (files != null) externalFiles = new File(new File(files, "xrdroid"), pkg);
            if (cache != null) externalCache = new File(new File(cache, "xrdroid"), pkg);
        }
        return new XrGuestLayout(dataRoot, deviceRoot, externalFiles, externalCache,
                new File(gameFolder, "obb"));
    }
}
