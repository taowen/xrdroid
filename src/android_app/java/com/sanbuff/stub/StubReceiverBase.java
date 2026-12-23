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
    public static volatile Intent sLastIntent;
    public static volatile StubReceiverBase sLastStub;

    public StubReceiverBase() {}

    // Local message only. ActivityThread casts the host Application base to
    // ContextImpl, so keep the system ActivityInfo's ApplicationInfo intact.
    private static final class DeliveryIntent extends Intent {
        private Context target;
        private final android.content.ComponentName guest;

        private DeliveryIntent(Context target, Intent payload, android.content.pm.ActivityInfo info) {
            super(payload);
            this.target = target;
            guest = payload.getComponent();
            setClassName(info.packageName, Delivery.class.getName());
            info.name = Delivery.class.getName();
        }
    }

    private static native void deliverGuest(BroadcastReceiver holder, Context target,
            ClassLoader loader, String name, Intent intent);

    // Only ActivityThread instantiates this class. A parcelled Intent cannot
    // carry the in-process context or replay an already consumed delivery.
    public static final class Delivery extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {
            if (!(intent instanceof DeliveryIntent)) return;
            DeliveryIntent message = (DeliveryIntent) intent;
            Context target = message.target;
            message.target = null;
            if (target == null || message.guest == null) return;
            message.setComponent(message.guest);
            ClassLoader loader = target.getClassLoader();
            message.setExtrasClassLoader(loader);
            deliverGuest(this, target, loader, message.guest.getClassName(), message);
        }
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
        try {
            Intent pending;
            synchronized (StubReceiverBase.class) {
                sLastStub = this;
                sLastIntent = intent;
                try {
                    pending = XrStubRuntime.claimReceiver(this);
                } catch (Throwable failure) {
                    sLastStub = null;
                    sLastIntent = null;
                    throw failure;
                }
            }
            if (pending == null) return;
            Looper main = Looper.getMainLooper();
            if (Looper.myLooper() == main) {
                XrStubRuntime.receive(context, pending, this);
                return;
            }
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
