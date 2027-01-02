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
    private static boolean sServiceBound;
    private static Context sServiceCtx;
    private static final ServiceConnection sLifecycleConn = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName name, IBinder service) {}
        @Override public void onServiceDisconnected(ComponentName name) {}
    };

    boolean isVrMode() { return true; }

    private static synchronized void bindPlatformServiceOnce(Context appCtx) {
        if (sServiceBound || appCtx == null) return;
        Intent svc = new Intent().setClassName(appCtx.getPackageName(),
                "com.xrdroid.venture.PlatformService");
        sServiceCtx = appCtx;
        sServiceBound = appCtx.bindService(svc, sLifecycleConn, Context.BIND_AUTO_CREATE);
    }

    private static synchronized void unbindPlatformService() {
        if (!sServiceBound || sServiceCtx == null) return;
        sServiceBound = false;
        Context ctx = sServiceCtx;
        sServiceCtx = null;
        try {
            ctx.unbindService(sLifecycleConn);
        } catch (RuntimeException ignored) {
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE);
        boolean transition = SandboxHostPolicy.isHostTransition(getIntent())
                || SandboxRuntime.isStarted();
        SandboxHostCoordinator.onHostCreated(this);
        // Secondary host containers (2D <-> VR switch) share the live guest
        // Application and :stub1 process and must not re-bind the guest.
        if (transition) return;
        try {
            SandboxHostCoordinator.setInitialVrMode(isVrMode());
            SandboxRuntime.startGuest(this);
            bindPlatformServiceOnce(getApplicationContext());
        } catch (Throwable t) {
            Log.e(TAG, "Failed to start guest in :stub1", t);
            finishAndRemoveTask();
        }
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        SandboxLifecycle.onHostActivityResult(requestCode, resultCode, data);
    }

    @Override public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        SandboxPermissions.onHostResult(requestCode, permissions, grantResults);
    }

    @Override protected void onPause() {
        super.onPause();
        if (SandboxHostCoordinator.isActiveHost(this)) SandboxLifecycle.onHostPause();
    }

    @Override protected void onResume() {
        super.onResume();
        SandboxHostCoordinator.onHostResumed(this);
    }

    @Override protected void onDestroy() {
        boolean exitProcess = SandboxHostCoordinator.onHostDestroyed(this);
        super.onDestroy();
        if (!exitProcess) return;
        unbindPlatformService();
        SandboxRuntime.reportVirtualFs();
        exitIfFinished(this);
    }

    static void finishActivity(final StubActivity host) {
        if (host == null || host.isFinishing() || host.isDestroyed()) return;
        host.runOnUiThread(new Runnable() {
            @Override public void run() {
                if (!host.isFinishing() && !host.isDestroyed()) {
                    host.finishAndRemoveTask();
                }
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
