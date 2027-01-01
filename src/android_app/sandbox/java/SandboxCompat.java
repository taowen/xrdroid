// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.pm.ApplicationInfo;

/** Native Android 13-16 / PICO OS compatibility shims (sandbox_compat.c). */
final class SandboxCompat {
    private SandboxCompat() {}

    static native void nativeEnableHiddenApiExemptions();
    static native void nativeInheritHostAppInfo(ApplicationInfo hostAppInfo, ApplicationInfo guestAppInfo);
    static native void nativeClearSettingsCaches();
    static native void nativeFinalizeGuestProcess(String guestPkg);
    static native void nativeNormalizeTargetLibs(String apkPath, String libDir);
    static native void nativeInstallAudioHooks();
}
