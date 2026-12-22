// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.util.Log;
import com.sanbuff.virtual.VApp;

/** Original Sanbuff service base forwarding onStartCommand to nativeExc(22). */
public class StubService extends Service {
    private static final String TAG = "StubService";

    public StubService() {}

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public void onCreate() { super.onCreate(); }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        try {
            Object result = VApp.nativeExc(VApp.NC_STUB_SVC_ARGS, this, intent,
                    Integer.valueOf(startId));
            if (result instanceof Integer) return ((Integer) result).intValue();
        } catch (Throwable error) {
            Log.w(TAG, "stub svc args failed: " + error);
        }
        return START_NOT_STICKY;
    }
}
