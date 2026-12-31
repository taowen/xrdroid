// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import java.io.File;
import java.io.IOException;
import org.xmlpull.v1.XmlPullParserException;

// Adapted from sanbuff-cpp com.vdesk.ManifestFinder. Let Android decode
// binary XML and resolve aliases, including manifests with UTF-8 pools.
final class ManifestFinder {
    private static final String ANDROID = "http://schemas.android.com/apk/res/android";

    private static ActivityInfo activity(PackageInfo info, String name) {
        for (ActivityInfo item : info.activities)
            if (item.enabled && item.name.equals(name)) return item;
        return null;
    }

    static ActivityInfo findLauncher(PackageManager pm, PackageInfo info, File apk) throws IOException {
        info.applicationInfo.sourceDir = apk.getPath();
        info.applicationInfo.publicSourceDir = apk.getPath();
        try {
            Resources resources = pm.getResourcesForApplication(info.applicationInfo);
            try (XmlResourceParser xml = resources.getAssets().openXmlResourceParser("AndroidManifest.xml")) {
                return find(info, xml);
            }
        } catch (PackageManager.NameNotFoundException | XmlPullParserException e) {
            throw new IOException("Cannot parse guest manifest", e);
        }
    }

    private static ActivityInfo find(PackageInfo info, XmlResourceParser xml)
            throws IOException, XmlPullParserException {
        ActivityInfo current = null;
        ActivityInfo fallback = null;
        ActivityInfo singleMain = null;
        boolean ambiguous = false;
        boolean main = false, launcher = false, immersive = false, exported = false;
        for (int event = xml.next(); event != XmlResourceParser.END_DOCUMENT; event = xml.next()) {
            String tag = xml.getName();
            if (event == XmlResourceParser.START_TAG) {
                String name = xml.getAttributeValue(ANDROID, "name");
                if ("activity".equals(tag) || "activity-alias".equals(tag)) {
                    if (name == null) throw new IOException("Unnamed guest activity");
                    if (name.startsWith(".")) name = info.packageName + name;
                    else if (!name.contains(".")) name = info.packageName + "." + name;
                    current = activity(info, name);
                    exported = current != null && current.exported;
                    if (current != null && current.targetActivity != null)
                        current = activity(info, current.targetActivity);
                    // Sanbuff ManifestFinder.Parser.handleStart/handleEnd
                    // accumulates MAIN and LAUNCHER over the whole activity.
                    main = launcher = immersive = false;
                } else if ("action".equals(tag)) {
                    main |= Intent.ACTION_MAIN.equals(name);
                } else if ("category".equals(tag)) {
                    launcher |= Intent.CATEGORY_LAUNCHER.equals(name);
                    immersive |= "com.oculus.intent.category.VR".equals(name)
                            || "com.picovr.intent.category.VR".equals(name)
                            || "org.khronos.openxr.intent.category.IMMERSIVE_HMD".equals(name);
                }
            } else if (event == XmlResourceParser.END_TAG) {
                if ("activity".equals(tag) || "activity-alias".equals(tag)) {
                    if (main && current != null) {
                        if (immersive) return current;
                        if (launcher && fallback == null) fallback = current;
                        if (exported) {
                            if (singleMain != null && singleMain != current) ambiguous = true;
                            singleMain = current;
                        }
                    }
                    current = null;
                }
            }
        }
        if (fallback == null && !ambiguous) fallback = singleMain;
        if (fallback == null) fallback = activity(info, "android.app.NativeActivity");
        if (fallback == null) {
            for (ActivityInfo item : info.activities)
                android.util.Log.w("XRdroid", "Manifest activity " + item.name + " enabled=" +
                        item.enabled + " exported=" + item.exported + " target=" + item.targetActivity);
            throw new IOException("No enabled game entry for " + info.packageName);
        }
        return fallback;
    }
}
