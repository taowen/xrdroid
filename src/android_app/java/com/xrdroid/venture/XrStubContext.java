// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.os.Handler;
import java.util.concurrent.Executor;
import android.content.pm.ApplicationInfo;
import android.content.pm.ProviderInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.database.DatabaseErrorHandler;
import android.database.sqlite.SQLiteDatabase;
import android.os.Environment;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileNotFoundException;

/** Guest Context handed to the Android component created by the native
 * Sanbuff target host inside a StubActivity process.
 *
 * The native engine creates the target Activity/Application and attaches this
 * context; this class mirrors the original com.sanbuff.stub.TargetContext
 * overrides (package name, ApplicationInfo, class loader, resources, assets)
 * and adds the private storage roots resolved by XrGuestLayout.  The native
 * seccomp path table maps the same roots, so Java and native file access agree. */
public final class XrStubContext extends ContextWrapper {
    public android.app.Application mApp;
    public ApplicationInfo mAppInfo;
    public ClassLoader mLoader;
    public String mPkg;
    public Resources mRes;
    private XrGuestLayout layout;
    private XrLocalObservers providerObservers;
    private PackageManager guestPackages;
    private android.appwidget.AppWidgetManager guestWidgets;

    @Override public Object getSystemService(String name) {
        if (android.os.Build.VERSION.SDK_INT >= 33 && LOCALE_SERVICE.equals(name) && mApp != null
                && mApp.getBaseContext() != null && !(mApp.getBaseContext() instanceof XrStubContext))
            return mApp.getSystemService(name);
        if (!APPWIDGET_SERVICE.equals(name) || mPkg == null) return super.getSystemService(name);
        synchronized (this) {
            if (guestWidgets == null) {
                android.appwidget.AppWidgetManager manager =
                        (android.appwidget.AppWidgetManager) super.getSystemService(name);
                if (manager == null) return null;
                guestWidgets = XrGuestWidgets.create(this, mPkg, manager);
            }
            return guestWidgets;
        }
    }

    // Called only for the fresh guest ContextImpl, before Application.attach.
    // Keep both framework registries and the host's service objects intact.
    private void prepareApplicationContext(Context base) throws ReflectiveOperationException {
        if (base == getBaseContext() || mAppInfo == null || !mPkg.equals(base.getPackageName()))
            throw new IllegalStateException("Unexpected guest context owner");
        Class<?> impl = Class.forName("android.app.ContextImpl");
        java.lang.reflect.Field packages = impl.getDeclaredField("mPackageManager");
        packages.setAccessible(true);
        PackageManager manager = XrArchivePackages.create(base, mAppInfo, true);
        packages.set(base, manager);
        XrStubRuntime.preparePanelMailbox(getBaseContext());
        Object[] cache = serviceCache(impl, base);
        // Notification channels and alarms use the manager's owning package
        // even when the calling context has the correct op package.
        // Keep the installed owner and never retain a stub Activity in the cache.
        Context host = getBaseContext().getApplicationContext();
        if (host != null && host.getPackageName().equals(getOpPackageName())
                && !mPkg.equals(host.getPackageName())) {
            useInstalledManager(cache, base, host, android.app.NotificationManager.class);
            useInstalledManager(cache, base, host, android.app.AlarmManager.class);
        }
        android.appwidget.AppWidgetManager widgets =
                base.getSystemService(android.appwidget.AppWidgetManager.class);
        if (widgets != null)
            replaceGuestService(cache, widgets, XrGuestWidgets.create(base, mPkg, widgets));
        if (android.os.Build.VERSION.SDK_INT >= 33 && base.getResources() != getBaseContext().getResources()) {
            try { XrGuestLocales.install(base, cache); }
            catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
                android.util.Log.w("XrGame", "Guest locale manager unavailable", e);
            }
        }
    }

    private static Object[] serviceCache(Class<?> impl, Context base) throws ReflectiveOperationException {
        java.lang.reflect.Field services = impl.getDeclaredField("mServiceCache");
        services.setAccessible(true);
        return (Object[]) services.get(base);
    }

    // ActivityThread creates a separate ContextImpl for a Service. Its
    // managers can report the archive package to Android even
    // when the Application already has the installed operation package.
    static void prepareServiceManagers(Context base, Context application, Context host) {
        if (base == null || application == null || base == application) return;
        try {
            Class<?> impl = Class.forName("android.app.ContextImpl");
            if (!impl.isInstance(base) || !impl.isInstance(application)
                    || !base.getPackageName().equals(application.getPackageName())
                    || !host.getOpPackageName().equals(application.getOpPackageName())
                    || application.getOpPackageName().equals(base.getOpPackageName())) return;
            Context installed = host.getApplicationContext();
            if (installed == null || !host.getOpPackageName().equals(installed.getPackageName())) return;
            Object[] cache = serviceCache(impl, base);
            Context network = XrServiceManagers.source(Context.CONNECTIVITY_SERVICE, base, application, installed);
            Context system = XrServiceManagers.source(Context.NOTIFICATION_SERVICE, base, application, installed);
            useInstalledManager(cache, base, network, android.net.ConnectivityManager.class);
            useInstalledManager(cache, base, system, android.app.NotificationManager.class);
            useInstalledManager(cache, base, system, android.app.AlarmManager.class);
        } catch (ReflectiveOperationException | RuntimeException | LinkageError error) {
            android.util.Log.w("XrGame", "Service managers unavailable", error);
        }
    }

    private static <T> void useInstalledManager(Object[] cache, Context base, Context host, Class<T> type) {
        T guest = base.getSystemService(type);
        T installed = host.getSystemService(type);
        if (guest != null && installed != null && guest != installed)
            replaceGuestService(cache, guest, installed);
    }

    static void replaceGuestService(Object[] cache, Object expected, Object replacement) {
        synchronized (cache) {
            for (int i = 0; i < cache.length; ++i) {
                if (cache[i] == expected) {
                    cache[i] = replacement;
                    return;
                }
            }
        }
    }

    @Override public synchronized PackageManager getPackageManager() {
        if (mAppInfo == null || mPkg == null) return super.getPackageManager();
        if (guestPackages == null)
            guestPackages = XrArchivePackages.create(getBaseContext(), mAppInfo, false);
        return guestPackages;
    }

    public XrStubContext(Context base) {
        super(base);
    }

    private ClassLoader priorLoader;
    private ClassLoader bootstrapLoader;
    private boolean loaderCaptured;

    // LoadedApk normally does this before Instrumentation.newApplication.
    // Consult the manifest, not the worker-specific ApplicationInfo copy.
    public void enterApplicationLoader(PackageInfo archive) {
        Thread thread = Thread.currentThread();
        priorLoader = thread.getContextClassLoader();
        loaderCaptured = true;
        ApplicationInfo declared = archive.applicationInfo;
        if (archive.sharedUserId != null || declared == null || mLoader == null
                || !archive.packageName.equals(declared.processName)
                || !archive.packageName.equals(mPkg)) return;
        bootstrapLoader = mLoader;
        thread.setContextClassLoader(bootstrapLoader);
    }

    // Called before native publication, while Framework registration can
    // still be undone. Keep an explicit guest choice only on success.
    private void commitApplication() {
        Thread thread = Thread.currentThread();
        if (bootstrapLoader != null && thread.getContextClassLoader() == bootstrapLoader
                && bootstrapLoader != mLoader)
            thread.setContextClassLoader(mLoader);
        loaderCaptured = false;
        priorLoader = bootstrapLoader = null;
        pendingProviders = null;
        XrProcessProviders.committed(this);
    }

    private void rollbackApplicationLoader() {
        try {
            if (loaderCaptured) Thread.currentThread().setContextClassLoader(priorLoader);
        } finally {
            priorLoader = bootstrapLoader = null;
            loaderCaptured = false;
            XrArchivePackages.bindApplication(null);
        }
    }

    // Activity, receiver and service hosts call this between attach and onCreate.
    private void reserveProviderAuthorities(ProviderInfo[] providers) {
        XrProcessProviders.reserve(this, providers);
    }

    public void installProviders(ProviderInfo[] providers, Intent envelope) throws ReflectiveOperationException {
        XrProcessProviders.install(this, providers, envelope);
    }

    void installObservers(java.util.List<ProviderInfo> providers) {
        if (providerObservers != null) providerObservers.discard();
        providerObservers = XrLocalObservers.install(getBaseContext().getApplicationContext(), providers);
    }

    XrProcessProviders.Framework pendingProviders;

    // Use the original LoadedApk keys. Calling unregisterReceiver on the
    // Application alone would miss registrations made before setOuterContext.
    private void discardApplicationReceivers(Object loaded, Context base, Context app)
            throws ReflectiveOperationException {
        Class<?> type = Class.forName("android.app.LoadedApk");
        java.lang.reflect.Field field = type.getDeclaredField("mReceivers");
        field.setAccessible(true);
        java.util.Map<?, ?> receivers = (java.util.Map<?, ?>) field.get(loaded);
        java.lang.reflect.Method forget = type.getDeclaredMethod("forgetReceiverDispatcher",
                Context.class, BroadcastReceiver.class);
        forget.setAccessible(true);
        java.lang.reflect.Method unregister = Class.forName("android.app.IActivityManager")
                .getMethod("unregisterReceiver", Class.forName("android.content.IIntentReceiver"));
        Object manager = android.app.ActivityManager.class.getMethod("getService").invoke(null);
        int removed = 0;
        for (Context owner : new Context[]{base, app}) {
            Object[] keys;
            synchronized (receivers) {
                Object entries = receivers.get(owner);
                if (!(entries instanceof java.util.Map)) continue;
                keys = ((java.util.Map<?, ?>) entries).keySet().toArray();
            }
            // Never hold the Framework map lock during Binder calls.
            for (Object receiver : keys) {
                try {
                    Object endpoint = forget.invoke(loaded, owner, receiver);
                    unregister.invoke(manager, endpoint);
                    removed++;
                } catch (ReflectiveOperationException | RuntimeException error) {
                    android.util.Log.w("XrGame", "Cannot retire guest receiver", error);
                }
            }
        }
        android.util.Log.i("XrGame", "Failed Application receivers removed=" + removed);
    }

    // Only the first Application owns the process routing policy.
    public void discardActivityManagerRouting() {
        XrActivityManager.discard(mPkg);
        XrStubRuntime.discardPanel();
    }

    // Called by native bootstrap if provider or Application setup fails.
    public void discardProviders() {
        if (providerObservers != null) {
            providerObservers.discard();
            providerObservers = null;
        }
        XrProcessProviders.discard(this);
        if (pendingProviders != null) {
            pendingProviders.rollback();
            pendingProviders = null;
        }
    }

    private XrGuestLayout layout() {
        if (layout == null) {
            String pkg = mPkg;
            if (pkg == null && mAppInfo != null) pkg = mAppInfo.packageName;
            if (pkg == null) pkg = getBaseContext().getPackageName();
            File files = getBaseContext().getFilesDir();
            layout = XrGuestLayout.resolve(getBaseContext(), pkg,
                    new File(new File(files, "xrdroid"), pkg), XrStubRoutes.profile());
        }
        return layout;
    }

    private static File ensure(File dir) {
        if (dir == null) return null;
        if (!dir.isDirectory() && !dir.mkdirs() && !dir.isDirectory())
            throw new IllegalStateException("Cannot create " + dir);
        return dir;
    }

    @Override public Context createPackageContext(String pkg, int flags)
            throws PackageManager.NameNotFoundException {
        if (mPkg != null && mPkg.equals(pkg)) return this;
        return super.createPackageContext(pkg, flags);
    }

    @Override public Context createDeviceProtectedStorageContext() {
        XrStubContext wrapped = new XrStubContext(super.createDeviceProtectedStorageContext());
        copyFields(wrapped);
        return wrapped;
    }

    @Override public Context createConfigurationContext(android.content.res.Configuration override) {
        XrStubContext wrapped = new XrStubContext(super.createConfigurationContext(override));
        copyFields(wrapped);
        return wrapped;
    }

    private void copyFields(XrStubContext target) {
        target.mApp = mApp;
        target.mAppInfo = mAppInfo;
        target.mLoader = mLoader;
        target.mPkg = mPkg;
        target.mRes = mRes;
    }

    @Override public Context getApplicationContext() {
        return mApp != null ? mApp : super.getApplicationContext();
    }
    @Override public ApplicationInfo getApplicationInfo() {
        return mAppInfo != null ? mAppInfo : super.getApplicationInfo();
    }
    @Override public String getPackageName() {
        if (mPkg == null) return super.getPackageName();
        // ToastPresenter snapshots the context package in its constructor,
        // even when Activity.getSystemService returns its own WindowManager.
        for (StackTraceElement frame : Thread.currentThread().getStackTrace()) {
            String type = frame.getClassName();
            if (("android.widget.ToastPresenter".equals(type) || "android.widget.Toast".equals(type))
                    && "<init>".equals(frame.getMethodName())) {
                String owner = XrStubRoutes.hostPackage();
                return owner.isEmpty() ? super.getPackageName() : owner;
            }
        }
        return mPkg;
    }
    @Override public ClassLoader getClassLoader() {
        return mLoader != null ? mLoader : super.getClassLoader();
    }
    @Override public Resources getResources() {
        return mRes != null ? mRes : super.getResources();
    }
    @Override public android.content.res.AssetManager getAssets() {
        return mRes != null ? mRes.getAssets() : super.getAssets();
    }
    // 0x17e238 / 0x2ec4e8: the guest observes virtual device-shaped paths;
    // the seccomp-bpf path rewriter maps them to host private storage.
    // Package code path is the virtual install path; reads of
    // /data/app/<pkg>-1/base.apk resolve to the untouched archive so apps
    // that verify their own APK signature (Momo) see the original signing
    // block instead of a rewritten runtime image.
    @Override public String getPackageCodePath() {
        if (mPkg == null) return super.getPackageCodePath();
        return "/data/app/" + mPkg + "-1/base.apk";
    }
    @Override public String getPackageResourcePath() { return getPackageCodePath(); }

    private String virtualDataDir(boolean device) {
        return (device ? "/data/user_de/0/" : "/data/user/0/") + mPkg;
    }
    private String virtualExternalRoot() {
        return "/storage/emulated/0/Android/data/" + mPkg;
    }
    @Override public File getDataDir() {
        if (mPkg == null) return super.getDataDir();
        return new File(virtualDataDir(isDeviceProtectedStorage()));
    }
    @Override public File getFilesDir() { return ensure(new File(getDataDir(), "files")); }
    @Override public File getCacheDir() { return ensure(new File(getDataDir(), "cache")); }
    @Override public File getCodeCacheDir() { return ensure(new File(getDataDir(), "code_cache")); }
    @Override public File getNoBackupFilesDir() { return ensure(new File(getDataDir(), "no_backup")); }
    @Override public File getDir(String name, int mode) {
        return ensure(new File(getDataDir(), "app_" + name));
    }
    @Override public File getFileStreamPath(String name) { return new File(getFilesDir(), name); }
    @Override public FileInputStream openFileInput(String name) throws FileNotFoundException {
        return new FileInputStream(getFileStreamPath(name));
    }
    @Override public FileOutputStream openFileOutput(String name, int mode)
            throws FileNotFoundException {
        return new FileOutputStream(getFileStreamPath(name),
                (mode & MODE_APPEND) != 0);
    }
    @Override public boolean deleteFile(String name) { return getFileStreamPath(name).delete(); }
    @Override public File getDatabasePath(String name) {
        if (new File(name).isAbsolute()) return new File(name);
        return new File(ensure(new File(getDataDir(), "databases")), name);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory) {
        return openOrCreateDatabase(name, mode, factory, null);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory, DatabaseErrorHandler handler) {
        int flags = SQLiteDatabase.CREATE_IF_NECESSARY;
        if ((mode & MODE_ENABLE_WRITE_AHEAD_LOGGING) != 0)
            flags |= SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING;
        if ((mode & MODE_NO_LOCALIZED_COLLATORS) != 0)
            flags |= SQLiteDatabase.NO_LOCALIZED_COLLATORS;
        return SQLiteDatabase.openDatabase(getDatabasePath(name).getPath(), factory, flags, handler);
    }
    @Override public File getExternalFilesDir(String type) {
        if (mPkg == null) return super.getExternalFilesDir(type);
        File dir = new File(virtualExternalRoot(), "files");
        if (type != null) dir = new File(dir, type);
        return ensure(dir);
    }
    @Override public File[] getExternalFilesDirs(String type) {
        return new File[]{getExternalFilesDir(type)};
    }
    @Override public File getExternalCacheDir() {
        if (mPkg == null) return super.getExternalCacheDir();
        return ensure(new File(virtualExternalRoot(), "cache"));
    }
    @Override public File[] getExternalCacheDirs() { return new File[]{getExternalCacheDir()}; }
    @Override public File getObbDir() {
        if (mPkg == null) return super.getObbDir();
        return ensure(new File("/storage/emulated/0/Android/obb/" + mPkg));
    }
    @Override public File[] getObbDirs() { return new File[]{getObbDir()}; }
    private Context preferenceOwner() {
        Context base = mApp == null ? null : mApp.getBaseContext();
        if (base == null || base instanceof XrStubContext || mPkg == null
                || !mPkg.equals(base.getPackageName())) return null;
        return isDeviceProtectedStorage() && !base.isDeviceProtectedStorage()
                ? base.createDeviceProtectedStorageContext() : base;
    }

    @Override public SharedPreferences getSharedPreferences(String name, int mode) {
        Context owner = preferenceOwner();
        return owner != null ? owner.getSharedPreferences(name, mode)
                : super.getSharedPreferences(getPackageName() + "." + name, mode);
    }
    @Override public boolean deleteSharedPreferences(String name) {
        Context owner = preferenceOwner();
        return owner != null ? owner.deleteSharedPreferences(name)
                : super.deleteSharedPreferences(getPackageName() + "." + name);
    }

    // Original Sanbuff routes target service/broadcast operations to the
    // manifest-declared stub components (StubServiceSvcN / StubReceiverRcvN)
    // because the target package itself is not installed in the system.
    @Override public ComponentName startService(Intent intent) {
        ComponentName routed = XrStubRoutes.startService(getBaseContext(), intent, false);
        if (routed != null) return routed;
        if (XrStubRoutes.isGuestTarget(intent)) return null;
        return super.startService(intent);
    }
    @Override public ComponentName startForegroundService(Intent intent) {
        ComponentName routed = XrStubRoutes.startService(getBaseContext(), intent, true);
        if (routed != null) return routed;
        if (XrStubRoutes.isGuestTarget(intent)) return null;
        return super.startForegroundService(intent);
    }
    @Override public boolean stopService(Intent intent) {
        if (XrStubRoutes.stopService(getBaseContext(), intent)) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return super.stopService(intent);
    }
    @Override public boolean bindService(Intent intent, ServiceConnection connection, int flags) {
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags, null);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return XrServiceConnection.bindDirect(getBaseContext(), connection,
                registration -> super.bindService(intent, registration, flags));
    }
    @Override public boolean bindService(Intent intent, int flags, Executor executor,
            ServiceConnection connection) {
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags,
                executor);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return XrServiceConnection.bindDirect(getBaseContext(), connection,
                registration -> super.bindService(intent, flags, executor, registration));
    }
    @Override public boolean bindService(Intent intent, ServiceConnection connection,
            BindServiceFlags flags) {
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return XrServiceConnection.bindDirect(getBaseContext(), connection,
                registration -> super.bindService(intent, registration, flags));
    }
    @Override public boolean bindService(Intent intent, BindServiceFlags flags, Executor executor,
            ServiceConnection connection) {
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags, executor);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return XrServiceConnection.bindDirect(getBaseContext(), connection,
                registration -> super.bindService(intent, flags, executor, registration));
    }
    @Override public void unbindService(ServiceConnection connection) {
        if (!XrServiceConnection.release(getBaseContext(), connection))
            super.unbindService(connection);
    }

    // ContextWrapper registers on the installed Activity's ContextImpl. Carry
    // the guest owner only to our local manager, without changing the host
    // dispatcher key, the caller's filter or the unregister path.
    static final class PanelFilter extends IntentFilter {
        final XrStubContext owner;
        PanelFilter(IntentFilter source, XrStubContext owner) {
            super(source);
            this.owner = owner;
        }
    }

    private IntentFilter panelFilter(BroadcastReceiver receiver, IntentFilter filter) {
        return receiver != null && filter != null && mPkg != null && XrActivityManager.published()
                ? new PanelFilter(filter, this) : filter;
    }

    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) {
        return super.registerReceiver(receiver, panelFilter(receiver, filter));
    }

    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, int flags) {
        return super.registerReceiver(receiver, panelFilter(receiver, filter), flags);
    }

    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter,
            String permission, Handler handler) {
        return super.registerReceiver(receiver, panelFilter(receiver, filter), permission, handler);
    }

    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter,
            String permission, Handler handler, int flags) {
        return super.registerReceiver(receiver, panelFilter(receiver, filter), permission, handler, flags);
    }

    private java.util.List<Intent> broadcastTargets(Intent source, boolean ordered) {
        // Leave the package intact for the worker. Keep the result callback
        // below so the guest sees this Context instead of the host base.
        if (XrActivityManager.routesPackageBroadcast(source))
            return java.util.Collections.singletonList(source);
        return XrStubRoutes.broadcastTargets(getBaseContext(), source, ordered);
    }

    private void broadcast(Intent source, java.util.function.Consumer<Intent> send) {
        java.util.List<Intent> targets = broadcastTargets(source, false);
        if (targets.isEmpty()) send.accept(source);
        else for (Intent routed : targets) send.accept(routed);
    }

    @Override public void sendBroadcast(Intent intent) {
        broadcast(intent, target -> super.sendBroadcast(target));
    }
    @Override public void sendBroadcast(Intent intent, String permission) {
        broadcast(intent, target -> super.sendBroadcast(target, permission));
    }
    @Override public void sendBroadcast(Intent intent, String permission, Bundle options) {
        broadcast(intent, target -> super.sendBroadcast(target, permission, options));
    }

    private interface OrderedSender {
        void send(Intent target, BroadcastReceiver completion, int code, String data, Bundle extras);
    }

    static native void deliverOrderedResult(Context context, BroadcastReceiver bridge,
            BroadcastReceiver target, Intent source);

    private void ordered(Intent source, BroadcastReceiver result, int code, String data,
            Bundle extras, OrderedSender sender) {
        boolean implicit = source.getComponent() == null && source.getPackage() == null;
        Intent original = implicit || XrStubRoutes.isGuestTarget(source)
                ? XrStubRoutes.snapshotIntent(source) : source;
        java.util.List<Intent> targets = broadcastTargets(original, true);
        if (targets.isEmpty()) {
            sender.send(source, result, code, data, extras);
            return;
        }
        // Android owns each delivery, including async completion. Only after
        // its result callback may another private receiver see the new state.
        class Chain extends BroadcastReceiver {
            int next = 1;
            @Override public void onReceive(Context context, Intent ignored) {
                Bundle updated = getResultExtras(false);
                if (updated != null) updated.setClassLoader(getClassLoader());
                boolean aborted = XrStubRoutes.restoreAbort(targets.get(next - 1), this);
                if (next < targets.size() && !aborted && !getAbortBroadcast()) {
                    sender.send(targets.get(next++), this, getResultCode(), getResultData(), updated);
                } else if (result != null) {
                    deliverOrderedResult(XrStubContext.this, this, result, original);
                }
            }
        }
        sender.send(targets.get(0), new Chain(), code, data, extras);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission) {
        ordered(intent, null, 0, null, null, (target, done, c, d, b) -> {
            if (done == null) super.sendOrderedBroadcast(target, permission);
            else super.sendOrderedBroadcast(target, permission, done, null, c, d, b);
        });
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, Bundle options) {
        ordered(intent, null, 0, null, null, (target, done, c, d, b) -> {
            if (done == null) super.sendOrderedBroadcast(target, permission, options);
            else super.sendOrderedBroadcast(target, permission, options, done, null, c, d, b);
        });
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, Bundle options,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        ordered(intent, result, code, data, extras, (target, done, c, d, b) ->
                super.sendOrderedBroadcast(target, permission, options, done, handler, c, d, b));
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, String appOp,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        ordered(intent, result, code, data, extras, (target, done, c, d, b) ->
                super.sendOrderedBroadcast(target, permission, appOp, done, handler, c, d, b));
    }
    @Override public void sendOrderedBroadcast(Intent intent, int code, String permission,
            String appOp, BroadcastReceiver result, Handler handler, String data, Bundle extras,
            Bundle options) {
        ordered(intent, result, code, data, extras, (target, done, c, d, b) ->
                super.sendOrderedBroadcast(target, c, permission, appOp, done, handler, d, b, options));
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        ordered(intent, result, code, data, extras, (target, done, c, d, b) ->
                super.sendOrderedBroadcast(target, permission, done, handler, c, d, b));
    }
}
