// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.os.Environment;
import java.io.File;

/** Single source of truth for a private package's storage roots.
 *
 * ComponentFactory prepares the directory tree and seccomp path table from
 * this layout, while XrGuestContext maps the guest's Context directories to
 * the same File objects.  Keeping both on one resolved layout prevents a
 * device-protected or external-storage discrepancy between launch time and
 * runtime. */
final class XrGuestLayout {
    final String pkg;
    final File dataRoot, deviceRoot, externalFilesRoot, externalCacheRoot, obbRoot;

    private XrGuestLayout(String pkg, File dataRoot, File deviceRoot, File externalFilesRoot,
                          File externalCacheRoot, File obbRoot) {
        this.pkg = pkg;
        this.dataRoot = dataRoot;
        this.deviceRoot = deviceRoot;
        this.externalFilesRoot = externalFilesRoot;
        this.externalCacheRoot = externalCacheRoot;
        this.obbRoot = obbRoot;
    }

    static XrGuestLayout resolve(Context base, String pkg, File gameFolder) {
        return resolve(base.getPackageName(), base.getApplicationInfo(), pkg, gameFolder);
    }

    static XrGuestLayout resolve(ApplicationInfo host, String pkg, File gameFolder) {
        return resolve(host.packageName, host, pkg, gameFolder);
    }

    private static XrGuestLayout resolve(String hostPackage, ApplicationInfo host, String pkg,
                                         File gameFolder) {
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
        File storage = Environment.getExternalStorageDirectory();
        if (storage != null &&
                Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(storage))) {
            File hostData = new File(storage, "Android/data/" + hostPackage);
            externalFiles = new File(new File(hostData, "files/xrdroid"), pkg);
            externalCache = new File(new File(hostData, "cache/xrdroid"), pkg);
        }
        return new XrGuestLayout(pkg, dataRoot, deviceRoot, externalFiles, externalCache,
                new File(gameFolder, "obb"));
    }
}
