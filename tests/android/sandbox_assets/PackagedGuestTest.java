// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.app.Application;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.pm.ServiceInfo;
import android.os.Looper;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructStat;
import android.test.mock.MockPackageManager;
import java.io.File;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.zip.ZipFile;
import org.json.JSONArray;

/** Android runtime test against DEX and JNI from the release APK. The base
 * context records requests rather than sending IPC as a shell process. */
@SuppressWarnings("deprecation")
public final class PackagedGuestTest {
    private static final String HOST = "com.xrdroid.venture";
    private static final String GAME = "org.example.defaultprobe";
    private static final String ACTIVITY = "org.example.sandboxprobe.StorageProbe";
    private static final String SERVICE = ACTIVITY + "$Local";
    private static final String RECEIVER = ACTIVITY + "$Result";

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private static final class Base extends ContextWrapper {
        final File root;
        final PackageInfo info = new PackageInfo();
        final ApplicationInfo host = new ApplicationInfo();
        boolean handGranted = true;
        int permissionLookups;
        Intent service, broadcast;

        Base(File dir, String pkg) {
            super(null);
            root = dir;
            host.dataDir = dir.getPath();
            info.packageName = pkg;
            info.applicationInfo = new ApplicationInfo();
            info.applicationInfo.processName = pkg;
            ServiceInfo s = new ServiceInfo();
            s.packageName = s.processName = pkg;
            s.name = SERVICE;
            s.enabled = true;
            info.services = new ServiceInfo[]{s};
            ActivityInfo r = new ActivityInfo();
            r.name = RECEIVER;
            r.packageName = r.processName = pkg;
            r.enabled = true;
            info.receivers = new ActivityInfo[]{r};
        }
        @Override public PackageManager getPackageManager() {
            return new MockPackageManager() {
                @Override public android.content.pm.PermissionInfo getPermissionInfo(String name, int flags)
                        throws PackageManager.NameNotFoundException {
                    check("com.picovr.permission.HAND_TRACKING".equals(name), "unexpected permission");
                    permissionLookups++;
                    throw new PackageManager.NameNotFoundException(name);
                }
                @Override public PackageInfo getPackageArchiveInfo(String path, int flags) {
                    check(new File(path).isFile(), "missing guest package");
                    return info;
                }
            };
        }
        @Override public String getPackageName() { return HOST; }
        @Override public ApplicationInfo getApplicationInfo() { return host; }
        @Override public int checkSelfPermission(String name) {
            return handGranted ? PackageManager.PERMISSION_GRANTED : PackageManager.PERMISSION_DENIED;
        }
        @Override public File getDataDir() { return root; }
        @Override public File getFilesDir() { return new File(root, "files"); }
        @Override public File getCacheDir() { return new File(root, "cache"); }
        @Override public File getExternalFilesDir(String type) { return new File(root, "external"); }
        @Override public File getExternalCacheDir() { return new File(root, "external-cache"); }
        @Override public File getObbDir() { return new File(root, "obb"); }
        @Override public String getPackageCodePath() { return new File(root, "venture.apk").getPath(); }
        @Override public ComponentName startService(Intent request) {
            service = request;
            return request.getComponent();
        }
        @Override public void sendBroadcast(Intent request) { broadcast = request; }
    }

    public static void main(String[] args) {
        try {
            exercise(args);
        } catch (Throwable failure) {
            failure.printStackTrace(System.out);
            System.exit(1);
        }
    }

    private static void prepare(Base base, File build, String pkg, int value) throws Exception {
        Files.write(new File(build, "activity").toPath(), ACTIVITY.getBytes("UTF-8"));
        GuestArchive.prepareComponents(base, build);
        Path library = Files.createDirectories(base.root.toPath().resolve("library").resolve(pkg));
        Path main = library.resolve("main.obb"), patch = library.resolve("patch.obb");
        Files.write(main, new byte[]{(byte)value});
        Files.write(patch, new byte[]{(byte)(value + 1)});
        Path folder = Files.createDirectories(base.getObbDir().toPath());
        Path old = folder.resolve("main.obb"), conflict = folder.resolve("patch.obb");
        if (!Files.exists(old)) {
            Files.copy(main, old);
            Files.write(conflict, new byte[]{0});
            try {
                GameStore.expansions(base, build, pkg, new JSONArray().put(main.toString()).put(patch.toString()));
                throw new AssertionError("Accepted conflicting expansion");
            } catch (java.io.IOException expected) {
                check(expected.getMessage().contains("differs"), "unexpected plan error");
                check(Files.readAllBytes(old)[0] == value && Files.readAllBytes(conflict)[0] == 0,
                        "partial migration after conflict");
            }
            Files.delete(conflict);
            System.out.println("PASS rejected conflicting patch before migrating main");
        }
        GameStore.expansions(base, build, pkg, new JSONArray().put(patch.toString()).put(main.toString()));
        check(Files.readAllLines(build.toPath().resolve("expansions")).equals(
                Arrays.asList(main.toString(), patch.toString())), "expansion order");
        check(Files.size(old) == 0 && Files.size(conflict) == 0, "duplicate OBB retained");
    }

    private static void checkNativeCache(Path root) throws Exception {
        Path dir = root.resolve("native"), entry = dir.resolve("entry.so");
        ActivityInfo activity = new ActivityInfo();
        activity.name = "android.app.NativeActivity";
        activity.metaData = new android.os.Bundle();
        activity.metaData.putString("android.app.lib_name", "testgame");
        GuestArchive.prepareEntry(dir.toFile(), activity);
        check(!Files.isWritable(entry) && !Files.exists(dir.resolve("libopenxr_loader.so"))
                && !Files.exists(dir.resolve("libtestgame.so")), "unexpected native extraction");
        byte[] original = Files.readAllBytes(entry);
        long inode = Os.stat(entry.toString()).st_ino;
        GuestArchive.prepareEntry(dir.toFile(), activity);
        check(Os.stat(entry.toString()).st_ino == inode, "unnecessary library replacement");
        byte[] corrupt = original.clone();
        corrupt[corrupt.length - 1] ^= 1;
        Files.delete(entry);
        Files.write(entry, corrupt);
        check(entry.toFile().setReadOnly(), "cannot seal damaged fixture");
        GuestArchive.prepareEntry(dir.toFile(), activity);
        check(Arrays.equals(original, Files.readAllBytes(entry)), "same-size library repair");
        Files.delete(entry);
        GuestArchive.prepareEntry(dir.toFile(), activity);
        check(Arrays.equals(original, Files.readAllBytes(entry)), "missing library repair");
        Path save = root.resolve("cache-test-save");
        Files.write(save, new byte[]{42});
        Files.delete(entry);
        Files.createSymbolicLink(entry, save);
        GuestArchive.prepareEntry(dir.toFile(), activity);
        check(!Files.isSymbolicLink(entry) && Arrays.equals(original, Files.readAllBytes(entry))
                && Arrays.equals(Files.readAllBytes(save), new byte[]{42}), "replaced symlink target");
        System.out.println("PASS ARM64 cache reuse, same-size corruption, missing entry, symlink target preserved");
    }

    private static Method findPmMethod(Class<?> cls, String name, int arity) {
        for (Method m : cls.getMethods()) {
            if (name.equals(m.getName()) && m.getParameterCount() == arity) return m;
        }
        throw new AssertionError("Missing IPackageManager method " + name + "/" + arity);
    }

    private static Object invokeWithFlags(Object proxy, String name, Object target, int flags, int userId)
            throws Exception {
        Method m = findPmMethod(proxy.getClass(), name, 3);
        Class<?> flagType = m.getParameterTypes()[1];
        Object boxedFlags = flagType == long.class ? (Object) Long.valueOf(flags) : Integer.valueOf(flags);
        return m.invoke(proxy, target, boxedFlags, Integer.valueOf(userId));
    }

    private static void checkNativePackageManagerProxy(File root, String pkg, File apk) throws Exception {
        Class<?> sm = Class.forName("android.os.ServiceManager");
        android.os.IBinder realBinder = (android.os.IBinder) sm.getMethod("getService", String.class)
                .invoke(null, "package");
        check(realBinder != null, "missing system package binder");

        PackageInfo guestInfo = new PackageInfo();
        guestInfo.packageName = pkg;
        guestInfo.versionName = "9.8.7";
        guestInfo.versionCode = 987;
        guestInfo.setLongVersionCode(987L);
        ApplicationInfo guestApp = new ApplicationInfo();
        guestApp.packageName = pkg;
        guestApp.sourceDir = apk.getPath();
        guestApp.publicSourceDir = apk.getPath();
        guestApp.nativeLibraryDir = apk.getParent();
        guestApp.dataDir = new File(root, "virtual/default/" + pkg).getPath();
        guestApp.uid = android.os.Process.myUid();
        guestApp.metaData = new android.os.Bundle();
        guestApp.metaData.putString("xrdroid.test.meta", "guest-val");
        guestInfo.applicationInfo = guestApp;

        ActivityInfo guestAct = new ActivityInfo();
        guestAct.packageName = pkg;
        guestAct.name = ACTIVITY;
        guestAct.applicationInfo = guestApp;
        guestAct.metaData = new android.os.Bundle();
        guestAct.metaData.putString("xrdroid.test.act", "guest-act");
        guestAct.metaData.putString("pvr.app.type", "guest-override");
        guestAct.metaData.putString("android.app.lib_name", "guest_override");
        guestInfo.activities = new ActivityInfo[]{guestAct};

        ProviderInfo guestProv = new ProviderInfo();
        guestProv.packageName = pkg;
        guestProv.name = "androidx.startup.InitializationProvider";
        guestProv.authority = pkg + ".androidx-startup";
        guestProv.applicationInfo = guestApp;
        guestProv.metaData = new android.os.Bundle();
        guestProv.metaData.putString("xrdroid.test.prov", "guest-prov");
        guestInfo.providers = new ProviderInfo[]{guestProv};

        int[] txCodes = GuestBinderProxy.resolvePackageManagerTxCodes();
        for (int i = 0; i < txCodes.length; ++i) {
            check(txCodes[i] > 0, "unresolved PM tx code index " + i);
        }
        android.os.IBinder proxyBinder = GuestBinderProxy.wrapPackageManager(
                realBinder, pkg, HOST, guestInfo, ACTIVITY, txCodes);
        check(proxyBinder != null, "wrapPackageManager returned null");
        Object pmProxy = GuestBinderProxy.asInterface("android.content.pm.IPackageManager$Stub", proxyBinder);
        check(pmProxy != null && !java.lang.reflect.Proxy.isProxyClass(pmProxy.getClass())
                && "android.content.pm.IPackageManager$Stub$Proxy".equals(pmProxy.getClass().getName()),
                "unexpected PM proxy class: " + (pmProxy == null ? "null" : pmProxy.getClass().getName()));

        PackageInfo gp = (PackageInfo) invokeWithFlags(pmProxy, "getPackageInfo", pkg,
                PackageManager.GET_META_DATA, 0);
        check(gp != null && pkg.equals(gp.packageName) && "9.8.7".equals(gp.versionName)
                && gp.versionCode == 987, "guest getPackageInfo mismatch");

        PackageInfo hp = (PackageInfo) invokeWithFlags(pmProxy, "getPackageInfo", HOST,
                PackageManager.GET_META_DATA, 0);
        check(hp != null && HOST.equals(hp.packageName) && "9.8.7".equals(hp.versionName)
                && hp.versionCode == 987 && hp.applicationInfo != null
                && hp.applicationInfo.metaData != null
                && "guest-val".equals(hp.applicationInfo.metaData.getString("xrdroid.test.meta")),
                "host getPackageInfo patch mismatch");

        ApplicationInfo ga = (ApplicationInfo) invokeWithFlags(pmProxy, "getApplicationInfo", pkg,
                PackageManager.GET_META_DATA, 0);
        check(ga != null && pkg.equals(ga.packageName) && guestApp.dataDir.equals(ga.dataDir),
                "guest getApplicationInfo mismatch");

        ApplicationInfo ha = (ApplicationInfo) invokeWithFlags(pmProxy, "getApplicationInfo", HOST,
                PackageManager.GET_META_DATA, 0);
        check(ha != null && HOST.equals(ha.packageName) && ha.metaData != null
                && "guest-val".equals(ha.metaData.getString("xrdroid.test.meta")),
                "host getApplicationInfo patch mismatch");

        ActivityInfo gAct = (ActivityInfo) invokeWithFlags(pmProxy, "getActivityInfo",
                new ComponentName(pkg, ACTIVITY), PackageManager.GET_META_DATA, 0);
        check(gAct != null && ACTIVITY.equals(gAct.name) && gAct.metaData != null
                && "guest-act".equals(gAct.metaData.getString("xrdroid.test.act")),
                "guest getActivityInfo mismatch");

        ActivityInfo hAct = (ActivityInfo) invokeWithFlags(pmProxy, "getActivityInfo",
                new ComponentName(HOST, StubActivity.class.getName()), PackageManager.GET_META_DATA, 0);
        check(hAct != null && hAct.metaData != null
                && "guest-act".equals(hAct.metaData.getString("xrdroid.test.act"))
                && "vr".equals(hAct.metaData.getString("pvr.app.type"))
                && "guest_entry".equals(hAct.metaData.getString("android.app.lib_name")),
                "host getActivityInfo patch mismatch");

        Method getInstaller = findPmMethod(pmProxy.getClass(), "getInstallerPackageName", 1);
        String installer = (String) getInstaller.invoke(pmProxy, pkg);
        check("com.oculus.ocms".equals(installer), "getInstallerPackageName mismatch: " + installer);

        int uid = ((Integer) invokeWithFlags(pmProxy, "getPackageUid", pkg, 0, 0)).intValue();
        check(uid == android.os.Process.myUid(), "getPackageUid mismatch: " + uid);

        Method checkPerm = findPmMethod(pmProxy.getClass(), "checkPermission", 3);
        int granted = ((Integer) checkPerm.invoke(pmProxy, "android.permission.INTERNET", pkg, 0)).intValue();
        int denied = ((Integer) checkPerm.invoke(pmProxy, "com.xrdroid.test.DENIED", pkg, 0)).intValue();
        check(granted == PackageManager.PERMISSION_GRANTED
                && denied == PackageManager.PERMISSION_DENIED,
                "checkPermission mismatch: granted=" + granted + " denied=" + denied);

        ProviderInfo gpProv = (ProviderInfo) invokeWithFlags(pmProxy, "getProviderInfo",
                new ComponentName(pkg, "androidx.startup.InitializationProvider"),
                PackageManager.GET_META_DATA, 0);
        check(gpProv != null && gpProv.metaData != null
                && "guest-prov".equals(gpProv.metaData.getString("xrdroid.test.prov")),
                "guest getProviderInfo mismatch");
        ProviderInfo hpGuestProv = (ProviderInfo) invokeWithFlags(pmProxy, "getProviderInfo",
                new ComponentName(HOST, "androidx.startup.InitializationProvider"),
                PackageManager.GET_META_DATA, 0);
        check(hpGuestProv != null && hpGuestProv.metaData != null
                && "guest-prov".equals(hpGuestProv.metaData.getString("xrdroid.test.prov")),
                "host-mapped guest getProviderInfo mismatch");
        ProviderInfo hostOwnProv = (ProviderInfo) invokeWithFlags(pmProxy, "getProviderInfo",
                new ComponentName(HOST, "com.xrdroid.sandbox.GuestPlatformInit"),
                0, 0);
        check(hostOwnProv != null && "com.xrdroid.venture.xr".equals(hostOwnProv.authority),
                "host own getProviderInfo fallthrough mismatch");

        System.out.println("PASS native AIBinder IPackageManager$Stub$Proxy (pkg/app/act/installer/uid/perm/prov)");
    }

    private static void checkNativeAppOpsProxy(String pkg) throws Exception {
        Class<?> sm = Class.forName("android.os.ServiceManager");
        android.os.IBinder realBinder = (android.os.IBinder) sm.getMethod("getService", String.class)
                .invoke(null, "appops");
        check(realBinder != null, "missing system appops binder");

        int[] txCodes = GuestBinderProxy.resolveAppOpsTxCodes();
        for (int i = 0; i < txCodes.length; ++i) {
            check(txCodes[i] > 0, "unresolved AppOps tx code index " + i);
        }

        int uid = android.os.Process.myUid();
        String effectiveHostPkg = uid == 2000 ? "com.android.shell" : HOST;
        Object rawAppOps = GuestBinderProxy.asInterface(
                "com.android.internal.app.IAppOpsService$Stub", realBinder);
        Method rawCheckPkg = findPmMethod(rawAppOps.getClass(), "checkPackage", 2);
        boolean rawRejected = false;
        try {
            int rawMode = ((Integer) rawCheckPkg.invoke(rawAppOps, Integer.valueOf(uid), pkg)).intValue();
            rawRejected = rawMode != 0;
        } catch (java.lang.reflect.InvocationTargetException e) {
            rawRejected = e.getCause() instanceof SecurityException;
        }
        check(rawRejected, "raw IAppOpsService.checkPackage unexpectedly allowed guest pkg");

        android.os.IBinder proxyBinder = GuestBinderProxy.wrapAppOps(
                realBinder, pkg, effectiveHostPkg, txCodes);
        check(proxyBinder != null, "wrapAppOps returned null");
        Object appOpsProxy = GuestBinderProxy.asInterface(
                "com.android.internal.app.IAppOpsService$Stub", proxyBinder);
        check(appOpsProxy != null && !java.lang.reflect.Proxy.isProxyClass(appOpsProxy.getClass())
                && "com.android.internal.app.IAppOpsService$Stub$Proxy".equals(appOpsProxy.getClass().getName()),
                "unexpected AppOps proxy class: " + (appOpsProxy == null ? "null" : appOpsProxy.getClass().getName()));

        Method checkPkg = findPmMethod(appOpsProxy.getClass(), "checkPackage", 2);
        int mode = ((Integer) checkPkg.invoke(appOpsProxy, Integer.valueOf(uid), pkg)).intValue();
        check(mode == 0, "proxied checkPackage failed: mode=" + mode);

        Method checkOp = findPmMethod(appOpsProxy.getClass(), "checkOperation", 3);
        Method checkOpRaw = findPmMethod(appOpsProxy.getClass(), "checkOperationRaw", 4);
        int opMode = ((Integer) checkOp.invoke(appOpsProxy, Integer.valueOf(3),
                Integer.valueOf(uid), pkg)).intValue();
        int opRawMode = ((Integer) checkOpRaw.invoke(appOpsProxy, Integer.valueOf(3),
                Integer.valueOf(uid), pkg, null)).intValue();
        check(opMode >= 0 && opRawMode >= 0,
                "proxied checkOperation/Raw failed: op=" + opMode + " raw=" + opRawMode);

        System.out.println("PASS native AIBinder IAppOpsService$Stub$Proxy (checkPackage/checkOperation/checkOperationRaw)");
    }

    private static void exercise(String[] args) throws Exception {
        if (Looper.myLooper() == null) Looper.prepareMainLooper();
        com.xrdroid.venture.SandboxSessionTest.run();
        File root = new File(args[0]);
        String pkg = args[1];
        if (GAME.equals(pkg) && "create".equals(args[2])) checkNativeCache(root.toPath());
        Base base = new Base(root, pkg);
        String key = pkg + "/1-a";
        File selection = new File(base.getFilesDir(), "virtual/active");
        Files.write(selection.toPath(), key.getBytes("UTF-8"));
        File apk = new File(GameStore.active(base.getFilesDir()), "base.apk");
        ActivityInfo dex = new ActivityInfo();
        dex.name = ACTIVITY;
        Path marker = apk.toPath().resolveSibling("activity");
        Files.write(marker, new byte[]{1});
        GuestArchive.prepareEntry(apk.getParentFile(), dex);
        check(ACTIVITY.equals(new String(Files.readAllBytes(marker), "UTF-8")), "DEX activity repair");
        FeatureInfo hand = new FeatureInfo();
        hand.name = "oculus.software.handtracking";
        hand.flags = FeatureInfo.FLAG_REQUIRED;
        base.info.reqFeatures = new FeatureInfo[]{hand};
        GuestPlatformInit platform = new GuestPlatformInit();
        check(GuestPlatformInit.needsHandTracking(base.info), "required hand feature");
        PackageInfo optional = new PackageInfo();
        check(!GuestPlatformInit.needsHandTracking(optional), "unsolicited hand tracking");
        optional.requestedPermissions = new String[]{"com.oculus.permission.HAND_TRACKING"};
        check(GuestPlatformInit.needsHandTracking(optional), "hand permission");
        check(platform.gameFeatures(base)[0] == hand, "guest XR features");
        check(base.permissionLookups == 0, "requested already granted hand tracking");
        base.handGranted = false;
        check(platform.gameFeatures(base)[0] == hand && base.permissionLookups == 1,
                "unsupported hand permission must not block startup");
        base.info.packageName = HOST;
        check(platform.gameFeatures(base) == null, "host features used for guest");
        base.info.packageName = pkg;
        System.out.println("PASS guest XR features and mismatched package rejection");
        int value = GAME.equals(pkg) ? 42 : 99;
        boolean noObb = "apk-only".equals(args[2]);
        if (noObb) Files.delete(apk.toPath().resolveSibling("expansions"));
        else prepare(base, apk.getParentFile(), pkg, value);
        System.load(new File(root, "libxrdroid_seccomp.so").getPath());
        Method filter = StubActivity.class.getDeclaredMethod("installGuestFilter");
        filter.setAccessible(true);
        filter.invoke(null);
        if (GAME.equals(pkg) && "create".equals(args[2])) {
            checkNativePackageManagerProxy(root, pkg, apk);
            checkNativeAppOpsProxy(pkg);
        }
        System.out.println("Base filter installed");

        // Exercise the production DEX loader in an app_process without the
        // Android ActivityThread's private :stub1 process name.
        Class<?> type = Class.forName(GuestFactory.class.getName() + "$JavaGuest");
        Constructor<?> ctor = type.getDeclaredConstructor(String.class, File.class,
                String.class, ClassLoader.class, String.class);
        ctor.setAccessible(true);
        ClassLoader loader = (ClassLoader)ctor.newInstance(base.getPackageCodePath(), apk,
                root.getPath(), GuestFactory.class.getClassLoader().getParent(), ACTIVITY);
        GuestFactory factory = new GuestFactory();
        Application app = factory.instantiateApplication(loader, Application.class.getName());
        check(app.getClass().getClassLoader() == loader, "wrong application loader");
        Method attach = app.getClass().getDeclaredMethod("attachBaseContext", Context.class);
        attach.setAccessible(true);
        attach.invoke(app, base);
        check(app.getBaseContext() == base, "framework base context");
        System.out.println("Application attached");
        check(app.getFilesDir().equals(new File(root, "virtual/default/" + pkg + "/files")), "storage root");
        check(base.getObbDir().equals(app.getObbDir()), "OBB path");
        Field routes = type.getDeclaredField("receivers");
        routes.setAccessible(true);
        routes.set(loader, new GuestReceiver.Routes(base.info, HOST));
        // A custom Application exposes the raw Android files path. Exercise
        // that case and the default Application with the same native filter.
        GuestFactory.mountFiles(GAME.equals(pkg) ? app : base, apk, null);
        System.out.println("File views mounted");
        try (ZipFile view = new ZipFile(base.getPackageCodePath())) {
            check(view.getEntry("assets/probe.txt") != null, "seccomp APK view");
        }
        try (InputStream data = Files.newInputStream(new File(app.getObbDir(), "main.obb").toPath())) {
            check(data.read() == (noObb ? -1 : value) && data.read() == -1, "seccomp OBB view");
        }
        try (InputStream data = Files.newInputStream(new File(app.getObbDir(), "patch.obb").toPath())) {
            check(data.read() == (noObb ? -1 : value + 1) && data.read() == -1, "seccomp patch view");
        }
        Activity activity = factory.instantiateActivity(loader, StubActivity.class.getName(), new Intent());
        check(activity.getClass().getClassLoader() == loader && ACTIVITY.equals(activity.getClass().getName()),
                "guest activity");
        ComponentName receiver = new ComponentName(pkg, RECEIVER);
        app.sendBroadcast(new Intent("test").setComponent(receiver));
        BroadcastReceiver result = factory.instantiateReceiver(loader,
                base.broadcast.getComponent().getClassName(), base.broadcast);
        check(RECEIVER.equals(result.getClass().getName()) && receiver.equals(base.broadcast.getComponent()),
                "guest receiver");
        ComponentName target = new ComponentName(pkg, SERVICE);
        check(target.equals(app.startService(new Intent().setComponent(target))), "service name");
        Service service = factory.instantiateService(loader, base.service.getComponent().getClassName(), null);
        check(SERVICE.equals(service.getClass().getName()) && service.getClass().getClassLoader() == loader,
                "guest service");
        if ("create".equals(args[2])) {
            check(!app.getFileStreamPath("save").exists(), "cross-game save");
            try (OutputStream out = app.openFileOutput("save", Context.MODE_PRIVATE)) { out.write(value); }
            try (OutputStream out = Files.newOutputStream(new File(base.getExternalFilesDir(null), "ext-save").toPath())) {
                out.write(value);
            }
            try (OutputStream out = Files.newOutputStream(new File(base.getExternalCacheDir(), "ext-cache").toPath())) {
                out.write(value);
            }
            File hostSave = new File(base.getFilesDir(), "save");
            check(Os.access(hostSave.getPath(), OsConstants.R_OK), "faccessat/faccessat2 failed");
            check(Os.statvfs(hostSave.getPath()).f_bsize > 0, "statfs failed");
            Path sym = new File(base.getFilesDir(), "sym").toPath();
            Os.symlink("save", sym.toString());
            check("save".equals(Files.readSymbolicLink(sym).toString()), "readlinkat mismatch");
            check(Files.isSymbolicLink(new File(app.getFilesDir(), "sym").toPath()), "symlink not redirected");
            Files.delete(sym);
            File tmpOps = new File(base.getFilesDir(), "tmp-ops");
            File tmpLink = new File(base.getFilesDir(), "tmp-link");
            Files.write(tmpOps.toPath(), new byte[]{1, 2, 3, 4});
            Os.chmod(tmpOps.getPath(), 0600);
            check(tmpOps.setLastModified(1700000000000L), "utimensat failed");
            boolean usedPathTruncate = false;
            try {
                Object libcoreOs = Class.forName("libcore.io.Libcore").getField("os").get(null);
                libcoreOs.getClass().getMethod("truncate", String.class, long.class)
                        .invoke(libcoreOs, tmpOps.getPath(), Long.valueOf(2L));
                usedPathTruncate = true;
            } catch (NoSuchMethodException | ClassNotFoundException ignored) {
                try (java.io.RandomAccessFile raf = new java.io.RandomAccessFile(tmpOps, "rw")) {
                    raf.setLength(2L);
                }
            }
            check(Files.size(tmpOps.toPath()) == 2, "truncate size mismatch (pathTruncate=" + usedPathTruncate + ")");
            try {
                Os.link(tmpOps.getPath(), tmpLink.getPath());
                check(new File(app.getFilesDir(), "tmp-link").exists(), "hardlink not redirected");
                check(tmpLink.delete(), "cleanup tmp-link");
            } catch (android.system.ErrnoException e) {
                // Android SELinux denies linkat() in /data/local/tmp for shell.
                check(e.errno == OsConstants.EACCES || e.errno == OsConstants.EPERM,
                        "unexpected linkat error: " + e.errno);
            }
            check(tmpOps.renameTo(tmpLink), "renameat failed");
            check(new File(app.getFilesDir(), "tmp-link").exists()
                    && !new File(app.getFilesDir(), "tmp-ops").exists(), "renameat not redirected");
            check(tmpLink.delete(), "cleanup tmp-link after rename");
            System.out.println("PASS seccomp Android 16 path syscalls (access/statfs/symlink/readlink/chmod/utimensat/truncate/link)");
        }
        try (InputStream in = app.openFileInput("save")) {
            check(in.read() == value && in.read() == -1, "restore");
        }
        try (InputStream in = Files.newInputStream(new File(base.getExternalFilesDir(null), "ext-save").toPath())) {
            check(in.read() == value && in.read() == -1, "external files restore");
        }
        try (InputStream in = Files.newInputStream(new File(base.getExternalCacheDir(), "ext-cache").toPath())) {
            check(in.read() == value && in.read() == -1, "external cache restore");
        }
        check(new File(base.getFilesDir(), "save").exists(), "redirected save visible via host path");
        String[] extListed = base.getExternalFilesDir(null).list();
        check(extListed != null && Arrays.asList(extListed).contains("ext-save")
                && !Arrays.asList(extListed).contains("virtual"), "external files listing");
        java.io.FileDescriptor dir = Os.open(base.getFilesDir().getPath(),
                OsConstants.O_RDONLY | OsConstants.O_CLOEXEC, 0);
        try {
            StructStat actual = Os.fstat(dir);
            StructStat expected = Os.stat(app.getFilesDir().getPath());
            check(OsConstants.S_ISDIR(actual.st_mode) && actual.st_dev == expected.st_dev
                    && actual.st_ino == expected.st_ino, "DEX save descriptor");
        } finally {
            Os.close(dir);
        }
        String[] listed = base.getFilesDir().list();
        check(listed != null && Arrays.asList(listed).contains("save")
                && !Arrays.asList(listed).contains("virtual"), "DEX save listing");
        System.out.println("PASS DEX directory fd and listing " + args[2]);
        System.out.println("PASS packaged DEX/JNI, APK+OBB, activity/receiver/service, pkg=" + pkg
                + " " + args[2] + " save=" + value + " pid=" + android.os.Process.myPid());
    }
}
