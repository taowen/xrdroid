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
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * In-process lifecycle manager for local (main-process) guest Services.
 * Remote / isolated guest services fall through to the system AMS path.
 */
final class SandboxServices {
    private static final String TAG = "XRdroid";
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final Map<String, LocalServiceRecord> sServices = new HashMap<>();
    private static final Map<IBinder, LocalServiceRecord> sTokens = new HashMap<>();
    private static final Map<IBinder, BoundConn> sConns = new HashMap<>();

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

    private static ServiceInfo resolveLocalService(Intent intent) {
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
        if (si == null || si.name == null) return null;
        if ((si.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) != 0) return null;
        if (si.processName != null && !si.processName.isEmpty() && !guestPkg.equals(si.processName)) {
            return null;
        }
        return si;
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

    private static void ensureCreatedOnMain(LocalServiceRecord rec) {
        if (rec.created || rec.destroyed) return;
        Application app = SandboxPackageStore.currentGuestApplication();
        if (app == null) {
            throw new IllegalStateException("No guest Application for service " + rec.info.name);
        }
        try {
            Object at = Class.forName("android.app.ActivityThread")
                    .getMethod("currentActivityThread").invoke(null);
            Object am = ActivityManager.class.getMethod("getService").invoke(null);
            Context baseCtx = createServiceBaseContext(app, at);
            Service svc = (Service) app.getClassLoader()
                    .loadClass(rec.info.name).getDeclaredConstructor().newInstance();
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
            attach.invoke(svc, baseCtx, at, rec.info.name, rec.token, app, am);
            rec.service = svc;
            rec.created = true;
            svc.onCreate();
        } catch (Throwable t) {
            rec.destroyed = true;
            synchronized (SandboxServices.class) {
                if (sServices.get(rec.info.name) == rec) sServices.remove(rec.info.name);
                sTokens.remove(rec.token);
            }
            Log.e(TAG, "Failed creating local service " + rec.info.name, t);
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
