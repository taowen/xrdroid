// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.util.Log;
import com.sanbuff.virtual.VApp;
import com.xrdroid.venture.XrStubRuntime;
import com.xrdroid.venture.XrStubServiceHost;
import java.util.ArrayList;

/** Original Sanbuff service base forwarding onStartCommand to nativeExc(22).
 * XRDroid prepares the stub process (guest layout/path table/target binding)
 * and hands the target Service instance to the native service table through
 * the original nativeExc(22) entry point. */
public class StubService extends Service {
    private static final String TAG = "StubService";
    private final ArrayList<Service> hosted = new ArrayList<>();

    public StubService() {}

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public void onCreate() { super.onCreate(); }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        try {
            boolean prepared = intent != null && XrStubRuntime.prepareService(this, intent);
            Service target = prepared ? XrStubServiceHost.start(this, intent, startId) : null;
            if (target != null) {
                synchronized (hosted) { hosted.add(target); }
                // Hosted branch of the original native service dispatcher: the
                // target Service instance already exists (with XrStubContext as
                // base), nativeExc(22) records start/pending state and returns
                // the original result (2 / START_NOT_STICKY).
                intent.putExtra("XRDROID_HOSTED_SERVICE", true);
            }
            Object result = VApp.nativeExc(VApp.NC_STUB_SVC_ARGS, this, intent,
                    Integer.valueOf(startId));
            if (result instanceof Integer) return ((Integer) result).intValue();
        } catch (Throwable error) {
            Log.w(TAG, "stub svc args failed: " + error);
        }
        return START_NOT_STICKY;
    }

    @Override public void onDestroy() {
        Service[] copy;
        synchronized (hosted) { copy = hosted.toArray(new Service[0]); hosted.clear(); }
        for (Service service : copy) {
            try { VApp.nativeExc(25, service, Integer.valueOf(-1), null); }
            catch (Throwable error) { Log.w(TAG, "stub svc stop failed: " + error); }
            XrStubServiceHost.stop(service);
        }
        super.onDestroy();
    }
}
