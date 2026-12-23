// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.fixture;

import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ReceiverCallNotAllowedException;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.Looper;
import android.util.Log;

public final class Bootstrap extends Application {
    public Bootstrap() {
        if (!"pending".equals(System.getProperty("com.xrdroid.fixture.probeAttachAlias"))) return;
        String key = "com.xrdroid.fixture.constructorAlias";
        try {
            Application host = (Application) Class.forName("android.app.ActivityThread")
                    .getDeclaredMethod("currentApplication").invoke(null);
            try (android.content.ContentProviderClient client = host.getContentResolver()
                    .acquireUnstableContentProviderClient("com.xrdroid.fixture.alias")) {
                System.setProperty(key, client == null ? "reserved" : "foreign");
            }
        } catch (ReflectiveOperationException | RuntimeException error) {
            System.setProperty(key, error.toString());
        }
        if (Boolean.getBoolean("com.xrdroid.fixture.failConstructor")) {
            System.setProperty("com.xrdroid.fixture.resumed", "throwing-constructor");
            throw new IllegalStateException("fixture constructor failure");
        }
    }

    static String initialProcess;
    private static java.io.File blockedPool;
    private static java.io.File pendingLease;
    static Application networkHost;
    static android.net.ConnectivityManager hostManager;

    // Capture the installed Application in this process before the first
    // guest service is scheduled. The runner lives in a different process.
    private void captureHostNetwork() {
        if (!"com.xrdroid.fixturehost".equals(getOpPackageName())
                || checkSelfPermission(android.Manifest.permission.ACCESS_NETWORK_STATE)
                != android.content.pm.PackageManager.PERMISSION_GRANTED) return;
        try {
            Class<?> type = Class.forName("android.app.ActivityThread");
            Object thread = type.getMethod("currentActivityThread").invoke(null);
            java.lang.reflect.Field apps = type.getDeclaredField("mAllApplications");
            apps.setAccessible(true);
            for (Object candidate : (java.util.List<?>) apps.get(thread)) {
                Application other = (Application) candidate;
                if (other != this && "com.xrdroid.fixturehost".equals(other.getPackageName())) {
                    networkHost = other;
                    hostManager = other.getSystemService(android.net.ConnectivityManager.class);
                    return;
                }
            }
            throw new AssertionError("missing installed Application");
        } catch (ReflectiveOperationException error) {
            throw new AssertionError(error);
        }
    }

    private void interruptRegistration() {
        java.io.File data = new java.io.File(getApplicationInfo().sourceDir).getParentFile();
        while (data != null && !"com.xrdroid.fixturehost".equals(data.getName()))
            data = data.getParentFile();
        if (data == null) return;
        java.io.File dir = new java.io.File(data, "no_backup");
        if (!new java.io.File(dir, "retry-registration").isFile()) return;
        java.io.File pool = new java.io.File(dir, "pool.ipc");
        if (!pool.isFile() || !pool.setReadOnly()) throw new AssertionError("cannot block fixture pool");
        blockedPool = pool;
    }

    static boolean restorePool(String lease, long expected) {
        java.io.File pool = blockedPool;
        if (pool == null) return false;
        blockedPool = null;
        if (!pool.setWritable(true, true)) throw new AssertionError("cannot restore fixture pool");
        java.io.File dir = pool.getParentFile();
        pendingLease = new java.io.File(dir, lease);
        if (pendingLease.length() != expected)
            throw new AssertionError("first publication unexpectedly succeeded");
        if (!new java.io.File(dir, "retry-registration").delete()) throw new AssertionError("retry marker");
        return true;
    }

    static void checkRegistration(int rows) {
        if (pendingLease == null) return;
        try (java.io.RandomAccessFile input = new java.io.RandomAccessFile(pendingLease, "r")) {
            input.seek(256);
            if (Integer.reverseBytes(input.readInt()) != 0x52454731
                    || Integer.reverseBytes(input.readInt()) != rows
                    || input.length() != 264 + rows * 2560)
                throw new AssertionError("incomplete receiver publication");
        } catch (java.io.IOException error) {
            throw new AssertionError("missing registration before callback", error);
        }
        pendingLease = null;
    }

    private static Bootstrap instance;
    private static String lookup;
    private static boolean managerCalled, fallbackCalled;

    // Scope the failure to the synchronous scheduling of the second hop.
    static void finishWithLookup(String mode, android.content.BroadcastReceiver.PendingResult pending) {
        managerCalled = fallbackCalled = false;
        lookup = mode;
        try {
            pending.finish();
        } finally {
            lookup = null;
        }
    }

    @Override public android.content.pm.PackageManager getPackageManager() {
        if (lookup == null) return super.getPackageManager();
        managerCalled = true;
        if ("nullManager".equals(lookup)) return null;
        throw new IllegalStateException("fixture manager unavailable");
    }

    @Override public android.content.pm.ApplicationInfo getApplicationInfo() {
        android.content.pm.ApplicationInfo live = super.getApplicationInfo();
        if (lookup == null || !managerCalled) return live;
        fallbackCalled = true;
        Log.i("XrServiceProbe", "receiver fallback " + lookup);
        if ("bothMissing".equals(lookup)) return null;
        android.content.pm.ApplicationInfo copy = new android.content.pm.ApplicationInfo(live);
        copy.descriptionRes = 12345;
        if ("foreignInfo".equals(lookup)) copy.uid++;
        return copy;
    }

    static boolean checkedLookup() { return managerCalled && fallbackCalled; }

    private static final class GuestLoader extends ClassLoader {
        GuestLoader(ClassLoader parent) { super(parent); }
    }
    private static String sequence = "";

    private static boolean mainLoaderValid = true;

    private static void verifyLoader(Context context, String stage) {
        if (!"com.xrdroid.fixture".equals(context.getApplicationInfo().processName)) return;
        ClassLoader loader = Thread.currentThread().getContextClassLoader();
        boolean valid = false;
        try {
            valid = loader != null && loader.loadClass(Bootstrap.class.getName()) == Bootstrap.class;
        } catch (ClassNotFoundException ignored) {}
        Log.i("XrServiceProbe", "thread-loader " + stage + " resolvesGuest=" + valid);
        mainLoaderValid &= valid;
    }

    static Context base;
    static boolean receiverAttachNested;
    @Override protected void attachBaseContext(Context base) {
        Bootstrap.base = base;
        for (StackTraceElement frame : Thread.currentThread().getStackTrace()) {
            if (frame.getClassName().equals("com.sanbuff.stub.StubReceiverBase")
                    && frame.getMethodName().equals("onReceive")) {
                receiverAttachNested = true;
                Log.e("XrServiceProbe", "Application attached inside stub onReceive");
            }
        }
        super.attachBaseContext(base);
        String probe = "com.xrdroid.fixture.probeAttachAlias";
        if ("pending".equals(System.getProperty(probe))) {
            probeLocalStartup(base);
            try (android.content.ContentProviderClient client = base.getContentResolver()
                    .acquireUnstableContentProviderClient("com.xrdroid.fixture.alias")) {
                System.setProperty(probe, client == null ? "reserved" : "foreign");
            } catch (SecurityException error) {
                Log.e("XrServiceProbe", "attach alias reached another UID", error);
                System.setProperty(probe, "denied");
            }
        }
        verifyLoader(base, "attach");
        instance = this;
        sequence += "attach/";
        if (Boolean.getBoolean("com.xrdroid.fixture.failCreate")) {
            registerReceiver(new BroadcastReceiver() {
                @Override public void onReceive(Context owner, Intent message) {
                    getResultExtras(true).putBoolean("attachedGuest", true);
                }
            }, new IntentFilter("com.xrdroid.fixture.ROLLBACK"), Context.RECEIVER_NOT_EXPORTED);
        }
    }

    private static void probeLocalStartup(Context base) {
        String key = "com.xrdroid.fixture.localStartup";
        String name = "com.xrdroid.fixture.primary";
        try (android.content.ContentProviderClient client = base.getContentResolver()
                .acquireUnstableContentProviderClient(name)) {
            if (client != null) throw new AssertionError("provider existed before attach");
        }
        Thread query = new Thread(() -> {
            try (android.content.ContentProviderClient client = base.getContentResolver()
                    .acquireUnstableContentProviderClient(name)) {
                System.setProperty(key, client == null ? "miss" : "premature");
            } catch (RuntimeException error) {
                System.setProperty(key, error.toString());
            }
        }, "fixture-provider");
        query.start();
        // Like an initializer joining its background work, attach cannot
        // finish until the query returns. Bound the test in case of a cycle.
        try { query.join(350); }
        catch (InterruptedException error) { throw new AssertionError(error); }
        if (query.isAlive()) throw new AssertionError("provider lookup waited on its own attach");
    }

    // Simulate a Framework cache replacement while startup callbacks run.
    @SuppressWarnings("unchecked")
    private void replacePackageEntry() {
        try {
            Class<?> type = Class.forName("android.app.ActivityThread");
            Object thread = type.getMethod("currentActivityThread").invoke(null);
            java.lang.reflect.Field lock = type.getDeclaredField("mResourcesManager");
            java.lang.reflect.Field field = type.getDeclaredField("mPackages");
            lock.setAccessible(true);
            field.setAccessible(true);
            synchronized (lock.get(thread)) {
                java.util.Map<String, Object> packages = (java.util.Map<String, Object>) field.get(thread);
                Object host = packages.get("com.xrdroid.fixturehost");
                if (host == null || packages.get(getPackageName()) == null)
                    throw new AssertionError("missing package entry");
                packages.put(getPackageName(), host);
            }
        } catch (ReflectiveOperationException failure) {
            throw new AssertionError(failure);
        }
    }

    static boolean dispatchingFirst;

    // A pre-existing callback may dispatch a message itself and return true.
    // Only wrap FirstMail so other deliveries also exercise normal fallthrough.
    private static void wrapFirstReceiver() {
        try {
            Class<?> type = Class.forName("android.app.ActivityThread");
            Object thread = type.getMethod("currentActivityThread").invoke(null);
            java.lang.reflect.Field h = type.getDeclaredField("mH");
            h.setAccessible(true);
            android.os.Handler handler = (android.os.Handler) h.get(thread);
            java.lang.reflect.Field info = Class.forName("android.app.ActivityThread$ReceiverData")
                    .getDeclaredField("info");
            info.setAccessible(true);
            java.lang.reflect.Field field = android.os.Handler.class.getDeclaredField("mCallback");
            field.setAccessible(true);
            android.os.Handler.Callback prior = (android.os.Handler.Callback) field.get(handler);
            field.set(handler, (android.os.Handler.Callback) message -> {
                if (prior != null && prior.handleMessage(message)) return true;
                if (!info.getDeclaringClass().isInstance(message.obj)) return false;
                try {
                    android.content.pm.ActivityInfo target = (android.content.pm.ActivityInfo) info.get(message.obj);
                    if (!Probe.FirstMail.class.getName().equals(target.name)) return false;
                } catch (IllegalAccessException error) {
                    throw new AssertionError(error);
                }
                dispatchingFirst = true;
                try {
                    handler.handleMessage(message);
                    return true;
                } finally {
                    dispatchingFirst = false;
                }
            });
        } catch (ReflectiveOperationException error) {
            throw new AssertionError(error);
        }
    }

    private void verifyPackagePaths() {
        android.content.pm.ApplicationInfo live = getApplicationInfo();
        try {
            android.content.pm.PackageManager pm = getPackageManager();
            android.content.pm.PackageInfo pkg = pm.getPackageInfo(getPackageName(),
                    android.content.pm.PackageManager.GET_SERVICES);
            android.content.pm.ServiceInfo probe = null;
            for (android.content.pm.ServiceInfo service : pkg.services)
                if (Probe.class.getName().equals(service.name)) probe = service;
            if (probe == null || !getPackageName().equals(pkg.applicationInfo.processName)
                    || !(getPackageName() + ":worker").equals(probe.processName))
                throw new AssertionError("PackageManager changed manifest process names");
            for (android.content.pm.ApplicationInfo info : new android.content.pm.ApplicationInfo[]{
                    pkg.applicationInfo, pm.getApplicationInfo(getPackageName(), 0),
                    probe.applicationInfo}) {
                if (info.uid != live.uid || !live.dataDir.equals(info.dataDir)
                        || !live.deviceProtectedDataDir.equals(info.deviceProtectedDataDir)
                        || !live.sourceDir.equals(info.sourceDir)
                        || !java.util.Objects.equals(live.nativeLibraryDir, info.nativeLibraryDir))
                    throw new AssertionError("PackageManager storage mismatch " + info.uid + "/" + info.dataDir
                            + " expected " + live.uid + "/" + live.dataDir);
            }
            Log.i("XrServiceProbe", "package paths verified " + live.processName);
        } catch (android.content.pm.PackageManager.NameNotFoundException missing) {
            throw new AssertionError(missing);
        }
    }

    @Override public void onCreate() {
        initialProcess = android.app.Application.getProcessName();
        Log.i("XrServiceProbe", "Application process=" + initialProcess);
        super.onCreate();
        verifyLoader(this, "create");
        verifyPackagePaths();
        captureHostNetwork();
        if ("com.xrdroid.fixture:worker".equals(getApplicationInfo().processName)) wrapFirstReceiver();
        sequence += "app";
        BroadcastReceiver probe = new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent intent) {}
        };
        try {
            registerReceiver(probe, new IntentFilter(Intent.ACTION_TIME_TICK));
            unregisterReceiver(probe);
            Log.i("XrServiceProbe", "application registration allowed");
        } catch (ReceiverCallNotAllowedException restricted) {
            Log.e("XrServiceProbe", "application registration restricted", restricted);
            sequence += "/restricted";
        }
        if (Boolean.getBoolean("com.xrdroid.fixture.replaceLoader"))
            Thread.currentThread().setContextClassLoader(new GuestLoader(getClassLoader()));
        if (Boolean.getBoolean("com.xrdroid.fixture.failCreate")) {
            // Leave a live registration behind when Application.onCreate fails.
            registerReceiver(new BroadcastReceiver() {
                @Override public void onReceive(Context owner, Intent message) {
                    getResultExtras(true).putBoolean("failedGuest", true);
                }
            }, new IntentFilter("com.xrdroid.fixture.ROLLBACK"), Context.RECEIVER_NOT_EXPORTED);
            try {
                getPackageManager().getPackageInfo(getPackageName(), 0);
            } catch (android.content.pm.PackageManager.NameNotFoundException missing) {
                throw new IllegalStateException("missing package before rollback", missing);
            }
            if (Boolean.getBoolean("com.xrdroid.fixture.displaced")) {
                replacePackageEntry();
                System.setProperty("com.xrdroid.fixture.resumed", "displaced");
                return;
            }
            System.setProperty("com.xrdroid.fixture.resumed",
                    owns(this) ? "throwing-onCreate" : "bad-owner");
            throw new IllegalStateException("fixture onCreate failure");
        }
        if ("com.xrdroid.fixture:worker".equals(getApplicationInfo().processName))
            ProviderFailure.check(this);
        Log.i("XrServiceProbe", "bootstrap " + getApplicationInfo().processName + " " + sequence);
        interruptRegistration();
    }

    static boolean startedWithoutProviders(Context app) {
        return app == instance && mainLoaderValid && sequence.equals("attach/app");
    }

    static boolean owns(Context app) {
        if (app != null) verifyLoader(app, "component");
        if (!mainLoaderValid || app == null || app != instance || app.getClassLoader() != Bootstrap.class.getClassLoader())
            return false;
        String process = app.getApplicationInfo().processName;
        if ("com.xrdroid.fixture:worker".equals(process)) return sequence.equals("attach/First/Last/app");
        return "com.xrdroid.fixture".equals(process) && sequence.equals("attach/Primary/app");
    }

    public static final class First extends WorkerMarker {}
    public static final class Last extends WorkerMarker {}
    public abstract static class WorkerMarker extends Marker {
        @Override public android.os.Bundle call(String method, String arg, android.os.Bundle extras) {
            if (!"owner".equals(method)) return null;
            android.os.Bundle result = new android.os.Bundle();
            if (getContext() == instance && "attach/First/Last/app".equals(sequence))
                result.putInt("pid", android.os.Process.myPid());
            return result;
        }
    }
    public static final class Primary extends Marker {
        @Override public android.os.Bundle call(String method, String arg, android.os.Bundle extras) {
            if ("change".equals(method)) {
                Uri root = Uri.parse("content://com.xrdroid.fixture.primary/watch/" + android.os.Process.myPid());
                getContext().getContentResolver().notifyChange(java.util.Arrays.asList(
                        root.buildUpon().appendPath("b").build(), root.buildUpon().appendPath("a").build()),
                        null, android.content.ContentResolver.NOTIFY_UPDATE);
                return android.os.Bundle.EMPTY;
            }
            if (!"owner".equals(method)) return null;
            android.os.Bundle reply = new android.os.Bundle();
            reply.putInt("pid", android.os.Process.myPid());
            reply.putString("process", getContext().getApplicationInfo().processName);
            ProviderFailure.request(reply);
            // Binder threads need not inherit the guest main thread's loader.
            reply.putBoolean("application", getContext() == instance
                    && getContext().getClassLoader() == getClass().getClassLoader()
                    && "attach/Primary/app".equals(sequence));
            return reply;
        }
    }
    public static final class Disabled extends Marker {}

    public abstract static class Marker extends ContentProvider {
        @Override public boolean onCreate() {
            Context context = getContext();
            if (context != null) verifyLoader(context, "provider");
            boolean valid = context != null && context == instance && context.getApplicationContext() == instance
                    && context.getClassLoader() == getClass().getClassLoader()
                    && Looper.myLooper() == Looper.getMainLooper();
            sequence += (valid ? getClass().getSimpleName() : "wrong-owner") + "/";
            return true;
        }

        @Override public Cursor query(Uri uri, String[] projection, String selection, String[] args,
                                      String sortOrder) { return null; }
        @Override public String getType(Uri uri) { return null; }
        @Override public Uri insert(Uri uri, ContentValues values) { return null; }
        @Override public int delete(Uri uri, String selection, String[] args) { return 0; }
        @Override public int update(Uri uri, ContentValues values, String selection, String[] args) { return 0; }
    }
}
