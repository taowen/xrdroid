// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Service;
import android.content.Intent;
import android.util.Log;
import java.util.WeakHashMap;

/**
 * Original StubService/nativeExc(22) service start bridge.
 *
 * XRDroid hosts the guest Service instance directly as a generated subclass of
 * the target Service.  Android delivers the routed envelope to that instance;
 * this bridge rebuilds the original StubService payload (TARGET_SERVICE_CLASS,
 * VDSK_ORIG_INTENT) and reports the start through VApp.nativeExc(22) before the
 * target onStartCommand runs.  The native engine validates the payload, records
 * the service in its original service table and posts ServiceStartAck(24).
 */
public final class XrServiceBridge {
    private static final String TAG = "XrGame";
    private static final int START_NOT_STICKY = Service.START_NOT_STICKY;
    private static final WeakHashMap<Object, String> targets = new WeakHashMap<>();

    private XrServiceBridge() {}

    private static String targetClass(Intent envelope, Intent delivered) {
        if (delivered != null && delivered.getComponent() != null)
            return delivered.getComponent().getClassName();
        if (envelope != null) {
            String target = envelope.getStringExtra(XrComponentFactory.TARGET);
            if (target != null && !target.isEmpty()) return target;
        }
        return null;
    }

    /**
     * Generated Service.onStartCommand hook (original StubService.onStartCommand).
     *
     * Passes the start through nativeExc(22).  A null Intent restart still
     * reaches nativeExc(22) with a null payload, exactly like StubService;
     * the return value is the original Integer result, falling back to 2
     * (START_NOT_STICKY) on non-Integer results or exceptions.
     */
    public static int start(Object service, Intent envelope, Intent delivered,
            int startId) {
        if (!(service instanceof Service)) return START_NOT_STICKY;
        Intent args = null;
        if (envelope != null && delivered != null) {
            String target = targetClass(envelope, delivered);
            if (target != null && !target.isEmpty()) {
                args = new Intent();
                args.putExtra("TARGET_SERVICE_CLASS", target);
                args.putExtra("VDSK_ORIG_INTENT", delivered);
                args.putExtra("XRDROID_HOSTED_SERVICE", true);
                synchronized (targets) {
                    targets.put(service, target);
                }
            }
        }
        try {
            Object result = XrEngine.nativeExc(
                    com.sanbuff.virtual.VApp.NC_STUB_SVC_ARGS, service, args,
                    Integer.valueOf(startId));
            if (result instanceof Integer) return ((Integer) result).intValue();
            return START_NOT_STICKY;
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "nativeExc(22) service start unavailable: " + error);
            return START_NOT_STICKY;
        }
    }

    /** Generated Service.onDestroy hook: release the original service record. */
    public static void noteDestroy(Object service) {
        String target;
        synchronized (targets) {
            target = targets.remove(service);
        }
        if (target == null || target.isEmpty()) return;
        try {
            XrEngine.nativeExc(25, target, Integer.valueOf(-1), null);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "nativeExc(25) service stop unavailable: " + error);
        }
    }
}
