// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.virtual;

import android.app.Application;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

/** Original Sanbuff Application base combined with the JNI surface of the
 * ported libnative engine.  Like the original VApp.onCreate this prepares the
 * private host directories and reports the Application to nativeExc(1) before
 * any component of the process is created.  The original Sanbuff host app
 * (VDeskApp) added desktop-only agent services here; XRDroid uses the same
 * application class for the launcher, stub activity, stub service and stub
 * receiver processes. */
public class VApp extends Application {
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

    private static Context sAppContext;

    static {
        // SDL and the XR launcher stay separate from the process engine.
        System.loadLibrary("venture");
        String name = Application.getProcessName();
        int colon = name.indexOf(':');
        String suffix = colon < 0 ? "" : name.substring(colon);
        boolean stub = suffix.equals(":stub1") || suffix.matches(":(act|svc|rcv)stub([1-9]|10)|:wvr[0-3]");
        // The isolated archive inspector needs the worker filter but no guest commands.
        boolean inspector = suffix.equals(":xr_inspector") || suffix.startsWith(":xr_inspector:");
        System.loadLibrary(stub || inspector ? "native" : "vhost");
    }

    public static Context getAppContext() {
        return sAppContext;
    }

    public static boolean isDexHelperProcessName() {
        return Application.getProcessName().endsWith(":dex");
    }

    protected void onHostMainProcess(Context context) {}

    @Override public final void onCreate() {
        super.onCreate();
        sAppContext = this;
        if (isDexHelperProcessName()) return;
        boolean main = nativePrepareDirs(getFilesDir().getAbsolutePath());
        try {
            DiagCrash.install(getApplicationContext());
            DiagWatchdog.start(getApplicationContext());
        } catch (Throwable error) {
            Log.w("VApp", "Cannot install diagnostics", error);
        }
        if (main) onHostMainProcess(getApplicationContext());
        nativeExc(NC_APP_INIT, this, null, null);
    }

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
