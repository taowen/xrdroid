// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.app.Service;
import android.content.ComponentName;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.ApplicationInfo;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;
import com.sanbuff.virtual.VApp;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** NC16 owns renderer selection. Android owns the isolated child process. */
public class WebViewRendererStub extends Service {
    private static final String TAG = "WVRendererStub";
    private final Handler main = new Handler(Looper.getMainLooper());
    private Child child;

    private final class Child implements ServiceConnection {
        final CountDownLatch ready = new CountDownLatch(1);
        volatile IBinder binder;

        private boolean closed;

        @Override public synchronized void onServiceConnected(ComponentName name, IBinder service) {
            if (closed) return;
            binder = service;
            ready.countDown();
        }
        @Override public synchronized void onServiceDisconnected(ComponentName name) {
            if (closed) return;
            closed = true;
            binder = null;
            ready.countDown();
            // NC16 returned the child Binder itself. A reconnect cannot
            // replace that handle in the caller. Retire only this binding.
            main.post(() -> {
                if (child == this) release();
            });
        }
        @Override public void onNullBinding(ComponentName name) { onServiceDisconnected(name); }
        @Override public void onBindingDied(ComponentName name) { onServiceDisconnected(name); }
    }

    @Override public IBinder onBind(Intent intent) {
        try {
            return (IBinder) VApp.nativeExc(VApp.NC_RENDERER_BIND, this, intent, null);
        } catch (RuntimeException | LinkageError failure) {
            Log.w(TAG, "Renderer binding failed", failure);
            return null;
        }
    }

    // Called by NC16 on this stub's main thread. The direct executor allows
    // Binder callbacks to complete independently of the waiting main looper.
    private IBinder bindRenderer(ApplicationInfo provider, String name, Intent original) {
        if (child != null) {
            IBinder active = child.binder;
            if (active != null && active.isBinderAlive()) return null;
            release();
        }
        Intent target = new Intent(original).setComponent(new ComponentName(provider.packageName, name))
                .setPackage(provider.packageName);
        String instance = target.getStringExtra("XR_RENDERER_INSTANCE");
        target.removeExtra("XR_RENDERER_INSTANCE");
        for (String key : new String[]{"TARGET_PACKAGE", "TARGET_PROFILE", "TARGET_WV_SERVICE"})
            target.removeExtra(key);
        // Chromium reads its optional bind parameters from a non-null
        // Bundle even when the caller supplied only the routing extras.
        if (target.getExtras() == null) target.replaceExtras(new android.os.Bundle());
        Child pending = new Child();
        boolean bound = false;
        try {
            bound = bindIsolatedService(target, BIND_AUTO_CREATE | BIND_EXTERNAL_SERVICE,
                    instance != null ? instance : "xr" + android.os.Process.myPid(), Runnable::run, pending);
            if (!bound || !pending.ready.await(2, TimeUnit.SECONDS)) return null;
            IBinder binder = pending.binder;
            if (binder == null || !binder.isBinderAlive()) return null;
            child = pending;
            return binder;
        } catch (InterruptedException stop) {
            Thread.currentThread().interrupt();
            return null;
        } finally {
            if (bound && child != pending) unbindService(pending);
        }
    }

    private void release() {
        Child current = child;
        child = null;
        if (current != null) unbindService(current);
    }

    @Override public boolean onUnbind(Intent intent) {
        release();
        return false;
    }

    @Override public void onDestroy() {
        release();
        super.onDestroy();
    }
}
