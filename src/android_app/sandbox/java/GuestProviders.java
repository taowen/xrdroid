// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ContentProvider;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.ProviderInfo;
import android.content.res.loader.ResourcesProvider;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.lang.reflect.Method;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.Enumeration;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/** Mounts guest OBB asset providers and initializes local in-process ContentProviders. */
final class GuestProviders {
    private GuestProviders() {}

    // Only mount expansion ZIPs selected by this build's installation plan.
    // Other games share the same Android OBB directory.
    static void addExpansionAssets(Context app, GuestFactory.JavaGuest guest) throws IOException {
        File index = new File(guest.apk.getParentFile(), "expansions");
        if (!index.isFile()) return;
        List<File> archives = new ArrayList<>();
        boolean hasSettings = false;
        for (String path : Files.readAllLines(index.toPath())) {
            File file = new File(path);
            String name = file.getName();
            if (!file.isAbsolute() || !name.endsWith(".obb"))
                throw new IOException("Invalid expansion path");
            try (ZipFile zip = new ZipFile(file)) {
                boolean settings = zip.getEntry("assets/aa/settings.json") != null;
                Log.i("XRdroid", "OBB ZIP " + name + " entries=" + zip.size() + " settings=" + settings);
                if (!settings) {
                    Enumeration<? extends ZipEntry> entries = zip.entries();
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

    // Local part of XrProcessProviders (923a288e). Keep providers in this
    // process only; no system authority or Binder publication.
    static void initializeProviders(Context app, GuestFactory.JavaGuest guest, PackageInfo info)
            throws ReflectiveOperationException {
        if (info.providers == null) return;
        List<ProviderInfo> local = new ArrayList<>();
        for (ProviderInfo provider : info.providers) {
            if (!provider.enabled || provider.exported || provider.authority == null
                    || provider.authority.isEmpty() || !info.packageName.equals(provider.packageName))
                continue;
            if (provider.multiprocess || info.applicationInfo.processName.equals(provider.processName))
                local.add(new ProviderInfo(provider));
        }
        local.sort(new Comparator<ProviderInfo>() {
            @Override public int compare(ProviderInfo a, ProviderInfo b) {
                return Integer.compare(b.initOrder, a.initOrder);
            }
        });
        for (ProviderInfo provider : local) {
            if ("androidx.startup.InitializationProvider".equals(provider.name)) {
                if (provider.metaData != null && initializeAndroidX(app, guest, provider.metaData)) {
                    continue;
                }
                // Fallback when R8 obfuscates/inlines androidx.startup.AppInitializer:
                // instantiate InitializationProvider itself (backed by our native
                // IPackageManager.getProviderInfo proxy).
                try {
                    guest.component(provider.name, ContentProvider.class);
                    ContentProvider instance = guest.factory.instantiateProvider(guest, provider.name);
                    instance.attachInfo(app, provider);
                    app.registerComponentCallbacks(instance);
                    Log.i("XRdroid", "Guest AndroidX provider initialized directly " + provider.name);
                } catch (Throwable t) {
                    Log.w("XRdroid", "Skipping guest AndroidX provider " + provider.name + ": " + t);
                }
                continue;
            }
            // File sharing requires an authority registered with Android.
            if (provider.grantUriPermissions) continue;
            guest.component(provider.name, ContentProvider.class);
            ContentProvider instance = guest.factory.instantiateProvider(guest, provider.name);
            instance.attachInfo(app, provider);
            app.registerComponentCallbacks(instance);
            Log.i("XRdroid", "Guest provider initialized " + provider.name);
        }
    }

    private static boolean initializeAndroidX(Context context, GuestFactory.JavaGuest guest, Bundle metadata)
            throws ReflectiveOperationException {
        // AndroidX normally asks PackageManager for its own provider. Use the
        // eager Bundle entry point so ProcessLifecycleInitializer sees dependencies.
        Class<?> type;
        try {
            type = guest.loadClass("androidx.startup.AppInitializer");
        } catch (ClassNotFoundException e) {
            Log.w("XRdroid", "Guest AndroidX Startup lacks AppInitializer, falling back to provider");
            return false;
        }
        Object initializer = type.getMethod("getInstance", Context.class).invoke(null, context);
        Method discover;
        try {
            discover = type.getDeclaredMethod("discoverAndInitialize", Bundle.class);
        } catch (NoSuchMethodException e) {
            Log.w("XRdroid", "Guest AndroidX Startup lacks Bundle discovery, falling back to provider");
            return false;
        }
        discover.setAccessible(true);
        discover.invoke(initializer, metadata);
        Log.i("XRdroid", "AndroidX Startup completed for " + metadata.keySet());
        return true;
    }
}
