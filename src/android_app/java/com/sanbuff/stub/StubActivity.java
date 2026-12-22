// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.util.Log;
import com.sanbuff.virtual.VApp;

/**
 * Original Sanbuff stub Activity entry point kept as the compatibility facade
 * for the native engine (com.sanbuff.stub.StubActivity, sInstance,
 * sLaunchIntent, nativeExc 13/14/20 and nativeStubReentry).
 *
 * XRDroid hosts each guest Activity as a generated subclass of the target
 * Activity; XrActivityBridge binds that live instance into these static fields
 * and into the native stub registry under the same activity index.
 */
public class StubActivity extends Activity {
    private static final String TAG = "VDeskStub";
    public static final int STUB_EV_PAUSE = 2;
    public static final int STUB_EV_RESUME = 1;
    public static volatile int sHideState;
    public static volatile Activity sInstance;
    public static volatile Intent sLaunchIntent;

    /** Bind the currently hosted Activity for native StubActivity consumers. */
    public static void bindCurrent(Activity activity) {
        sInstance = activity;
        sLaunchIntent = activity == null ? null : activity.getIntent();
        sHideState = 0;
    }

    public static void setCurrent(Activity activity) {
        sInstance = activity;
    }

    public static void clearCurrent(Activity activity) {
        if (activity == null || sInstance == activity) {
            sInstance = null;
            sLaunchIntent = null;
        }
    }

    public static void nativeStubActivityResult(int requestCode, int resultCode,
            Intent data) {
        try {
            VApp.nativeExc(VApp.NC_STUB_ACTIVITY_RESULT, Integer.valueOf(requestCode),
                    Integer.valueOf(resultCode), data);
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubActivityResult failed: " + error);
        }
    }

    public static void nativeStubLifecycle(int event) {
        try {
            VApp.nativeExc(VApp.NC_STUB_LIFECYCLE, Integer.valueOf(event), null, null);
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubLifecycle failed: " + error);
        }
    }

    public static void finishHost() {
        Activity activity = sInstance;
        if (activity == null || activity.isFinishing()) return;
        activity.getWindow().getDecorView().post(new Runnable() {
            @Override public void run() {
                Activity current = sInstance;
                if (current == null || current.isFinishing()) return;
                try {
                    current.finish();
                } catch (Throwable error) {
                    Log.w(TAG, "finishHost failed: " + error);
                }
            }
        });
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        bindCurrent(this);
        try {
            VApp.nativeStubDisplay(getIntent() == null ? 0
                    : getIntent().getIntExtra("TARGET_DISPLAY", 0));
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubDisplay failed: " + error);
        }
        try {
            VApp.nativeStubReentry();
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubReentry failed: " + error);
        }
    }

    @Override protected void onActivityResult(int requestCode, int resultCode,
            Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        nativeStubActivityResult(requestCode, resultCode, data);
    }

    @Override public void onRequestPermissionsResult(int requestCode,
            final String[] permissions, final int[] grants) {
        super.onRequestPermissionsResult(requestCode, permissions, grants);
        getWindow().getDecorView().post(new Runnable() {
            @Override public void run() {
                try {
                    VApp.nativeExc(VApp.NC_STUB_PERMISSION_RESULT,
                            Integer.valueOf(requestCode), permissions, grants);
                } catch (Throwable error) {
                    Log.w(TAG, "nativeStubPermissionResult failed: " + error);
                }
            }
        });
    }

    @Override public void onResume() {
        super.onResume();
        nativeStubLifecycle(STUB_EV_RESUME);
    }

    @Override public void onPause() {
        super.onPause();
        nativeStubLifecycle(STUB_EV_PAUSE);
    }
}
