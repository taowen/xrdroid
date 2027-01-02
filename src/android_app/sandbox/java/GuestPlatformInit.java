// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Build;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import java.io.File;
import org.venture_emu.game.PlatformInit;

/**
 * Defers OpenXR / Meta Platform native library attachment into the guest's
 * single PathClassLoader (SandboxRuntime) so Java System.loadLibrary and
 * native dlopen share one linker namespace.
 */
public final class GuestPlatformInit extends PlatformInit.WithOpenXr {
    private static final String PICO_HAND = "com.picovr.permission.HAND_TRACKING";
    private static final String PICO_EYE = "com.picovr.permission.EYE_TRACKING";
    private static final String THRILL_PACKAGE = "com.fyian.TheThrillOfTheFight";
    private static String activeBuildKey;
    private static boolean pendingHandTracking;
    private static boolean attached;

    @Override protected String sandboxBuild() { return activeBuildKey; }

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

    static boolean needsHandTrackingPermission(Context app, PackageInfo info) {
        if (info == null || !needsHandTracking(info)) return false;
        if (app.checkSelfPermission(PICO_HAND) == PackageManager.PERMISSION_GRANTED) return false;
        try {
            app.getPackageManager().getPermissionInfo(PICO_HAND, 0);
            return true;
        } catch (PackageManager.NameNotFoundException unavailable) {
            return false;
        }
    }

    @Override public boolean onCreate() {
        Context context = getContext();
        if (context == null) return false;
        try {
            FeatureInfo[] features = gameFeatures(context);
            if (features != null) {
                for (FeatureInfo f : features) {
                    if (f != null && "oculus.software.handtracking".equals(f.name)
                            && (f.flags & FeatureInfo.FLAG_REQUIRED) != 0) {
                        Os.setenv("VENTURE_HANDS_REQUIRED", "1", true);
                        break;
                    }
                }
            }
        } catch (ErrnoException | RuntimeException ignored) {
        }
        return true;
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
        activeBuildKey = info.packageName + "/" + build.getName();
        pendingHandTracking = needsHandTrackingPermission(app, info);
        return info.reqFeatures;
    }

    public static synchronized void attachInGuestLoader(Context hostContext, String filesDir,
                                                        String cacheDir, String extFilesDir,
                                                        String obbDir, String buildKey) {
        if (attached) return;
        activeBuildKey = buildKey;
        boolean offline = false;
        try {
            File noBackup = hostContext.getNoBackupFilesDir();
            if (noBackup != null) {
                Os.setenv("VENTURE_HAND_PROFILE_DIR", noBackup.getAbsolutePath(), true);
            }
        } catch (ErrnoException | RuntimeException ignored) {
        }
        if (obbDir != null) {
            try {
                Os.setenv("VENTURE_GAME_OBB_DIR", obbDir, true);
                Os.setenv("VENTURE_QUEST_LAYER_LOG",
                        new File(new File(obbDir, "venture"), "questlayer.log").getPath(), true);
            } catch (ErrnoException ignored) {
            }
            org.json.JSONObject settings = readGameSettings(new File(obbDir));
            if (settings != null) {
                offline = settings.optBoolean("offline", false);
                applyGameLanguage(hostContext, settings);
                if (settings.optJSONObject("androidBuild") != null) {
                    applyGameBuild(settings);
                    Log.i("XRdroid", "Applied guest Build identity: "
                            + Build.MANUFACTURER + " " + Build.MODEL);
                }
            }
        }
        try {
            System.loadLibrary("venture_gles");
        } catch (UnsatisfiedLinkError e) {
            Log.w("XRdroid", "Could not load libventure_gles.so", e);
        }
        try {
            boolean eyeGranted = hostContext.checkSelfPermission(PICO_EYE)
                    == PackageManager.PERMISSION_GRANTED;
            Os.setenv("VENTURE_PICO_EYE_TRACKING", eyeGranted ? "1" : "0", true);
        } catch (ErrnoException | RuntimeException ignored) {
        }
        try {
            System.loadLibrary("openxr_loader");
            java.lang.reflect.Method init = PlatformInit.class.getDeclaredMethod(
                    "nativeInitLoader", Context.class);
            init.setAccessible(true);
            int res = ((Integer) init.invoke(null, hostContext.getApplicationContext())).intValue();
            if (res < 0) Log.w("XRdroid", "OpenXR loader init returned " + res);
        } catch (Throwable t) {
            Log.w("XRdroid", "OpenXR loader init unavailable", t);
        }
        try {
            System.loadLibrary("ovrplatformloader");
            java.lang.reflect.Method attach = PlatformInit.class.getDeclaredMethod(
                    "nativeAttach", Context.class, String.class, String.class,
                    String.class, String.class, int.class, Class.class);
            attach.setAccessible(true);
            if (offline) {
                attach.invoke(null, hostContext.getApplicationContext(),
                        filesDir, cacheDir, extFilesDir, obbDir,
                        Integer.valueOf(Build.VERSION.SDK_INT), null);
                attached = true;
                Log.i("XRdroid", "Platform loader attached in pure-offline mode (imported APK) " + filesDir);
            } else {
                Class<?> brokerCls = Class.forName("org.venture_emu.game.PlatformBroker");
                attach.invoke(null, hostContext.getApplicationContext(),
                        filesDir, cacheDir, extFilesDir, obbDir,
                        Integer.valueOf(Build.VERSION.SDK_INT), brokerCls);
                java.lang.reflect.Method start = brokerCls.getDeclaredMethod(
                        "start", Context.class, String.class);
                start.setAccessible(true);
                start.invoke(null, hostContext, buildKey);
                attached = true;
                Log.i("XRdroid", "Platform game storage " + filesDir);
            }
        } catch (Throwable t) {
            Log.w("XRdroid", "Platform loader attach unavailable", t);
        }
        if (attached && buildKey.startsWith(THRILL_PACKAGE + "/"))
            UnityTranslation.start(THRILL_PACKAGE);
        if (pendingHandTracking) {
            pendingHandTracking = false;
            Log.i("XRdroid", "Scheduling PICO hand tracking permission for guest");
            requestXrPermissions(hostContext, new String[]{PICO_HAND});
        }
    }
}
