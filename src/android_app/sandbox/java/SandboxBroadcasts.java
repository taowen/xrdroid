// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Application;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Message;
import android.os.Process;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.WeakHashMap;

/**
 * In-process static BroadcastReceiver dispatcher with ordered result chains,
 * goAsync() / IActivityManager.finishReceiver support, and API 34-36 sender
 * identity propagation. Split out of SandboxPackageStore.java.
 */
final class SandboxBroadcasts {
    private static final String TAG = "XRdroid";
    private static final Map<IBinder, PendingBroadcast> sPendingBroadcasts = new HashMap<>();
    private static final WeakHashMap<IBinder, Boolean> sKnownReceiverTokens = new WeakHashMap<>();

    private static final class PendingBroadcast {
        final Intent intent;
        final List<String> receiverClasses;
        final IBinder resultTo;
        final boolean ordered;
        int nextIdx;
        int resultCode;
        String resultData;
        Bundle resultExtras;

        PendingBroadcast(Intent intent, List<String> receiverClasses, IBinder resultTo,
                         int initCode, String initData, Bundle initExtras, boolean ordered) {
            this.intent = new Intent(intent);
            this.receiverClasses = receiverClasses;
            this.resultTo = resultTo;
            this.resultCode = initCode;
            this.resultData = initData;
            this.resultExtras = initExtras != null ? new Bundle(initExtras) : null;
            this.ordered = ordered;
        }
    }

    private SandboxBroadcasts() {}

    static void deliverIntentReceiver(IBinder resultTo, Intent intent, int code,
                                      String data, Bundle extras, boolean ordered) {
        if (resultTo == null || intent == null) return;
        try {
            Class<?> stub = Class.forName("android.content.IIntentReceiver$Stub");
            Object iface = stub.getMethod("asInterface", IBinder.class).invoke(null, resultTo);
            if (iface == null) return;
            Application app = SandboxPackageStore.currentGuestApplication();
            ClassLoader cl = app != null ? app.getClassLoader() : null;
            String guestPkg = SandboxPackageStore.guestPackage();
            Intent copy = new Intent(intent);
            Bundle extrasCopy = extras != null ? new Bundle(extras) : null;
            if (cl != null) {
                copy.setExtrasClassLoader(cl);
                if (extrasCopy != null) extrasCopy.setClassLoader(cl);
            }
            Class<?> cls = iface.getClass();
            try {
                Method m10 = cls.getMethod("performReceive", Intent.class, int.class,
                        String.class, Bundle.class, boolean.class, boolean.class,
                        boolean.class, int.class, int.class, String.class);
                m10.invoke(iface, copy, Integer.valueOf(code), data, extrasCopy,
                        Boolean.valueOf(ordered), Boolean.FALSE, Boolean.valueOf(!ordered),
                        Integer.valueOf(0), Integer.valueOf(Process.myUid()), guestPkg);
                return;
            } catch (NoSuchMethodException ignored) {
            }
            Method m7 = cls.getMethod("performReceive", Intent.class, int.class,
                    String.class, Bundle.class, boolean.class, boolean.class, int.class);
            m7.invoke(iface, copy, Integer.valueOf(code), data, extrasCopy,
                    Boolean.valueOf(ordered), Boolean.FALSE, Integer.valueOf(0));
        } catch (Throwable t) {
            Log.w(TAG, "deliverIntentReceiver failed: " + t.getMessage());
        }
    }

    private static Object newReceiverData(Intent intent, int initCode, String initData,
                                          Bundle initExtras, boolean ordered, boolean trackFinish,
                                          IBinder token, ActivityInfo info)
            throws ReflectiveOperationException {
        Class<?> rdCls = Class.forName("android.app.ActivityThread$ReceiverData");
        boolean assumeDelivered = !trackFinish;
        int uid = Process.myUid();
        String sendingPkg = SandboxPackageStore.guestPackage();
        for (Constructor<?> c : rdCls.getDeclaredConstructors()) {
            Class<?>[] pt = c.getParameterTypes();
            c.setAccessible(true);
            if (pt.length == 11 && pt[0] == Intent.class && pt[4] == boolean.class
                    && pt[5] == boolean.class && pt[6] == boolean.class
                    && pt[7] == IBinder.class && pt[10] == String.class) {
                return c.newInstance(intent, Integer.valueOf(initCode), initData, initExtras,
                        Boolean.valueOf(ordered), Boolean.FALSE, Boolean.valueOf(assumeDelivered),
                        token, Integer.valueOf(0), Integer.valueOf(uid), sendingPkg);
            }
        }
        for (Constructor<?> c : rdCls.getDeclaredConstructors()) {
            Class<?>[] pt = c.getParameterTypes();
            c.setAccessible(true);
            if (pt.length == 10 && pt[0] == Intent.class && pt[6] == IBinder.class
                    && pt[9] == ActivityInfo.class) {
                return c.newInstance(intent, Integer.valueOf(initCode), initData, initExtras,
                        Boolean.valueOf(ordered), Boolean.FALSE, token,
                        Integer.valueOf(0), Integer.valueOf(0), info);
            }
            if (pt.length == 9 && pt[0] == Intent.class && pt[6] == IBinder.class) {
                return c.newInstance(intent, Integer.valueOf(initCode), initData, initExtras,
                        Boolean.valueOf(ordered), Boolean.FALSE, token,
                        Integer.valueOf(0), Integer.valueOf(0));
            }
        }
        throw new NoSuchMethodException("ActivityThread$ReceiverData constructor not found");
    }

    private static boolean dispatchReceiverViaHandler(Application app, String clsName,
                                                      Intent origIntent, int initCode,
                                                      String initData, Bundle initExtras,
                                                      boolean ordered, boolean trackFinish,
                                                      IBinder token) {
        if (SandboxPackageStore.getComponentEnabledSetting(clsName)
                == PackageManager.COMPONENT_ENABLED_STATE_DISABLED) {
            return false;
        }
        try {
            ActivityInfo info = SandboxPackageStore.findReceiverInfo(clsName);
            if (info == null) return false;
            String guestPkg = SandboxPackageStore.guestPackage();
            ClassLoader cl = app.getClassLoader();
            Intent copy = new Intent(origIntent);
            if (guestPkg != null) copy.setComponent(new ComponentName(guestPkg, clsName));
            copy.setExtrasClassLoader(cl);
            Bundle extrasCopy = initExtras != null ? new Bundle(initExtras) : null;
            if (extrasCopy != null) extrasCopy.setClassLoader(cl);

            Object rxData = newReceiverData(copy, initCode, initData, extrasCopy,
                    ordered, trackFinish, token, info);
            Field infoF = rxData.getClass().getDeclaredField("info");
            infoF.setAccessible(true);
            infoF.set(rxData, info);
            Field compatF = rxData.getClass().getDeclaredField("compatInfo");
            compatF.setAccessible(true);
            compatF.set(rxData, SandboxTransactions.defaultCompatInfo());

            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Object at = atCls.getMethod("currentActivityThread").invoke(null);
            Field hF = atCls.getDeclaredField("mH");
            hF.setAccessible(true);
            Handler h = (Handler) hF.get(at);
            int what = 113; // ActivityThread.H.RECEIVER
            try {
                Class<?> hCls = Class.forName("android.app.ActivityThread$H");
                Field rF = hCls.getDeclaredField("RECEIVER");
                rF.setAccessible(true);
                what = rF.getInt(null);
            } catch (Throwable ignored) {
            }
            synchronized (SandboxBroadcasts.class) {
                sKnownReceiverTokens.put(token, Boolean.TRUE);
            }
            Message msg = Message.obtain(h, what, rxData);
            return h.sendMessage(msg);
        } catch (Throwable t) {
            Log.w(TAG, "Static receiver dispatch failed for " + clsName + ": " + t.getMessage());
            return false;
        }
    }

    private static void advancePendingBroadcast(PendingBroadcast pb) {
        Application app = SandboxPackageStore.currentGuestApplication();
        while (pb.nextIdx < pb.receiverClasses.size()) {
            String clsName = pb.receiverClasses.get(pb.nextIdx++);
            if (app == null) break;
            IBinder token = new Binder();
            synchronized (SandboxBroadcasts.class) {
                sPendingBroadcasts.put(token, pb);
            }
            if (dispatchReceiverViaHandler(app, clsName, pb.intent, pb.resultCode,
                    pb.resultData, pb.resultExtras, pb.ordered, true, token)) {
                return;
            }
            synchronized (SandboxBroadcasts.class) {
                sPendingBroadcasts.remove(token);
            }
        }
        if (pb.resultTo != null) {
            deliverIntentReceiver(pb.resultTo, pb.intent, pb.resultCode,
                    pb.resultData, pb.resultExtras, false);
        }
    }

    static boolean onFinishReceiver(IBinder token, int resultCode, String resultData,
                                    Bundle resultExtras, boolean abortBroadcast) {
        if (token == null) return false;
        PendingBroadcast pb;
        boolean known;
        synchronized (SandboxBroadcasts.class) {
            pb = sPendingBroadcasts.remove(token);
            known = sKnownReceiverTokens.containsKey(token);
        }
        if (pb == null) return known;
        pb.resultCode = resultCode;
        pb.resultData = resultData;
        pb.resultExtras = resultExtras != null ? new Bundle(resultExtras) : null;
        if (!abortBroadcast && pb.nextIdx < pb.receiverClasses.size()) {
            advancePendingBroadcast(pb);
        } else if (pb.resultTo != null) {
            deliverIntentReceiver(pb.resultTo, pb.intent, pb.resultCode,
                    pb.resultData, pb.resultExtras, false);
        }
        return true;
    }

    // Returns true when the broadcast was handled completely locally (caller
    // should return BROADCAST_SUCCESS without calling AMS). For unordered
    // implicit broadcasts, dispatches matching static receivers locally and
    // returns false so AMS still delivers to dynamically registered receivers.
    static boolean dispatchStaticBroadcast(Intent intent, IBinder resultTo, int initCode,
                                           String initData, Bundle initExtras, boolean ordered) {
        String guestPkg = SandboxPackageStore.guestPackage();
        if (intent == null || guestPkg == null) return false;
        Application app = SandboxPackageStore.currentGuestApplication();
        if (app == null) return false;
        ComponentName cn = intent.getComponent();
        if (cn != null) {
            if (!guestPkg.equals(cn.getPackageName())) return false;
            ActivityInfo info = SandboxPackageStore.findReceiverInfo(cn.getClassName());
            if (info == null || info.name == null) return false;
            boolean trackFinish = ordered || resultTo != null;
            if (trackFinish) {
                List<String> list = new ArrayList<>(1);
                list.add(info.name);
                advancePendingBroadcast(new PendingBroadcast(
                        intent, list, resultTo, initCode, initData, initExtras, ordered));
            } else {
                dispatchReceiverViaHandler(app, info.name, intent, initCode, initData,
                        initExtras, false, false, new Binder());
            }
            return true;
        }
        String pkg = intent.getPackage();
        String action = intent.getAction();
        if (action == null || (pkg != null && !guestPkg.equals(pkg))) return false;
        ManifestXml.ParsedManifest parsed = SandboxPackageStore.parsedManifest();
        if (parsed == null) return false;
        List<String> matched = new ArrayList<>();
        for (ManifestXml.ComponentEntry ce : parsed.receivers) {
            if (ce == null || ce.name == null || !ce.allActions.contains(action)) continue;
            if (SandboxPackageStore.getComponentEnabledSetting(ce.name)
                    == PackageManager.COMPONENT_ENABLED_STATE_DISABLED) {
                continue;
            }
            matched.add(ce.name);
        }
        if (matched.isEmpty()) return false;
        if (ordered || resultTo != null) {
            advancePendingBroadcast(new PendingBroadcast(
                    intent, matched, resultTo, initCode, initData, initExtras, ordered));
            return true;
        }
        for (String clsName : matched) {
            dispatchReceiverViaHandler(app, clsName, intent, initCode, initData,
                    initExtras, false, false, new Binder());
        }
        return false;
    }
}
