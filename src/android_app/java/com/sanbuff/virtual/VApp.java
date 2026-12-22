// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.virtual;

import android.content.Intent;

/** JNI surface of the ported libnative engine (original class and method
 * signatures). XRDroid hosts the same engine code in libventure through the
 * readable reconstruction under src/launcher/platform/android/engine_port/.
 * Only the native declarations needed to match the original signatures live
 * here; the Sanbuff Application lifecycle is not duplicated. */
public final class VApp {
    static { System.loadLibrary("venture"); }

    public static final int NC_APP_INIT = 1;
    public static final int NC_STUB_ACTIVITY_RESULT = 13;
    public static final int NC_STUB_LIFECYCLE = 14;
    public static final int NC_RENDERER_INIT = 15;
    public static final int NC_RENDERER_BIND = 16;
    public static final int NC_PROFILE_SUMMARY = 17;
    public static final int NC_PROFILE_WEBJS = 18;
    public static final int NC_PROFILE_WEBSUMMARY = 19;
    public static final int NC_STUB_PERMISSION_RESULT = 20;
    public static final int NC_PROP = 21;
    public static final int NC_STUB_SVC_ARGS = 22;
    public static final int NC_CHROMIUM_LOCATE = 23;

    private VApp() {}

    public static native void nativeAgentCapture(Intent intent);
    public static native int nativeAllocateActIdx(String group, String component);
    public static native Object nativeExc(int code, Object a, Object b, Object c);
    public static native int nativeFloatDialogMode();
    public static native boolean nativePrepareDirs(String directory);
    public static native void nativeSetFloatDialogMode(int mode);
    public static native void nativeSetFloatTopOffset(int top);
    public static native void nativeSetFloatWindowMetrics(int width, int height);
    public static native void nativeStubDisplay(int display);
    public static native void nativeStubReentry();
}
