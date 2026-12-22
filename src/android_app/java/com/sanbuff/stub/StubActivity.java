// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.util.Log;
import android.view.WindowManager;
import com.sanbuff.virtual.VApp;
import com.xrdroid.venture.XrStubRuntime;

/**
 * Original Sanbuff stub Activity entry point: Android launches this Activity
 * for the allocated slot, and its onCreate calls VApp.nativeStubReentry().
 * The C++ target host creates the target Application and Activity and attaches
 * their window to this stub; this class only preserves the original Android
 * callbacks (lifecycle/result/permission) and nativeExc events.
 */
public class StubActivity extends Activity {
    private static final String TAG = "VDeskStub";
    public static final int STUB_EV_PAUSE = 2;
    public static final int STUB_EV_RESUME = 1;
    public static volatile int sHideState;
    public static volatile Activity sInstance;
    public static volatile Intent sLaunchIntent;

    public static void nativeStubActivityResult(int requestCode, int resultCode, Intent data) {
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
        final Activity activity = sInstance;
        if (activity == null || activity.isFinishing()) return;
        activity.getWindow().getDecorView().post(new Runnable() {
            @Override public void run() {
                Activity current = sInstance;
                if (current == null || current.isFinishing()) return;
                try { current.finish(); }
                catch (Throwable error) { Log.w(TAG, "finishHost failed: " + error); }
            }
        });
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        sLaunchIntent = getIntent();
        sInstance = this;
        sHideState = 0;
        try {
            VApp.nativeSetFloatDialogMode(getIntent() == null ? 0
                    : getIntent().getIntExtra("TARGET_FLOAT_MODE", 0));
        } catch (Throwable error) {
            Log.w(TAG, "nativeSetFloatDialogMode failed: " + error);
        }
        try {
            VApp.nativeStubDisplay(getIntent() == null ? 0
                    : getIntent().getIntExtra("TARGET_DISPLAY", 0));
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubDisplay failed: " + error);
        }
        Intent intent = getIntent();
        if (intent != null && (intent.getBooleanExtra("vdesk_nofocus", false)
                || intent.getIntExtra("vdesk_nofocus_ms", 0) > 0)) {
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);
            final int delay = intent.getIntExtra("vdesk_nofocus_ms", 0);
            if (delay > 0) {
                getWindow().getDecorView().postDelayed(new Runnable() {
                    @Override public void run() {
                        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);
                    }
                }, delay);
            }
        }
        boolean prepared;
        try {
            prepared = XrStubRuntime.prepare(this);
        } catch (Throwable error) {
            Log.e(TAG, "stub bootstrap failed", error);
            prepared = false;
        }
        if (prepared) {
            try {
                VApp.nativeStubReentry();
            } catch (Throwable error) {
                Log.w(TAG, "nativeStubReentry failed: " + error);
            }
        }
        try {
            XrStubRuntime.afterReentry(this, prepared && XrStubRuntime.launchSucceeded());
        } catch (Throwable error) {
            Log.w(TAG, "post-reentry setup failed: " + error);
        }
        try {
            VApp.nativeAgentCapture(getIntent());
        } catch (Throwable error) {
            Log.w(TAG, "nativeAgentCapture failed: " + error);
        }
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        nativeStubActivityResult(requestCode, resultCode, data);
    }

    @Override public void onRequestPermissionsResult(int requestCode,
            final String[] permissions, final int[] grants) {
        super.onRequestPermissionsResult(requestCode, permissions, grants);
        try {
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
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubPermissionResult post failed: " + error);
        }
    }

    @Override protected void onPause() {
        super.onPause();
        nativeStubLifecycle(STUB_EV_PAUSE);
    }

    @Override protected void onResume() {
        super.onResume();
        nativeStubLifecycle(STUB_EV_RESUME);
    }

    @Override protected void onDestroy() {
        Log.i(TAG, "onDestroy: isFinishing=" + isFinishing()
                + " changingConfigurations=" + isChangingConfigurations());
        super.onDestroy();
    }
}
