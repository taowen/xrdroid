// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;

/**
 * Stateless 2D/VR host and window classification policy shared by the launcher
 * entry selector (GameStore) and in-process Activity routing (SandboxLifecycle).
 */
final class SandboxHostPolicy {
    static final String OPEN_VR = "com.xrdroid.venture.action.OPEN_GUEST_VR";
    static final String OPEN_PANEL = "com.xrdroid.venture.action.OPEN_GUEST_PANEL";

    private SandboxHostPolicy() {}

    static boolean isVrOnlyApp(ManifestXml.ParsedManifest manifest) {
        return manifest != null
                && ("vr_only".equalsIgnoreCase(manifest.vrApplicationMode)
                || manifest.requiresHeadtracking);
    }

    static boolean needsVrWindow(String pkg, String activity, ManifestXml.ParsedManifest manifest) {
        if (activity == null) return false;
        if (GuestQuirks.forcesVrWindow(pkg, activity)) return true;
        if (isExplicitPanelWindow(pkg, activity, manifest)) return false;
        if (manifest == null) return false;
        for (ManifestXml.ActivityEntry entry : manifest.activities) {
            boolean matches = activity.equals(entry.name)
                    || (entry.alias && activity.equals(entry.targetActivity));
            if (!matches || isPanelEntry(entry, manifest)) continue;
            if (entry.hasVrMeta || ManifestXml.hasVrCategory(entry.allCategories)) return true;
        }
        return false;
    }

    private static boolean isPanelEntry(ManifestXml.ActivityEntry entry,
                                        ManifestXml.ParsedManifest manifest) {
        if (entry.allCategories.contains("com.oculus.intent.category.2D")) return true;
        if (entry.hasVrMeta || "android.app.NativeActivity".equals(entry.name)) return false;
        boolean vrOnly = isVrOnlyApp(manifest);
        if (manifest != null && manifest.usesHorizonOsSdk && !vrOnly) return true;
        // Unity GameActivity can declare window dimensions even on a VR-only launcher
        // (marked via vr_only metadata or required headtracking).
        // A VR alias alone must not override a separate panel's layout.
        return entry.hasLayout && !(vrOnly && ManifestXml.hasVrCategory(entry.allCategories));
    }

    static boolean isExplicitPanelWindow(String pkg, String activity,
                                         ManifestXml.ParsedManifest manifest) {
        if (manifest == null || activity == null) return false;
        for (ManifestXml.ActivityEntry entry : manifest.activities) {
            if (!activity.equals(entry.name)) continue;
            return isPanelEntry(entry, manifest);
        }
        return false;
    }

    static boolean needsVrHost(String pkg, String activity,
                               ManifestXml.ParsedManifest manifest, boolean initialVrMode) {
        if (GuestQuirks.forcesVrWindow(pkg, activity)) return true;
        if (!initialVrMode) {
            return needsVrWindow(pkg, activity, manifest);
        }
        return !isExplicitPanelWindow(pkg, activity, manifest);
    }

    static boolean prefersVrLaunch(String pkg, String activity, String selectionReason,
                                   ManifestXml.ParsedManifest manifest) {
        if (manifest == null || activity == null) return true;
        if (GuestQuirks.forcesVrWindow(pkg, activity)) return true;
        if (isExplicitPanelWindow(pkg, activity, manifest)) return false;
        if ("android.app.NativeActivity".equals(activity)) return true;
        boolean hasVrCat = "main+vr-filter".equals(selectionReason)
                || "main+vr-activity".equals(selectionReason)
                || "vr-only".equals(selectionReason);
        if (!hasVrCat && !needsVrWindow(pkg, activity, manifest)) return false;
        String simple = activity;
        int dot = simple.lastIndexOf('.');
        if (dot >= 0) simple = simple.substring(dot + 1);
        if ((manifest.usesHorizonOsSdk || simple.contains("Panel")) && !isVrOnlyApp(manifest)) {
            return false;
        }
        return true;
    }

    static boolean isHostTransition(Intent intent) {
        if (intent == null) return false;
        String action = intent.getAction();
        return OPEN_VR.equals(action) || OPEN_PANEL.equals(action);
    }

    static Intent buildHostIntent(Context ctx, boolean targetVr, boolean reorderToFront) {
        Intent intent = new Intent(targetVr ? OPEN_VR : OPEN_PANEL)
                .setComponent(new ComponentName(ctx.getPackageName(),
                        targetVr ? StubActivity.class.getName() : StubActivity2D.class.getName()));
        if (targetVr) {
            intent.addCategory("org.khronos.openxr.intent.category.IMMERSIVE_HMD")
                    .addCategory("com.picovr.intent.category.VR");
        }
        int flags = Intent.FLAG_ACTIVITY_NEW_TASK;
        if (reorderToFront) flags |= Intent.FLAG_ACTIVITY_REORDER_TO_FRONT;
        intent.addFlags(flags);
        return intent;
    }
}
