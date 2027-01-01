// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.util.HashSet;
import java.util.Set;

// Adapted from sanbuff-cpp com.vdesk.ManifestFinder. Parses binary
// AndroidManifest.xml directly from the guest APK ZIP to avoid Android 16 /
// PICO OS AssetManager merge/cache issues.
final class ManifestFinder {
    private static final String TAG = "XRdroid";

    private static ActivityInfo activity(PackageInfo info, String name) {
        if (info.activities == null || name == null) return null;
        for (ActivityInfo item : info.activities) {
            if (item != null && item.enabled && name.equals(item.name)) return item;
        }
        return null;
    }

    static ActivityInfo findLauncher(PackageManager pm, PackageInfo info, File apk) throws IOException {
        ManifestXml.ParsedManifest parsed = ManifestXml.parseApk(apk);
        Set<String> enabled = new HashSet<>();
        Set<String> exported = new HashSet<>();
        if (info.activities != null) {
            for (ActivityInfo item : info.activities) {
                if (item == null || item.name == null) continue;
                if (item.enabled) enabled.add(item.name);
                if (item.exported) exported.add(item.name);
            }
        }
        ManifestXml.Selection sel = ManifestXml.selectLauncher(parsed, enabled, exported);
        if (sel != null) {
            ActivityInfo chosen = activity(info, sel.activityName);
            if (chosen != null) {
                Log.i(TAG, "ManifestFinder selected " + chosen.name + " (" + sel.reason + ") for " + info.packageName);
                return chosen;
            }
        }
        Log.w(TAG, "ManifestFinder parsed: " + ManifestXml.describe(parsed));
        if (info.activities != null) {
            for (ActivityInfo item : info.activities) {
                if (item == null) continue;
                Log.w(TAG, "Manifest activity " + item.name + " enabled=" +
                        item.enabled + " exported=" + item.exported + " target=" + item.targetActivity);
            }
        }
        throw new IOException("No enabled game entry for " + info.packageName);
    }
}
