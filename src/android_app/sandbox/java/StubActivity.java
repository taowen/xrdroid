// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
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
public class StubActivity extends Activity {
    private static final String TAG = "XRdroid";
    static volatile StubActivity sInstance;
    private static volatile boolean sFinishing;
    private boolean mLifecycleBound;

    boolean isVrMode() { return true; }
    private final ServiceConnection mLifecycleConn = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName name, IBinder service) {}
        @Override public void onServiceDisconnected(ComponentName name) {}
    };

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        sInstance = this;
        sFinishing = false;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE);
        try {
            SandboxRuntime.startGuest(this);
            Intent svc = new Intent().setClassName(getPackageName(),
                    "com.xrdroid.venture.PlatformService");
            mLifecycleBound = getApplicationContext().bindService(
                    svc, mLifecycleConn, Context.BIND_AUTO_CREATE);
        } catch (Throwable t) {
            Log.e(TAG, "Failed to start guest in :stub1", t);
            finishAndRemoveTask();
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
        if (mLifecycleBound) {
            mLifecycleBound = false;
            try {
                getApplicationContext().unbindService(mLifecycleConn);
            } catch (RuntimeException ignored) {
            }
        }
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
                if (!inst.isFinishing()) inst.finishAndRemoveTask();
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
