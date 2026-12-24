// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.util.Log;
import android.view.WindowManager;
import java.io.File;

/**
 * ADB-driven debug entry (backdoor) for automated headset testing.
 *
 * Launch with:
 *   adb shell am start -W -n com.xrdroid.venture/.XrDebugActivity \
 *       --es cmd list
 *   adb shell am start -W -n com.xrdroid.venture/.XrDebugActivity \
 *       --es cmd launch --es pkg io.github.vvb2060.mahoshojo
 *   adb shell am start -W -n com.xrdroid.venture/.XrDebugActivity \
 *       --es cmd stop
 * Results are written to logcat under the tag "XrDebug".
 */
public final class XrDebugActivity extends Activity {
    private static final String TAG = "XrDebug";
    private static final int ARCHIVE_FLAGS = PackageManager.GET_ACTIVITIES
            | PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
            | PackageManager.GET_PROVIDERS | PackageManager.GET_META_DATA;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        // Initialise the native core (VENTURE_DATA_DIR / library root) exactly
        // like XrLibraryActivity does; otherwise library paths are relative.
        Native.ensure(this);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE);
        String cmd = getIntent() == null ? "" : String.valueOf(getIntent().getStringExtra("cmd"));
        if (cmd.isEmpty() || "null".equals(cmd)) cmd = "list";
        Log.i(TAG, "cmd=" + cmd + " pkg=" + extra("pkg"));
        switch (cmd) {
            case "list": list(); finish(); break;
            case "launch": launch(extra("pkg")); break;
            case "stop": stop(); break;
            case "env": env(); finish(); break;
            case "hash": hash(extra("pkg")); finish(); break;
            case "wipe": wipe(extra("pkg")); finish(); break;
            case "profile": profile(extra("pkg"), extra("id")); finish(); break;
            default:
                Log.e(TAG, "unknown cmd: " + cmd);
                finish();
                break;
        }
    }

    private String extra(String key) {
        Intent intent = getIntent();
        if (intent == null) return "";
        String value = intent.getStringExtra(key);
        return value == null ? "" : value;
    }

    /** Reads one library package from <files>/xrdroid/<pkg>/base.apk. */
    private PackageInfo archived(String pkg) {
        File folder = new File(new File(getFilesDir(), "xrdroid"), pkg);
        File apk = new File(folder, "base.apk");
        if (!apk.isFile()) {
            Log.e(TAG, "missing archive for " + pkg + ": " + apk);
            return null;
        }
        PackageInfo info = getPackageManager().getPackageArchiveInfo(apk.getAbsolutePath(), ARCHIVE_FLAGS);
        if (info == null) {
            Log.e(TAG, "unreadable archive: " + apk);
            return null;
        }
        info.applicationInfo.sourceDir = apk.getAbsolutePath();
        info.applicationInfo.publicSourceDir = apk.getAbsolutePath();
        return info;
    }

    private void list() {
        File[] dirs = new File(getFilesDir(), "xrdroid").listFiles(
                f -> !f.isHidden() && f.isDirectory() && new File(f, "base.apk").isFile());
        if (dirs == null) {
            Log.i(TAG, "library empty");
            return;
        }
        java.util.Arrays.sort(dirs);
        for (File folder : dirs) {
            String pkg = folder.getName();
            PackageInfo info = archived(pkg);
            if (info == null) continue;
            StringBuilder entries = new StringBuilder();
            if (info.activities != null) {
                for (android.content.pm.ActivityInfo activity : info.activities) {
                    if (entries.length() > 0) entries.append(',');
                    entries.append(activity.name);
                }
            }
            Log.i(TAG, "app pkg=" + info.packageName + " version=" + info.getLongVersionCode()
                    + "/" + info.versionName + " profile="
                    + XrComponentFactory.deviceProfileId(folder)
                    + " activities=" + entries);
        }
    }

    private void launch(String pkg) {
        if (pkg.isEmpty()) {
            Log.e(TAG, "launch needs --es pkg <package>");
            finish();
            return;
        }
        PackageInfo game = archived(pkg);
        if (game == null) {
            finish();
            return;
        }
        XrInspection request = new XrInspection(this, game, (entry, error) -> {
            if (error != null || entry == null) {
                Log.e(TAG, "inspect failed pkg=" + pkg + " error=" + error);
                finish();
                return;
            }
            Log.i(TAG, "inspect ok pkg=" + pkg + " entry=" + entry.name + " panel=" + entry.panel);
            new Thread(() -> {
                final String imageId;
                try {
                    imageId = XrPrivateLibrary.prepare(game, entry.panel);
                } catch (Exception exception) {
                    Log.e(TAG, "prepare failed pkg=" + pkg, exception);
                    runOnUiThread(this::finish);
                    return;
                }
                Log.i(TAG, "prepared pkg=" + pkg + " panel=" + entry.panel + " image=" + imageId);
                runOnUiThread(() -> {
                    try {
                        XrComponentFactory.launch(this, game, entry, imageId);
                        Log.i(TAG, "launch dispatched pkg=" + pkg + " entry=" + entry.name);
                    } catch (Exception exception) {
                        Log.e(TAG, "launch failed pkg=" + pkg, exception);
                    }
                    if (!isFinishing()) finish();
                });
            }, "xr-debug-launch").start();
        });
        request.start();
    }

    private void stop() {
        try {
            XrRuntime.Session current = XrComponentFactory.selection(this);
            if (current == null) {
                Log.i(TAG, "stop: no active selection");
            } else {
                int closed = XrComponentFactory.finishSession(this, current.id);
                Log.i(TAG, "stop: session=" + current.id + " pkg=" + current.pkg + " closed=" + closed);
            }
        } catch (Exception exception) {
            Log.e(TAG, "stop failed", exception);
        }
        finish();
    }

    private void profile(String pkg, String id) {
        if (pkg.isEmpty() || id.isEmpty()) {
            Log.e(TAG, "profile needs --es pkg <package> --es id pN");
            return;
        }
        try {
            File apk = new File(new File(new File(getFilesDir(), "xrdroid"), pkg), "base.apk");
            XrComponentFactory.saveDeviceProfile(this, apk.getAbsolutePath(), id, false);
            Log.i(TAG, "profile saved pkg=" + pkg + " id=" + id);
        } catch (Exception exception) {
            Log.e(TAG, "profile failed", exception);
        }
    }

    private void wipe(String pkg) {
        if (pkg.isEmpty()) { Log.e(TAG, "wipe needs --es pkg <package>"); return; }
        File root = new File(new File(getApplicationInfo().dataDir, "virtual"), "default");
        File folder = new File(root, pkg);
        wipeTree(folder);
        Log.i(TAG, "wipe " + folder + " exists=" + folder.exists());
    }

    private static void wipeTree(File file) {
        if (file == null || !file.exists()) return;
        File[] children = file.listFiles();
        if (children != null) for (File child : children) wipeTree(child);
        if (!file.delete()) Log.w(TAG, "wipe failed to delete " + file);
    }

    private void hash(String pkg) {
        if (pkg.isEmpty()) { Log.e(TAG, "hash needs --es pkg <package>"); return; }
        File folder = new File(new File(getFilesDir(), "xrdroid"), pkg);
        hashFile(new File(folder, "base.apk"));
        hashFile(new File(folder, ".runtime/game.apk"));
    }

    private void hashFile(File file) {
        if (!file.isFile()) { Log.i(TAG, "hash " + file + " missing"); return; }
        try (java.io.InputStream in = new java.io.FileInputStream(file)) {
            java.security.MessageDigest digest = java.security.MessageDigest.getInstance("SHA-256");
            byte[] buffer = new byte[8192];
            long total = 0;
            for (int n; (n = in.read(buffer)) > 0; ) {
                digest.update(buffer, 0, n);
                total += n;
            }
            StringBuilder hex = new StringBuilder();
            for (byte b : digest.digest()) hex.append(String.format("%02x", b));
            Log.i(TAG, "hash " + file + " size=" + total + " sha256=" + hex);
        } catch (Exception exception) {
            Log.e(TAG, "hash failed " + file, exception);
        }
    }

    private void env() {
        Log.i(TAG, "env package=" + getPackageName() + " files=" + getFilesDir()
                + " externalFiles=" + getExternalFilesDir(null)
                + " externalCache=" + getExternalCacheDir());
        Log.i(TAG, "env build model=" + android.os.Build.MODEL + " brand=" + android.os.Build.BRAND
                + " device=" + android.os.Build.DEVICE + " product=" + android.os.Build.PRODUCT
                + " fingerprint=" + android.os.Build.FINGERPRINT);
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        Log.i(TAG, "env display " + metrics.widthPixels + "x" + metrics.heightPixels
                + " dpi=" + metrics.densityDpi + " density=" + metrics.density + " scaled="
                + metrics.scaledDensity + " xdpi=" + metrics.xdpi + " ydpi=" + metrics.ydpi);
    }
}
