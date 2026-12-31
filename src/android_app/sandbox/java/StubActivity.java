// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.util.Log;
import android.view.WindowManager;

/**
 * Lightweight host VR curtain Activity adapted from sanbuff-cpp's
 * com.sanbuff.stub.StubActivity. Holds pvr.app.type=vr so PICO OS creates a
 * Full-Space VR container and WindowToken while guest Activities run under
 * their own real LoadedApk via ClientTransaction / LaunchActivityItem.
 */
public final class StubActivity extends Activity {
    private static final String TAG = "XRdroid";
    static volatile StubActivity sInstance;
    private static volatile boolean sFinishing;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        sInstance = this;
        sFinishing = false;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE);
        try {
            SandboxRuntime.startGuest(this);
        } catch (Throwable t) {
            Log.e(TAG, "Failed to start guest in :stub1", t);
            finish();
        }
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        SandboxLifecycle.onHostActivityResult(requestCode, resultCode, data);
    }

    @Override public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        SandboxLifecycle.onHostRequestPermissionsResult(requestCode, permissions, grantResults);
    }

    @Override protected void onPause() {
        super.onPause();
        SandboxLifecycle.onHostPause();
    }

    @Override protected void onResume() {
        super.onResume();
        SandboxLifecycle.onHostResume();
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        SandboxLifecycle.onHostDestroy();
        SandboxRuntime.reportVirtualFs();
        exitIfFinished(this);
    }

    static void finishHost() {
        final StubActivity inst = sInstance;
        if (inst == null || inst.isFinishing() || sFinishing) return;
        sFinishing = true;
        inst.runOnUiThread(new Runnable() {
            @Override public void run() {
                if (!inst.isFinishing()) inst.finish();
            }
        });
    }

    static void exitIfFinished(Activity activity) {
        if (activity.isFinishing() && !activity.isChangingConfigurations()) {
            new Handler(Looper.getMainLooper()).post(new Runnable() {
                @Override public void run() {
                    Process.killProcess(Process.myPid());
                }
            });
        }
    }
}
