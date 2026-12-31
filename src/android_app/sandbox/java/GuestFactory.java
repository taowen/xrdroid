// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.app.AppComponentFactory;
import android.app.Application;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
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
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import dalvik.system.PathClassLoader;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

// The system still owns the component and dispatches lifecycle callbacks.
// Only the private stub can instantiate an activity from an imported APK.
public final class GuestFactory extends AppComponentFactory {
    private static native void reportArchive();
    private static synchronized native void mountArchive(String host, String guest);
    private static final class JavaGuest extends PathClassLoader {
        final File apk;
        final String activity;
        final String application;
        final AppComponentFactory factory;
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
        Application app = guest.factory.instantiateApplication(guest, guest.application);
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

    @Override public Activity instantiateActivity(ClassLoader loader, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (!(loader instanceof JavaGuest) || !StubActivity.class.getName().equals(name))
            return super.instantiateActivity(loader, name, intent);
        JavaGuest guest = (JavaGuest) loader;
        guest.component(guest.activity, Activity.class);
        Log.i("XRdroid", "Starting DEX activity " + guest.activity);
        try {
            return guest.factory.instantiateActivity(guest, guest.activity, intent);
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
                guest.appResources = app.getResources();
                guest.appResources.addLoaders(guest.resources);
                PackageInfo info = app.getPackageManager().getPackageArchiveInfo(
                        guest.apk.getPath(), PackageManager.GET_ACTIVITIES | PackageManager.GET_PROVIDERS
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
                        if (info.providers != null) {
                            for (ProviderInfo provider : info.providers) {
                                if (provider.enabled && provider.metaData != null
                                        && info.applicationInfo.processName.equals(provider.processName)
                                        && "androidx.startup.InitializationProvider".equals(provider.name))
                                    initializeAndroidX(app, provider.metaData);
                            }
                        }
                        return true;
                    }
                }
                throw new IOException("Missing guest entry");
            } catch (IOException | ReflectiveOperationException e) {
                throw new IllegalStateException("Cannot initialize guest", e);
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

    private static final class GuestLifecycle implements Application.ActivityLifecycleCallbacks {
        private final JavaGuest guest;

        GuestLifecycle(JavaGuest guest) { this.guest = guest; }

        @Override public void onActivityPreCreated(Activity activity, Bundle state) {
            if (activity instanceof DependencyError) return;
            if (activity.getResources() != guest.appResources)
                activity.getResources().addLoaders(guest.resources);
            if (guest.theme != 0) activity.setTheme(guest.theme);
            mountArchive(activity.getPackageCodePath(), guest.apk.getPath());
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
