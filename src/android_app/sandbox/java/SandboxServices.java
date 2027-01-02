// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.ActivityManager;
import android.app.Application;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.os.RemoteException;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Lifecycle manager for local (main-process) guest Services and stub-slot
 * router for remote/isolated guest Services (hosted in :svc1..:svc8).
 */
final class SandboxServices {
    private static final String TAG = "XRdroid";
    static final String CAT_TARGET_SVC = "__xrdroid_svc:";
    static final String CAT_TARGET_PROC = "__xrdroid_proc:";
    private static final int REMOTE_STUB_COUNT = 8;
    private static final String ISVC_CONN_DESC = "android.app.IServiceConnection";

    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final Map<String, LocalServiceRecord> sServices = new HashMap<>();
    private static final Map<IBinder, LocalServiceRecord> sTokens = new HashMap<>();
    private static final Map<IBinder, BoundConn> sConns = new HashMap<>();
    private static final RemoteSlot[] sRemoteSlots = new RemoteSlot[REMOTE_STUB_COUNT];
    private static final Map<IBinder, RemoteConn> sRemoteConns = new HashMap<>();
    private static long sSlotClock;

    static {
        for (int i = 0; i < REMOTE_STUB_COUNT; ++i) {
            sRemoteSlots[i] = new RemoteSlot(i + 1);
        }
    }

    private static final class RemoteSlot {
        final int index;
        String processKey;
        boolean isolated;
        int refCount;
        long lastUsed;

        RemoteSlot(int index) {
            this.index = index;
        }
    }

    private static final class RemoteConn {
        final RemoteSlot slot;
        final IBinder wrappedConn;

        RemoteConn(RemoteSlot slot, IBinder wrappedConn) {
            this.slot = slot;
            this.wrappedConn = wrappedConn;
        }
    }

    private static final class RemoteServiceConnectionProxy extends Binder {
        private final IBinder mOrigConn;
        private final ComponentName mGuestComponent;

        RemoteServiceConnectionProxy(IBinder origConn, ComponentName guestComponent) {
            mOrigConn = origConn;
            mGuestComponent = guestComponent;
            attachInterface(null, ISVC_CONN_DESC);
        }

        @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
                throws RemoteException {
            if (code == FIRST_CALL_TRANSACTION) {
                data.enforceInterface(ISVC_CONN_DESC);
                data.readTypedObject(ComponentName.CREATOR);
                IBinder service = data.readStrongBinder();
                Parcel fwd = Parcel.obtain();
                try {
                    fwd.writeInterfaceToken(ISVC_CONN_DESC);
                    fwd.writeTypedObject(mGuestComponent, 0);
                    fwd.writeStrongBinder(service);
                    if (data.dataAvail() > 0) {
                        fwd.appendFrom(data, data.dataPosition(), data.dataAvail());
                    }
                    return mOrigConn.transact(code, fwd, reply, flags);
                } finally {
                    fwd.recycle();
                }
            }
            return super.onTransact(code, data, reply, flags);
        }
    }

    private static final class BoundConn {
        final LocalServiceRecord record;
        final IBinder connBinder;

        BoundConn(LocalServiceRecord record, IBinder connBinder) {
            this.record = record;
            this.connBinder = connBinder;
        }
    }

    private static final class LocalServiceRecord {
        final ComponentName component;
        final ServiceInfo info;
        final IBinder token = new Binder();
        final List<BoundConn> conns = new ArrayList<>();
        Service service;
        boolean created;
        boolean destroyed;
        boolean startRequested;
        boolean boundOnce;
        boolean unboundAll;
        boolean allowRebind;
        int lastStartId;
        Intent bindIntent;
        IBinder binder;

        LocalServiceRecord(ComponentName component, ServiceInfo info) {
            this.component = component;
            this.info = info;
        }
    }

    private SandboxServices() {}

    private static ServiceInfo resolveGuestService(Intent intent) {
        String guestPkg = SandboxPackageStore.guestPackage();
        if (guestPkg == null || intent == null) return null;
        ServiceInfo si = null;
        ComponentName cn = intent.getComponent();
        if (cn != null) {
            if (!guestPkg.equals(cn.getPackageName())) return null;
            si = SandboxPackageStore.findServiceInfo(cn.getClassName());
        } else {
            android.content.pm.ResolveInfo ri = SandboxPackageStore.resolveService(intent);
            if (ri != null) si = ri.serviceInfo;
        }
        return (si != null && si.name != null) ? si : null;
    }

    private static boolean isRemoteService(ServiceInfo si, String guestPkg) {
        if ((si.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) != 0) return true;
        return si.processName != null && !si.processName.isEmpty() && !guestPkg.equals(si.processName);
    }

    private static ServiceInfo resolveLocalService(Intent intent) {
        String guestPkg = SandboxPackageStore.guestPackage();
        ServiceInfo si = resolveGuestService(intent);
        if (si == null || guestPkg == null) return null;
        if (isRemoteService(si, guestPkg)) return null;
        return si;
    }

    static Object[] prepareRemoteBind(Intent intent, IBinder connBinder, String instanceName) {
        String guestPkg = SandboxPackageStore.guestPackage();
        ServiceInfo si = resolveGuestService(intent);
        if (si == null || guestPkg == null) return null;
        boolean isolated = (si.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) != 0
                || (instanceName != null && !instanceName.isEmpty());
        if (!isolated && !isRemoteService(si, guestPkg)) return null;

        String targetProc = (si.processName != null && !si.processName.isEmpty())
                ? si.processName : guestPkg;
        String hostPkg = SandboxRuntime.hostPackage();
        if (hostPkg == null || hostPkg.isEmpty()) hostPkg = "com.xrdroid.venture";

        RemoteSlot chosen;
        IBinder wrappedConn = connBinder;
        synchronized (SandboxServices.class) {
            chosen = allocateRemoteSlotLocked(targetProc, isolated);
            chosen.processKey = targetProc;
            chosen.isolated = isolated;
            chosen.refCount++;
            chosen.lastUsed = ++sSlotClock;
            if (connBinder != null) {
                ComponentName guestComp = new ComponentName(guestPkg, si.name);
                wrappedConn = new RemoteServiceConnectionProxy(connBinder, guestComp);
                sRemoteConns.put(connBinder, new RemoteConn(chosen, wrappedConn));
            }
        }

        // Route via StubService$S<N> using Intent categories so mExtras (which may
        // carry ParcelFileDescriptors or guest Parcelables) is never unparceled here.
        Intent stubIntent = new Intent(intent);
        stubIntent.setClassName(hostPkg, "com.xrdroid.sandbox.StubService$S" + chosen.index);
        stubIntent.addCategory(CAT_TARGET_SVC + si.name);
        stubIntent.addCategory(CAT_TARGET_PROC + targetProc);
        Log.i(TAG, "Route remote guest service " + si.name + " (" + targetProc
                + (isolated ? ", isolated" : "") + ") -> :svc" + chosen.index);
        return new Object[] { stubIntent, wrappedConn };
    }

    private static RemoteSlot allocateRemoteSlotLocked(String processKey, boolean isolated) {
        if (!isolated) {
            for (RemoteSlot slot : sRemoteSlots) {
                if (slot.refCount > 0 && !slot.isolated && processKey.equals(slot.processKey)) {
                    return slot;
                }
            }
        }
        RemoteSlot freeLru = null;
        RemoteSlot busyLru = sRemoteSlots[0];
        for (RemoteSlot slot : sRemoteSlots) {
            if (slot.refCount == 0) {
                if (freeLru == null || slot.lastUsed < freeLru.lastUsed) {
                    freeLru = slot;
                }
            }
            if (slot.lastUsed < busyLru.lastUsed) {
                busyLru = slot;
            }
        }
        return freeLru != null ? freeLru : busyLru;
    }

    // AMS keys both updateServiceGroup and unbindService by the binder it
    // received at bind time. A priority change must not consume the binding.
    static IBinder remoteServiceConnection(IBinder origConnBinder, boolean unbind) {
        if (origConnBinder == null) return null;
        synchronized (SandboxServices.class) {
            RemoteConn rc = unbind ? sRemoteConns.remove(origConnBinder) : sRemoteConns.get(origConnBinder);
            if (rc == null) return null;
            if (unbind && rc.slot.refCount > 0) {
                rc.slot.refCount--;
            }
            return rc.wrappedConn;
        }
    }

    private static LocalServiceRecord getOrCreateLocked(ServiceInfo si) {
        LocalServiceRecord rec = sServices.get(si.name);
        if (rec == null || rec.destroyed) {
            rec = new LocalServiceRecord(new ComponentName(si.packageName, si.name), si);
            sServices.put(si.name, rec);
            sTokens.put(rec.token, rec);
        }
        return rec;
    }

    private static void postOnMain(Runnable r) {
        if (Looper.myLooper() == Looper.getMainLooper()) r.run();
        else MAIN.post(r);
    }

    private static Context createServiceBaseContext(Application app, Object activityThread) {
        Context appBase = app.getBaseContext();
        try {
            Field pkgInfoF = appBase.getClass().getDeclaredField("mPackageInfo");
            pkgInfoF.setAccessible(true);
            Object loadedApk = pkgInfoF.get(appBase);
            if (loadedApk != null && activityThread != null) {
                Method createAppCtx = appBase.getClass().getDeclaredMethod(
                        "createAppContext", activityThread.getClass(), loadedApk.getClass());
                createAppCtx.setAccessible(true);
                Object ctx = createAppCtx.invoke(null, activityThread, loadedApk);
                if (ctx instanceof Context) return (Context) ctx;
            }
        } catch (Throwable t) {
            Log.w(TAG, "createAppContext fallback for service: " + t.getMessage());
        }
        return appBase;
    }

    static Service createGuestService(String className, IBinder token) {
        Application app = SandboxPackageStore.currentGuestApplication();
        if (app == null) {
            throw new IllegalStateException("No guest Application for service " + className);
        }
        try {
            Object at = Class.forName("android.app.ActivityThread")
                    .getMethod("currentActivityThread").invoke(null);
            Object am = ActivityManager.class.getMethod("getService").invoke(null);
            Context baseCtx = createServiceBaseContext(app, at);
            Service svc = (Service) app.getClassLoader()
                    .loadClass(className).getDeclaredConstructor().newInstance();
            Method attach = null;
            for (Method m : Service.class.getDeclaredMethods()) {
                if ("attach".equals(m.getName()) && m.getParameterCount() == 6) {
                    attach = m;
                    break;
                }
            }
            if (attach == null) {
                throw new NoSuchMethodException("Service.attach(6)");
            }
            attach.setAccessible(true);
            attach.invoke(svc, baseCtx, at, className, token, app, am);
            svc.onCreate();
            return svc;
        } catch (Throwable t) {
            Log.e(TAG, "Failed creating guest service " + className, t);
            return null;
        }
    }

    private static void ensureCreatedOnMain(LocalServiceRecord rec) {
        if (rec.created || rec.destroyed) return;
        Service svc = createGuestService(rec.info.name, rec.token);
        if (svc != null) {
            rec.service = svc;
            rec.created = true;
            return;
        }
        rec.destroyed = true;
        synchronized (SandboxServices.class) {
            if (sServices.get(rec.info.name) == rec) sServices.remove(rec.info.name);
            sTokens.remove(rec.token);
        }
    }

    private static void destroyOnMain(LocalServiceRecord rec) {
        synchronized (SandboxServices.class) {
            if (rec.destroyed) return;
            rec.destroyed = true;
            if (sServices.get(rec.info.name) == rec) sServices.remove(rec.info.name);
            sTokens.remove(rec.token);
        }
        if (rec.created && rec.service != null) {
            try {
                rec.service.onDestroy();
            } catch (Throwable t) {
                Log.w(TAG, "Local service onDestroy failed for " + rec.info.name + ": " + t.getMessage());
            }
        }
    }

    private static void deliverConnected(IBinder connBinder, ComponentName name, IBinder service) {
        if (connBinder == null) return;
        try {
            Class<?> stub = Class.forName("android.app.IServiceConnection$Stub");
            Object iface = stub.getMethod("asInterface", IBinder.class).invoke(null, connBinder);
            if (iface == null) return;
            try {
                Method m3 = iface.getClass().getMethod("connected",
                        ComponentName.class, IBinder.class, boolean.class);
                m3.invoke(iface, name, service, Boolean.FALSE);
            } catch (NoSuchMethodException e) {
                Method m2 = iface.getClass().getMethod("connected",
                        ComponentName.class, IBinder.class);
                m2.invoke(iface, name, service);
            }
        } catch (Throwable t) {
            Log.w(TAG, "IServiceConnection.connected failed for " + name + ": " + t.getMessage());
        }
    }

    static ComponentName startService(Intent intent) {
        ServiceInfo si = resolveLocalService(intent);
        if (si == null) return null;
        final LocalServiceRecord rec;
        final int startId;
        synchronized (SandboxServices.class) {
            rec = getOrCreateLocked(si);
            rec.startRequested = true;
            startId = ++rec.lastStartId;
        }
        final Intent copy = new Intent(intent);
        postOnMain(new Runnable() {
            @Override public void run() {
                ensureCreatedOnMain(rec);
                if (rec.destroyed || rec.service == null) return;
                Application app = SandboxPackageStore.currentGuestApplication();
                if (app != null) copy.setExtrasClassLoader(app.getClassLoader());
                try {
                    rec.service.onStartCommand(copy, 0, startId);
                } catch (Throwable t) {
                    Log.w(TAG, "onStartCommand failed for " + rec.info.name + ": " + t.getMessage());
                }
            }
        });
        return rec.component;
    }

    static int stopService(Intent intent) {
        ServiceInfo si = resolveLocalService(intent);
        if (si == null) return -1;
        final LocalServiceRecord rec;
        synchronized (SandboxServices.class) {
            rec = sServices.get(si.name);
            if (rec == null || rec.destroyed) return 0;
            rec.startRequested = false;
        }
        postOnMain(new Runnable() {
            @Override public void run() {
                boolean shouldDestroy;
                synchronized (SandboxServices.class) {
                    shouldDestroy = !rec.startRequested && rec.conns.isEmpty();
                }
                if (shouldDestroy) destroyOnMain(rec);
            }
        });
        return 1;
    }

    static int stopServiceToken(IBinder token, int startId) {
        if (token == null) return -1;
        final LocalServiceRecord rec;
        synchronized (SandboxServices.class) {
            rec = sTokens.get(token);
            if (rec == null) return -1;
            if (startId != -1 && startId != rec.lastStartId) return 0;
            rec.startRequested = false;
        }
        postOnMain(new Runnable() {
            @Override public void run() {
                boolean shouldDestroy;
                synchronized (SandboxServices.class) {
                    shouldDestroy = !rec.startRequested && rec.conns.isEmpty();
                }
                if (shouldDestroy) destroyOnMain(rec);
            }
        });
        return 1;
    }

    static int bindService(Intent intent, final IBinder connBinder) {
        ServiceInfo si = resolveLocalService(intent);
        if (si == null) return 0;
        final LocalServiceRecord rec;
        synchronized (SandboxServices.class) {
            rec = getOrCreateLocked(si);
            if (connBinder != null) {
                BoundConn bc = new BoundConn(rec, connBinder);
                rec.conns.add(bc);
                sConns.put(connBinder, bc);
            }
        }
        final Intent copy = new Intent(intent);
        postOnMain(new Runnable() {
            @Override public void run() {
                ensureCreatedOnMain(rec);
                if (rec.destroyed || rec.service == null) return;
                Application app = SandboxPackageStore.currentGuestApplication();
                if (app != null) copy.setExtrasClassLoader(app.getClassLoader());
                try {
                    if (!rec.boundOnce) {
                        rec.bindIntent = copy;
                        rec.binder = rec.service.onBind(copy);
                        rec.boundOnce = true;
                        rec.unboundAll = false;
                    } else if (rec.unboundAll) {
                        if (rec.allowRebind) rec.service.onRebind(copy);
                        rec.unboundAll = false;
                    }
                } catch (Throwable t) {
                    Log.w(TAG, "onBind/onRebind failed for " + rec.info.name + ": " + t.getMessage());
                }
                deliverConnected(connBinder, rec.component, rec.binder);
            }
        });
        return 1;
    }

    static boolean unbindService(IBinder connBinder) {
        if (connBinder == null) return false;
        final LocalServiceRecord rec;
        final boolean becameEmpty;
        synchronized (SandboxServices.class) {
            BoundConn bc = sConns.remove(connBinder);
            if (bc == null) return false;
            rec = bc.record;
            rec.conns.remove(bc);
            becameEmpty = rec.conns.isEmpty();
        }
        if (becameEmpty) {
            postOnMain(new Runnable() {
                @Override public void run() {
                    if (rec.destroyed || rec.service == null) return;
                    if (rec.boundOnce && !rec.unboundAll) {
                        try {
                            rec.allowRebind = rec.service.onUnbind(rec.bindIntent);
                        } catch (Throwable t) {
                            rec.allowRebind = false;
                            Log.w(TAG, "onUnbind failed for " + rec.info.name + ": " + t.getMessage());
                        }
                        rec.unboundAll = true;
                    }
                    boolean shouldDestroy;
                    synchronized (SandboxServices.class) {
                        shouldDestroy = !rec.startRequested && rec.conns.isEmpty();
                    }
                    if (shouldDestroy) destroyOnMain(rec);
                }
            });
        }
        return true;
    }

    static synchronized boolean isLocalServiceToken(IBinder token) {
        return token != null && sTokens.containsKey(token);
    }
}
