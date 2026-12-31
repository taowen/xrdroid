// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.util.Log;
import java.io.File;
import org.venture_emu.game.PlatformInit;

/** Scope native Platform saves before any game provider starts. Keep
 * Android's original application context for OpenXR and Binder. */
public final class GuestPlatformInit extends PlatformInit.WithOpenXr {
    private static final String PICO_HAND = "com.picovr.permission.HAND_TRACKING";
    private String buildKey;

    @Override protected String sandboxBuild() { return buildKey; }

    static boolean needsHandTracking(PackageInfo info) {
        if (info.requestedPermissions != null)
            for (String permission : info.requestedPermissions)
                if ("com.oculus.permission.HAND_TRACKING".equals(permission) || PICO_HAND.equals(permission))
                    return true;
        if (info.reqFeatures != null)
            for (FeatureInfo feature : info.reqFeatures)
                if (feature != null && "oculus.software.handtracking".equals(feature.name)) return true;
        return false;
    }

    private static void requestHandTracking(Context app) {
        if (app.checkSelfPermission(PICO_HAND) == PackageManager.PERMISSION_GRANTED) return;
        try {
            app.getPackageManager().getPermissionInfo(PICO_HAND, 0);
        } catch (PackageManager.NameNotFoundException unavailable) {
            return;
        }
        Log.i("XRdroid", "Scheduling PICO hand tracking permission for guest");
        requestXrPermissions(app, new String[]{PICO_HAND});
    }

    @Override protected FeatureInfo[] gameFeatures(Context app) {
        File build = GameStore.active(new File(app.getApplicationInfo().dataDir, "files"));
        PackageInfo info = app.getPackageManager().getPackageArchiveInfo(
                new File(build, "base.apk").getPath(),
                PackageManager.GET_CONFIGURATIONS | PackageManager.GET_PERMISSIONS);
        if (info == null || !build.getParentFile().getName().equals(info.packageName)) {
            Log.w("XRdroid", "Cannot read active guest XR features");
            return null;
        }
        buildKey = info.packageName + "/" + build.getName();
        if (needsHandTracking(info)) requestHandTracking(app);
        return info.reqFeatures;
    }

    @Override protected Context storageContext(Context app) {
        // GuestApplication is loaded in JavaGuest's child ClassLoader, so
        // instanceof GuestApplication would always be false here.
        Context storage = GuestApplication.class.getName().equals(app.getClass().getName())
                ? app : XrStubContext.forGame(app);
        Log.i("XRdroid", "Platform game storage " + storage.getFilesDir());
        return storage;
    }
}
