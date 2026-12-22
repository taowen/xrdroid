// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.util.Log;

/** WebView renderer service stub mirroring Sanbuff's WebViewRendererStub.
 * onBind forwards to the ported native callback (NC_RENDERER_BIND). */
public class WebViewRendererStub extends Service {
    private static final String TAG = "WVRendererStub";

    @Override
    public IBinder onBind(Intent intent) {
        Log.e(TAG, "onBind comp=" + (intent == null ? null : intent.getComponent()));
        try {
            Object result = com.sanbuff.virtual.VApp.nativeExc(
                    com.sanbuff.virtual.VApp.NC_RENDERER_BIND, this, intent, null);
            Log.e(TAG, "onBind → native binder=" + result);
            return result instanceof IBinder ? (IBinder) result : null;
        } catch (Throwable error) {
            Log.e(TAG, "onBind native 失败: " + Log.getStackTraceString(error));
            return null;
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        Log.e(TAG, "onCreate pid=" + android.os.Process.myPid()
                + " uid=" + android.os.Process.myUid());
    }
}
