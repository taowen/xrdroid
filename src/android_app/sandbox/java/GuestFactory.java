// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.app.AppComponentFactory;
import android.app.Application;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.content.pm.ApplicationInfo;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.database.Cursor;
import android.net.Uri;
import android.content.res.Resources;
import android.content.res.loader.ResourcesLoader;
import android.content.res.loader.ResourcesProvider;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import dalvik.system.PathClassLoader;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipFile;

// The system still owns the component and dispatches lifecycle callbacks.
// Only the private stub can instantiate an activity from an imported APK.
public final class GuestFactory extends AppComponentFactory {
    private static native void reportArchive();
    private static native void registerExpansion(String marker, String source);
    private static native void registerSaveDirectory(String host, String guest);
    private static synchronized native void mountArchive(String host, String guest, int[] readers,
                                                        boolean nativeActivity);
    private static boolean mounted;

    static synchronized void mountFiles(Context context, File apk, ParcelFileDescriptor[] view) {
        if (mounted) return;
        boolean nativeActivity = context instanceof StubActivity;
        if (nativeActivity) {
            registerSaveDirectory(context.getApplicationContext().getFilesDir().getAbsolutePath(),
                    context.getFilesDir().getAbsolutePath());
        } else {
            // Custom Applications keep their Android Context. Give native
            // code opening its files directory the same directory descriptor
            // as Platform saves, without wrapping or replacing the Application.
            File data = new File(context.getApplicationInfo().dataDir);
            File host = new File(data, "files");
            try {
                File saves = XrGuestLayout.saveDirectory(data, apk.getParentFile().getParentFile().getName());
                registerSaveDirectory(host.getAbsolutePath(), saves.getAbsolutePath());
            } catch (IOException e) {
                throw new IllegalStateException("Cannot prepare DEX save directory", e);
            }
        }
        File index = new File(apk.getParentFile(), "expansions");
        if (index.isFile()) {
            try {
                File obb = context.getObbDir();
                if (obb == null) throw new IOException("Missing OBB directory");
                for (String path : Files.readAllLines(index.toPath())) {
                    File source = new File(path);
                    if (!source.isAbsolute() || !source.getName().endsWith(".obb"))
                        throw new IOException("Invalid OBB path");
                    registerExpansion(new File(obb, source.getName()).getPath(), path);
                }
            } catch (IOException e) {
                throw new IllegalStateException("Cannot prepare OBB view", e);
            }
        }
        int[] readers = new int[view == null ? 0 : view.length];
        for (int i = 0; i < readers.length; ++i) readers[i] = view[i].getFd();
        mountArchive(context.getPackageCodePath(), apk.getPath(), readers, nativeActivity);
        mounted = true;
    }
    private static final class JavaGuest extends PathClassLoader {
        final File apk;
        ParcelFileDescriptor[] assetView;
        final String activity;
        final String application;
        final AppComponentFactory factory;
        GuestReceiver.Routes receivers;
        GuestService.Routes services;
        final GuestService.Connections connections = new GuestService.Connections();
        GuestActivity.Routes activities;
        Application defaultApp;
        final ResourcesLoader resources = new ResourcesLoader();
        Resources appResources;
        String entryLibrary = "main";
        int theme;

        private static final class ExcludedLibrary extends UnsatisfiedLinkError {
            ExcludedLibrary(String name) {
                super(System.mapLibraryName(name));
            }
        }

        JavaGuest(String host, File apk, String libraries, ClassLoader parent, String activity)
                throws IOException, ReflectiveOperationException {
            // ART binds each JNI library to one loader. PlatformInit and Unity
            // both load the XR libraries, so they must share that loader.
            super(host + File.pathSeparator + apk.getPath(), libraries, parent);
            this.apk = apk;
            this.activity = activity;
            List<String> components = Files.readAllLines(apk.toPath().resolveSibling("components"));
            if (components.size() != 2) throw new IOException("Invalid component list");
            application = components.get(0);
            if (!Application.class.getName().equals(application))
                component(application, Application.class);
            String name = components.get(1);
            factory = AppComponentFactory.class.getName().equals(name) ? new AppComponentFactory()
                    : component(name, AppComponentFactory.class).getConstructor().newInstance();
        }

        private <T> Class<? extends T> component(String name, Class<T> base)
                throws ClassNotFoundException, InstantiationException {
            Class<?> type = loadClass(name);
            if (type.getClassLoader() != this || nameIsHost(name) || !base.isAssignableFrom(type))
                throw new InstantiationException("Invalid guest component " + name);
            return type.asSubclass(base);
        }

        @Override public String findLibrary(String name) {
            String actual = "guest_entry".equals(name) ? entryLibrary : name;
            if (GuestArchive.excludedLibrary(actual)) {
                Log.w("XRdroid", "Rejected guest library " + actual);
                throw new ExcludedLibrary(actual);
            }
            return super.findLibrary(actual);
        }
    }

    @Override public ClassLoader instantiateClassLoader(ClassLoader parent, ApplicationInfo info) {
        if (!(info.packageName + ":stub1").equals(Application.getProcessName())) return parent;
        File dir = GameStore.active(new File(info.dataDir, "files"));
        File entry = new File(dir, "activity");
        String libraries = info.nativeLibraryDir + File.pathSeparator + dir;
        if (!entry.isFile()) {
            File library = new File(dir, "entry.so");
            if (!library.isFile()) return parent;
            // NativeActivity resolves entry.so via its activity loader. Load the
            // startup providers in that same linker namespace so dlopen sees
            // the initialized platform and XR libraries. No guest DEX needed.
            return new PathClassLoader(info.sourceDir, libraries, parent.getParent()) {
                @Override public String findLibrary(String name) {
                    if (GuestArchive.excludedLibrary(name)) return null;
                    if ("guest_entry".equals(name)) return library.getPath();
                    return super.findLibrary(name);
                }
            };
        }
        StubActivity.ensureFiltered();
        try {
            String name = new String(Files.readAllBytes(entry.toPath()), StandardCharsets.UTF_8);
            return new JavaGuest(info.sourceDir, new File(dir, "base.apk"), libraries, parent.getParent(), name);
        } catch (IOException | ReflectiveOperationException e) {
            throw new IllegalStateException("Cannot open guest entry", e);
        }
    }

    @Override public Application instantiateApplication(ClassLoader loader, String name)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (!(loader instanceof JavaGuest)) return super.instantiateApplication(loader, name);
        JavaGuest guest = (JavaGuest) loader;
        String application = guest.application;
        if (Application.class.getName().equals(application)
                && (guest.factory.getClass() == AppComponentFactory.class
                || "androidx.core.app.CoreComponentFactory".equals(guest.factory.getClass().getName())))
            application = GuestApplication.class.getName();
        Application app = guest.factory.instantiateApplication(guest, application);
        if (app.getClass().getName().equals(GuestApplication.class.getName())
                && app.getClass().getClassLoader() == guest) guest.defaultApp = app;
        Log.i("XRdroid", "Guest application " + app.getClass().getName()
                + " via " + guest.factory.getClass().getName());
        app.registerActivityLifecycleCallbacks(new GuestLifecycle(guest));
        return app;
    }

    @Override public ContentProvider instantiateProvider(ClassLoader loader, String name)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (!Startup.class.getName().equals(name)) return super.instantiateProvider(loader, name);
        Startup startup = new Startup();
        if (loader instanceof JavaGuest) startup.guest = (JavaGuest) loader;
        return startup;
    }

    @Override public Service instantiateService(ClassLoader loader, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (!(loader instanceof JavaGuest) || !GuestService.isStub(name))
            return super.instantiateService(loader, name, intent);
        JavaGuest guest = (JavaGuest) loader;
        String target = guest.services != null ? guest.services.target(name) : null;
        if (target == null && guest.defaultApp != null) {
            // Service creation can precede delivery of the first start intent.
            // Query only our own application, never a target from intent extras.
            try {
                target = (String) guest.defaultApp.getClass()
                        .getMethod("serviceTarget", String.class).invoke(guest.defaultApp, name);
            } catch (ReflectiveOperationException e) {
                throw new IllegalStateException("Cannot resolve guest service", e);
            }
        }
        if (target != null) {
            guest.component(target, Service.class);
            return guest.factory.instantiateService(guest, target, intent);
        }
        return super.instantiateService(loader, name, intent);
    }

    @Override public BroadcastReceiver instantiateReceiver(ClassLoader loader, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (!GuestReceiver.class.getName().equals(name)) return super.instantiateReceiver(loader, name, intent);
        if (!(loader instanceof JavaGuest) || intent == null) return new GuestReceiver();
        JavaGuest guest = (JavaGuest) loader;
        intent.setExtrasClassLoader(guest);
        String target = guest.receivers == null ? null : guest.receivers.restore(intent);
        if (target == null) return new GuestReceiver();
        guest.component(target, BroadcastReceiver.class);
        return guest.factory.instantiateReceiver(guest, target, intent);
    }

    @Override public Activity instantiateActivity(ClassLoader loader, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (!(loader instanceof JavaGuest)) return super.instantiateActivity(loader, name, intent);
        JavaGuest guest = (JavaGuest) loader;
        String target;
        if (StubActivity.class.getName().equals(name)) {
            target = guest.activity;
        } else if (GuestActivity.isStub(name)) {
            target = guest.activities == null ? null : guest.activities.target(name);
            if (target == null) return super.instantiateActivity(loader, name, intent);
        } else {
            return super.instantiateActivity(loader, name, intent);
        }
        guest.component(target, Activity.class);
        Log.i("XRdroid", "Starting DEX activity " + target);
        try {
            return guest.factory.instantiateActivity(guest, target, intent);
        } catch (JavaGuest.ExcludedLibrary e) {
            Log.e("XRdroid", "Guest startup requires excluded library " + e.getMessage(), e);
            return new DependencyError(e.getMessage());
        }
    }

    // Keep the failure visible even if an Activity initializer unconditionally
    // loads a disabled dependency. Never swallow unrelated linker errors.
    private static final class DependencyError extends Activity {
        private final String library;
        DependencyError(String library) { this.library = library; }

        @Override protected void onCreate(Bundle state) {
            super.onCreate(state);
            android.widget.TextView message = new android.widget.TextView(this);
            message.setGravity(android.view.Gravity.CENTER);
            message.setTextSize(22);
            message.setPadding(48, 48, 48, 48);
            message.setText("XRdroid\n\n此 APK 启动时必须加载 " + library
                    + "，沙盒已禁用该库。\n请使用不依赖 Frida 的原版 APK。\n\n点击退出");
            message.setOnClickListener(new android.view.View.OnClickListener() {
                @Override public void onClick(android.view.View view) { finish(); }
            });
            setContentView(message);
            Log.i("XRdroid", "Dependency error displayed for " + library);
        }
    }

    private static boolean nameIsHost(String name) {
        return name.startsWith("com.xrdroid.sandbox.") || name.startsWith("org.venture_emu.");
    }

    // Android attaches the application before installing providers, then
    // calls Application.onCreate. Keep the host's XR provider first.
    public static final class Startup extends ContentProvider {
        private JavaGuest guest;
        @Override public boolean onCreate() {
            if (guest == null) return true;
            Context app = getContext();
            try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(guest.apk, ParcelFileDescriptor.MODE_READ_ONLY)) {
                guest.resources.addProvider(ResourcesProvider.loadFromApk(fd));
                addExpansionAssets(app);
                guest.appResources = app.getResources();
                guest.appResources.addLoaders(guest.resources);
                if (new File(guest.apk.getParentFile(), "expansions").isFile()) {
                    try (java.io.InputStream ignored = app.getAssets().open("aa/settings.json")) {
                        Log.i("XRdroid", "Unity Addressables settings readable via AssetManager");
                    } catch (IOException e) {
                        Log.i("XRdroid", "No Unity Addressables settings in AssetManager");
                    }
                }
                PackageInfo info = app.getPackageManager().getPackageArchiveInfo(
                        guest.apk.getPath(), PackageManager.GET_ACTIVITIES | PackageManager.GET_PROVIDERS
                                | PackageManager.GET_RECEIVERS | PackageManager.GET_SERVICES
                                | PackageManager.GET_META_DATA);
                if (info == null || info.activities == null) throw new IOException("Missing guest activities");
                for (ActivityInfo entry : info.activities) {
                    if (guest.activity.equals(entry.name)) {
                        if (entry.metaData != null) {
                            String lib = entry.metaData.getString("android.app.lib_name", "main");
                            if (!lib.matches("[A-Za-z0-9_+.~-]+")) throw new IOException("Invalid entry library");
                            guest.entryLibrary = lib;
                        }
                        guest.theme = entry.getThemeResource();
                        guest.receivers = new GuestReceiver.Routes(info, app.getPackageName());
                        guest.services = new GuestService.Routes(info, app.getPackageName());
                        guest.activities = new GuestActivity.Routes(info, app.getPackageName(), guest.activity);
                        // Expose guest version/meta-data while preserving host UID/paths.
                        GuestPackageCompat.install(app, guest.apk, info);
                        // The first game provider can already open the APK or OBB.
                        // Finish parsing the real manifest before publishing the view.
                        mountFiles(app, guest.apk, guest.assetView);
                        initializeProviders(app, info);
                        return true;
                    }
                }
                throw new IOException("Missing guest entry");
            } catch (IOException | ReflectiveOperationException e) {
                throw new IllegalStateException("Cannot initialize guest", e);
            }
        }

        // Only mount expansion ZIPs selected by this build's installation
        // plan. Other games share the same Android OBB directory.
        private void addExpansionAssets(Context app) throws IOException {
            File index = new File(guest.apk.getParentFile(), "expansions");
            if (!index.isFile()) return;
            List<File> archives = new ArrayList<>();
            boolean hasSettings = false;
            for (String path : Files.readAllLines(index.toPath())) {
                File file = new File(path);
                String name = file.getName();
                if (!file.isAbsolute() || !name.endsWith(".obb")) throw new IOException("Invalid expansion path");
                try (ZipFile zip = new ZipFile(file)) {
                    boolean settings = zip.getEntry("assets/aa/settings.json") != null;
                    Log.i("XRdroid", "OBB ZIP " + name + " entries=" + zip.size() + " settings=" + settings);
                    if (!settings) {
                        java.util.Enumeration<? extends java.util.zip.ZipEntry> entries = zip.entries();
                        boolean assets = false;
                        while (entries.hasMoreElements() && !assets)
                            assets = entries.nextElement().getName().startsWith("assets/");
                        if (!assets) continue;
                    }
                    archives.add(file);
                    hasSettings |= settings;
                    try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY)) {
                        guest.resources.addProvider(ResourcesProvider.loadFromApk(fd));
                    }
                } catch (IOException e) {
                    Log.w("XRdroid", "Cannot mount expansion as an asset ZIP " + name, e);
                }
            }
            if (hasSettings) {
                try {
                    guest.assetView = AssetZip.open(app, guest.apk, archives);
                } catch (IOException | RuntimeException e) {
                    Log.w("XRdroid", "Unity asset view unavailable, retaining base APK", e);
                }
            }
        }

        // Local part of XrProcessProviders (923a288e). Keep providers in
        // this process only. No system authority or Binder publication.
        private void initializeProviders(Context app, PackageInfo info) throws ReflectiveOperationException {
            if (info.providers == null) return;
            List<ProviderInfo> local = new ArrayList<>();
            for (ProviderInfo provider : info.providers) {
                if (!provider.enabled || provider.exported || provider.authority == null
                        || provider.authority.isEmpty() || !info.packageName.equals(provider.packageName)) continue;
                if (provider.multiprocess || info.applicationInfo.processName.equals(provider.processName))
                    local.add(new ProviderInfo(provider));
            }
            local.sort(new java.util.Comparator<ProviderInfo>() {
                @Override public int compare(ProviderInfo a, ProviderInfo b) {
                    return Integer.compare(b.initOrder, a.initOrder);
                }
            });
            for (ProviderInfo provider : local) {
                if ("androidx.startup.InitializationProvider".equals(provider.name)) {
                    if (provider.metaData != null) initializeAndroidX(app, provider.metaData);
                    continue;
                }
                // File sharing requires an authority registered with Android.
                // A guest cannot grant access under an uninstalled authority.
                if (provider.grantUriPermissions) continue;
                guest.component(provider.name, ContentProvider.class);
                ContentProvider instance = guest.factory.instantiateProvider(guest, provider.name);
                instance.attachInfo(app, provider);
                app.registerComponentCallbacks(instance);
                Log.i("XRdroid", "Guest provider initialized " + provider.name);
            }
        }

        private void initializeAndroidX(Context context, Bundle metadata) throws ReflectiveOperationException {
            // AndroidX normally asks PackageManager for its own provider.
            // Use the eager Bundle entry point from the guest library so
            // ProcessLifecycleInitializer sees all declared dependencies.
            Class<?> type = guest.loadClass("androidx.startup.AppInitializer");
            Object initializer = type.getMethod("getInstance", Context.class).invoke(null, context);
            java.lang.reflect.Method discover;
            try {
                discover = type.getDeclaredMethod("discoverAndInitialize", Bundle.class);
            } catch (NoSuchMethodException e) {
                Log.w("XRdroid", "Guest AndroidX Startup lacks Bundle discovery");
                return;
            }
            discover.setAccessible(true);
            discover.invoke(initializer, metadata);
            Log.i("XRdroid", "AndroidX Startup completed for " + metadata.keySet());
        }

        @Override public Cursor query(Uri uri, String[] p, String s, String[] a, String o) { return null; }
        @Override public String getType(Uri uri) { return null; }
        @Override public Uri insert(Uri uri, ContentValues values) { return null; }
        @Override public int delete(Uri uri, String selection, String[] args) { return 0; }
        @Override public int update(Uri uri, ContentValues v, String s, String[] args) { return 0; }
    }

    private static final class GuestActivityContext extends ContextWrapper {
        private final JavaGuest guest;

        GuestActivityContext(Context base, JavaGuest guest) {
            super(base);
            this.guest = guest;
        }

        @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) {
            if (Build.VERSION.SDK_INT >= 33 && receiver != null)
                return super.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED);
            return super.registerReceiver(receiver, filter);
        }

        @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter,
                                                 String broadcastPermission, Handler scheduler) {
            if (Build.VERSION.SDK_INT >= 33 && receiver != null)
                return super.registerReceiver(receiver, filter, broadcastPermission, scheduler,
                        Context.RECEIVER_NOT_EXPORTED);
            return super.registerReceiver(receiver, filter, broadcastPermission, scheduler);
        }

        @Override public void sendBroadcast(Intent intent) {
            super.sendBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent);
        }

        @Override public void sendBroadcast(Intent intent, String permission) {
            super.sendBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent, permission);
        }

        @Override public void sendOrderedBroadcast(Intent intent, String permission) {
            super.sendOrderedBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent, permission);
        }

        @Override public void sendOrderedBroadcast(Intent intent, String permission, BroadcastReceiver result,
                                                   Handler handler, int code, String data, Bundle extras) {
            super.sendOrderedBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent,
                    permission, result, handler, code, data, extras);
        }

        @Override public android.content.ComponentName startService(Intent source) {
            if (guest.services == null) return super.startService(source);
            Intent request = guest.services.route(source, true);
            if (request == null) return null;
            android.content.ComponentName started = super.startService(request);
            return started == null || request == source ? started : source.getComponent();
        }

        @Override public boolean stopService(Intent source) {
            if (guest.services == null) return super.stopService(source);
            Intent request = guest.services.route(source, false);
            return request != null && super.stopService(request);
        }

        @Override public boolean bindService(Intent source, ServiceConnection connection, int flags) {
            if (guest.services == null) return super.bindService(source, connection, flags);
            Intent request = guest.services.route(source, true);
            if (request == null) return false;
            ServiceConnection bridge = guest.connections.bind(connection,
                    request == source ? null : request.getComponent(), source.getComponent());
            return super.bindService(request, bridge, flags);
        }

        @Override public boolean bindService(Intent source, int flags,
                                             java.util.concurrent.Executor executor, ServiceConnection connection) {
            if (guest.services == null) return super.bindService(source, flags, executor, connection);
            Intent request = guest.services.route(source, true);
            if (request == null) return false;
            ServiceConnection bridge = guest.connections.bind(connection,
                    request == source ? null : request.getComponent(), source.getComponent());
            return super.bindService(request, flags, executor, bridge);
        }

        @Override public void unbindService(ServiceConnection connection) {
            super.unbindService(guest.connections.remove(connection));
        }

        @Override public void startActivity(Intent intent) {
            super.startActivity(guest.activities != null ? guest.activities.route(intent) : intent);
        }

        @Override public void startActivity(Intent intent, Bundle options) {
            super.startActivity(guest.activities != null ? guest.activities.route(intent) : intent, options);
        }
    }

    private static final class GuestLifecycle implements Application.ActivityLifecycleCallbacks {
        private final JavaGuest guest;

        GuestLifecycle(JavaGuest guest) { this.guest = guest; }

        private void wrapActivityBase(Activity activity) {
            try {
                java.lang.reflect.Field baseField = ContextWrapper.class.getDeclaredField("mBase");
                baseField.setAccessible(true);
                Object current = baseField.get(activity);
                if (current instanceof Context && !(current instanceof GuestActivityContext)) {
                    baseField.set(activity, new GuestActivityContext((Context) current, guest));
                }
            } catch (Throwable t) {
                Log.w("XRdroid", "Cannot wrap Activity base context: " + t.getMessage());
            }
        }

        @Override public void onActivityPreCreated(Activity activity, Bundle state) {
            if (activity instanceof DependencyError) return;
            wrapActivityBase(activity);
            if (activity.getResources() != guest.appResources)
                activity.getResources().addLoaders(guest.resources);
            if (guest.theme != 0) activity.setTheme(guest.theme);
        }

        @Override public void onActivityDestroyed(Activity activity) {
            if (!(activity instanceof DependencyError)) reportArchive();
            StubActivity.exitIfFinished(activity);
        }

        @Override public void onActivityCreated(Activity activity, Bundle state) {}
        @Override public void onActivityStarted(Activity activity) {}
        @Override public void onActivityResumed(Activity activity) {
            if (activity instanceof DependencyError) return;
            new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() { reportArchive(); }
            }, 750);
        }
        @Override public void onActivityPaused(Activity activity) {}
        @Override public void onActivityStopped(Activity activity) {}
        @Override public void onActivitySaveInstanceState(Activity activity, Bundle state) {}
    }
}
