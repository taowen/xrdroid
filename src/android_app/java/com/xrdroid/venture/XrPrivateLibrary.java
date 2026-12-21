// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.pm.PackageInfo;
import java.util.ArrayList;

/** Worker-thread entry points for the native, version-checked private library. */
final class XrPrivateLibrary {
    private XrPrivateLibrary() {}

    static boolean prepare(PackageInfo game) throws java.io.IOException {
        return prepareGame(game.packageName, game.getLongVersionCode(), componentNames(game));
    }

    private static native boolean prepareGame(String name, long version, String[] components)
            throws java.io.IOException;

    private static String[] componentNames(PackageInfo game) {
        ArrayList<String> names = new ArrayList<>();
        if (game.applicationInfo.className != null) names.add(game.applicationInfo.className);
        if (game.activities != null) for (android.content.pm.ActivityInfo info : game.activities)
            names.add(info.targetActivity == null ? info.name : info.targetActivity);
        if (game.services != null) for (android.content.pm.ServiceInfo info : game.services)
            if ((info.flags & android.content.pm.ServiceInfo.FLAG_ISOLATED_PROCESS) == 0) names.add(info.name);
        return names.toArray(new String[0]);
    }

    // DEX header integrity fields for the private ART image, not an APK signature.
    private static void updateDexHeader(java.nio.ByteBuffer data) throws java.security.NoSuchAlgorithmException {
        java.security.MessageDigest digest = java.security.MessageDigest.getInstance("SHA-1");
        data.position(32);
        digest.update(data);
        data.position(12);
        data.put(digest.digest());
        java.util.zip.Adler32 checksum = new java.util.zip.Adler32();
        data.position(12);
        checksum.update(data);
        data.order(java.nio.ByteOrder.LITTLE_ENDIAN).putInt(8, (int) checksum.getValue());
    }
    static native String removeGame(String name, long version);
    static native String importFiles(String documents);
}
