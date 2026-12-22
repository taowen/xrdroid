// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.util.Log;
import com.sanbuff.virtual.VApp;
import com.xrdroid.venture.XrServiceBindings;
import com.xrdroid.venture.XrStubRuntime;
import com.xrdroid.venture.XrStubServiceHost;
/** One Android service per guest process. Target callbacks run on the main thread. */
public class StubService extends Service {
    private Object dispatch(int event, Intent envelope, int startId) {
        try {
            return VApp.nativeExc(event, this, envelope, startId);
        } catch (RuntimeException | LinkageError error) {
            Log.e("StubService", "Dispatch failed event=" + event, error);
            return null;
        }
    }

    @Override public IBinder onBind(Intent intent) {
        if (intent == null || !XrStubRuntime.prepareService(this, intent)) return null;
        return (IBinder) dispatch(VApp.NC_SERVICE_BIND, intent, 0);
    }

    @Override public boolean onUnbind(Intent intent) {
        // Each outer binding is single-use. The target's onUnbind result
        // stays with its original intent filter in the native service slot.
        dispatch(VApp.NC_SERVICE_UNBIND, intent, 0);
        return false;
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || !XrStubRuntime.prepareService(this, intent)) return START_NOT_STICKY;
        if (intent.getBooleanExtra("XRDROID_STOP_SERVICE", false)) {
            dispatch(VApp.NC_SERVICE_STOP, intent, startId);
        } else {
            intent.putExtra("XRDROID_START_FLAGS", flags);
            dispatch(VApp.NC_STUB_SVC_ARGS, intent, startId);
        }
        return START_NOT_STICKY;
    }

    // JNI adapters. Only the native dispatcher owns service instances.
    public final Service createTarget(Intent envelope) throws Exception {
        return XrStubServiceHost.create(this, envelope);
    }

    public final Object invokeTarget(Service service, Intent envelope, int event, int startId,
            XrServiceBindings bindings) {
        return XrStubServiceHost.invoke(service, envelope, event, startId, bindings);
    }

    @Override public void onDestroy() {
        try { dispatch(VApp.NC_SERVICE_DESTROY, null, 0); }
        finally { super.onDestroy(); }
    }
}
