// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.pm.PackageInfo;
import java.util.ArrayList;

/** Worker-thread entry points for the native, version-checked private library. */
final class XrPrivateLibrary {
    private XrPrivateLibrary() {}

    static String prepare(PackageInfo game, boolean panel) throws java.io.IOException {
        ArrayList<String> activities = new ArrayList<>(), receivers = new ArrayList<>(), services = new ArrayList<>();
        if (game.activities != null) for (android.content.pm.ActivityInfo info : game.activities)
            activities.add(info.targetActivity == null ? info.name : info.targetActivity);
        if (game.receivers != null) for (android.content.pm.ActivityInfo info : game.receivers)
            if (info.enabled) receivers.add(info.name);
        if (game.services != null) for (android.content.pm.ServiceInfo info : game.services)
            if ((info.flags & android.content.pm.ServiceInfo.FLAG_ISOLATED_PROCESS) == 0) services.add(info.name);
        return prepareGame(game.packageName, game.getLongVersionCode(), game.applicationInfo.className,
                activities.toArray(new String[0]), receivers.toArray(new String[0]), services.toArray(new String[0]), panel);
    }

    private static native String prepareGame(String name, long version, String application, String[] activities,
            String[] receivers, String[] services, boolean panel) throws java.io.IOException;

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
    static native String removeGame(String name, long version, boolean keepData);
    static native String discardRetained(String name);
    static native String importFiles(String documents);
}
