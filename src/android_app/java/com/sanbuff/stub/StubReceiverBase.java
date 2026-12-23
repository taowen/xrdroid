// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import com.xrdroid.venture.XrStubRuntime;

/** Original Sanbuff receiver base retained for framework cache parity. */
public class StubReceiverBase extends BroadcastReceiver {
    // Explicit broadcasts to a guest's live main process.
    public static final class Panel1 extends StubReceiverBase {}
    public static final class Panel2 extends StubReceiverBase {}
    public static final class Panel3 extends StubReceiverBase {}
    public static final class Panel4 extends StubReceiverBase {}
    public static final class Panel5 extends StubReceiverBase {}
    public static final class Panel6 extends StubReceiverBase {}
    public static final class Panel7 extends StubReceiverBase {}
    public static final class Panel8 extends StubReceiverBase {}
    public static final class Panel9 extends StubReceiverBase {}
    public static final class Panel10 extends StubReceiverBase {}

    public static volatile Intent sLastIntent;
    public static volatile StubReceiverBase sLastStub;

    public StubReceiverBase() {}

    private String registeredClass;
    private int registeredSlot;
    private boolean serviceWorker;

    // Called once by nativeExc(1). Framework retains the receiver for the
    // lifetime of the Application and owns its dispatcher and pending result.
    private void register(Context app, String name, android.content.IntentFilter filter,
                          String permission, int slot, boolean service) {
        registeredClass = name;
        registeredSlot = slot;
        serviceWorker = service;
        app.registerReceiver(this, filter, permission, null, Context.RECEIVER_NOT_EXPORTED);
    }

    // A private holder keeps the original stub empty while ActivityThread
    // checks it on the sending thread. The guest may still take goAsync().
    private static native boolean attachResult(StubReceiverBase holder, PendingResult result);

    private static void deliverDeferred(Context context, Intent intent, PendingResult result) {
        StubReceiverBase holder = new StubReceiverBase();
        boolean attached = false;
        try {
            if (result != null) {
                attached = attachResult(holder, result);
                if (!attached) {
                    Log.w("StubReceiver", "Cannot transfer deferred broadcast result");
                    return;
                }
            }
            XrStubRuntime.receive(context, intent, holder);
        } catch (Throwable error) {
            Log.w("StubReceiver", "Deferred receive failed: " + error);
        } finally {
            PendingResult remaining = attached ? holder.goAsync() : result;
            if (remaining != null) remaining.finish();
        }
    }

    @Override public void onReceive(Context context, Intent intent) {
        if (intent == null) return;
        try {
            if (registeredClass != null) {
                intent = XrStubRuntime.processBroadcast(context, intent, registeredClass,
                        registeredSlot, serviceWorker);
                if (intent == null) return;
            }
            Looper main = Looper.getMainLooper();
            if (Looper.myLooper() == main) {
                // Manifest finish can run on QueuedWork. Never overwrite an
                // outstanding publication, even if the system token is reused.
                if (registeredClass == null && XrStubRuntime.awaitReceiverFinish(this)) {
                    synchronized (StubReceiverBase.class) {
                        if (sLastStub == null && sLastIntent == null) {
                            sLastStub = this;
                            sLastIntent = intent;
                            return;
                        }
                    }
                }
                XrStubRuntime.receive(context, intent, this);
                return;
            }
            Intent pending = intent;
            Handler handler = new Handler(main);
            PendingResult result = goAsync();
            boolean posted = false;
            try {
                posted = handler.post(() -> deliverDeferred(context, pending, result));
                Log.i("StubReceiver", "Receiver main handoff posted=" + posted);
            } finally {
                if (!posted && result != null) result.finish();
            }
        } catch (Throwable error) {
            Log.w("StubReceiver", "stub receive failed: " + error);
        }
    }
}
