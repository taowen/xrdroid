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
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.content.res.loader.ResourcesLoader;
import android.content.res.loader.ResourcesProvider;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import dalvik.system.PathClassLoader;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

// The system still owns the component and dispatches lifecycle callbacks.
// Only the private stub can instantiate an activity from an imported APK.
public final class GuestFactory extends AppComponentFactory {
    static native void reportArchive();
    private static native void registerExpansion(String marker, String source);
    private static native void registerSaveDirectory(String host, String guest);
    private static native void registerPathPrefix(String from, String to, boolean skipVenture);
    private static synchronized native void mountArchive(String host, String guest, int[] readers,
                                                        boolean nativeActivity);
    private static boolean mounted;

    private static void ensureDirectory(File dir) {
        if (dir != null && !dir.isDirectory()) dir.mkdirs();
    }

    private static void registerOptionalDir(File hostDir, File guestDir) {
        if (hostDir == null || guestDir == null) return;
        ensureDirectory(hostDir);
        ensureDirectory(guestDir);
        String hostPath = hostDir.getAbsolutePath();
        String guestPath = guestDir.getAbsolutePath();
        if (hostPath.equals(guestPath)) return;
        try {
            registerSaveDirectory(hostPath, guestPath);
            if (hostPath.startsWith("/storage/emulated/0/")) {
                registerPathPrefix("/sdcard/" + hostPath.substring("/storage/emulated/0/".length()),
                        guestPath, true);
            }
        } catch (IllegalStateException e) {
            Log.w("XRdroid", "Optional save dir unavailable " + hostPath + ": " + e.getMessage());
        }
    }

    private static void registerOptionalPrefix(String from, File to, boolean skipVenture) {
        if (from == null || to == null) return;
        ensureDirectory(to);
        try {
            registerPathPrefix(from, to.getAbsolutePath(), skipVenture);
        } catch (IllegalStateException e) {
            Log.w("XRdroid", "Optional path prefix unavailable " + from + ": " + e.getMessage());
        }
    }

    private static Context unwrapHostContext(Context context) {
        Context current = context;
        if (current instanceof StubActivity) current = current.getApplicationContext();
        // GuestApplication is instantiated inside JavaGuest's child ClassLoader,
        // so instanceof GuestApplication would be false here.
        if (current instanceof android.content.ContextWrapper
                && GuestApplication.class.getName().equals(current.getClass().getName())) {
            current = ((android.content.ContextWrapper) current).getBaseContext();
        }
        if (current instanceof XrStubContext) {
            current = ((XrStubContext) current).getBaseContext();
        }
        return current;
    }

    static synchronized void mountFiles(Context context, File apk, ParcelFileDescriptor[] view) {
        if (mounted) return;
        boolean nativeActivity = context instanceof StubActivity;
        Context hostContext = unwrapHostContext(context);
        String pkg = apk.getParentFile().getParentFile().getName();
        XrGuestLayout layout;
        try {
            layout = new XrGuestLayout(hostContext, pkg);
        } catch (IOException e) {
            throw new IllegalStateException("Cannot prepare guest storage layout", e);
        }
        File hostFiles = hostContext.getFilesDir();
        ensureDirectory(hostFiles);
        registerSaveDirectory(hostFiles.getAbsolutePath(), layout.files.getAbsolutePath());
        registerOptionalDir(hostContext.getCacheDir(), layout.cache);
        File hostExtFiles = hostContext.getExternalFilesDir(null);
        File hostExtCache = hostContext.getExternalCacheDir();
        registerOptionalDir(hostExtFiles, layout.externalFiles);
        registerOptionalDir(hostExtCache, layout.externalCache);
        if (hostFiles.getAbsolutePath().startsWith("/data/")) {
            File guestRoot = layout.files.getParentFile();
            registerOptionalPrefix("/data/data/" + pkg, guestRoot, false);
            registerOptionalPrefix("/data/user/0/" + pkg, guestRoot, false);
            if (hostExtFiles != null && hostExtFiles.getAbsolutePath().startsWith("/storage/emulated/0/")) {
                registerOptionalPrefix("/storage/emulated/0/Android/data/" + pkg + "/files",
                        layout.externalFiles, false);
                registerOptionalPrefix("/sdcard/Android/data/" + pkg + "/files",
                        layout.externalFiles, false);
            }
            if (hostExtCache != null && hostExtCache.getAbsolutePath().startsWith("/storage/emulated/0/")) {
                registerOptionalPrefix("/storage/emulated/0/Android/data/" + pkg + "/cache",
                        layout.externalCache, false);
                registerOptionalPrefix("/sdcard/Android/data/" + pkg + "/cache",
                        layout.externalCache, false);
            }
        }
        File obb = context.getObbDir();
        if (obb != null && obb.getAbsolutePath().startsWith("/storage/emulated/0/")) {
            registerOptionalDir(obb, layout.obb);
            registerOptionalPrefix("/storage/emulated/0/Android/obb/" + pkg, layout.obb, false);
            registerOptionalPrefix("/sdcard/Android/obb/" + pkg, layout.obb, false);
        }
        File index = new File(apk.getParentFile(), "expansions");
        if (index.isFile()) {
            try {
                if (obb == null) throw new IOException("Missing OBB directory");
                for (String path : Files.readAllLines(index.toPath())) {
                    File source = new File(path);
                    if (!source.isAbsolute() || !source.getName().endsWith(".obb"))
                        throw new IOException("Invalid OBB path");
                    registerExpansion(new File(obb, source.getName()).getPath(), path);
                    String alias = GameStore.hostObbAlias(source.getName(), pkg);
                    if (alias != null && layout.obb != null) {
                        File aliasFile = new File(layout.obb, alias);
                        if (aliasFile.isFile()) registerExpansion(aliasFile.getPath(), path);
                    }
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

    static final class JavaGuest extends PathClassLoader {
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

        <T> Class<? extends T> component(String name, Class<T> base)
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
            return new GuestLifecycle.DependencyError(e.getMessage());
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
                GuestProviders.addExpansionAssets(app, guest);
                guest.appResources = app.getResources();
                guest.appResources.addLoaders(guest.resources);
                if (new File(guest.apk.getParentFile(), "expansions").isFile()) {
                    try (InputStream ignored = app.getAssets().open("aa/settings.json")) {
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
                        GuestActivity.installHook(guest.activities);
                        // Expose guest version/meta-data while preserving host UID/paths.
                        GuestPackageCompat.install(app, guest.apk, info, guest.activity);
                        // The first game provider can already open the APK or OBB.
                        mountFiles(app, guest.apk, guest.assetView);
                        GuestProviders.initializeProviders(app, guest, info);
                        return true;
                    }
                }
                throw new IOException("Missing guest entry");
            } catch (IOException | ReflectiveOperationException e) {
                throw new IllegalStateException("Cannot initialize guest", e);
            }
        }

        @Override public Cursor query(Uri uri, String[] p, String s, String[] a, String o) { return null; }
        @Override public String getType(Uri uri) { return null; }
        @Override public Uri insert(Uri uri, ContentValues values) { return null; }
        @Override public int delete(Uri uri, String selection, String[] args) { return 0; }
        @Override public int update(Uri uri, ContentValues v, String s, String[] args) { return 0; }
    }
}
