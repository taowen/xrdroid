// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.FeatureInfo;
import android.content.pm.InstallSourceInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.pm.Signature;
import android.os.IBinder;
import android.os.Looper;
import android.os.Process;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructStat;
import android.test.mock.MockPackageManager;
import java.io.File;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import org.json.JSONArray;

/** On-device test for the Sanbuff-faithful single-APK sandbox:
 *  - pure seccomp-bpf filesystem, /proc/self/cmdline, statx, readlinkat reverse-translation
 *  - native libbinder_ndk AIBinder proxies (*$Stub$Proxy, zero java.lang.reflect.Proxy)
 *  - GuestPackageStore (signing certs, InstallSourceInfo, provider/activity lookup)
 *  - GameStore real guest-named OBB marker layout (zero hostObbAlias)
 *  - SandboxSessionTest & GuestPlatformInit XR feature checks. */
@SuppressWarnings("deprecation")
public final class PackagedGuestTest {
    private static final String HOST = "com.xrdroid.venture";
    private static final String GAME = "org.example.defaultprobe";
    private static final String ACTIVITY = "org.example.sandboxprobe.StorageProbe";

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    private static final class Base extends ContextWrapper {
        final File root;
        final PackageInfo info = new PackageInfo();
        final ApplicationInfo host = new ApplicationInfo();
        boolean handGranted = true;
        int permissionLookups;

        Base(File dir, String pkg) {
            super(null);
            root = dir;
            host.dataDir = dir.getPath();
            info.packageName = pkg;
            info.applicationInfo = new ApplicationInfo();
            info.applicationInfo.processName = pkg;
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
        Files.write(new File(build, "activity").toPath(), ACTIVITY.getBytes(StandardCharsets.UTF_8));
        GuestArchive.prepareComponents(base, build);
        Path library = Files.createDirectories(base.root.toPath().resolve("library").resolve(pkg));
        Path main = library.resolve("main.1." + pkg + ".obb");
        Path patch = library.resolve("patch.1." + pkg + ".obb");
        Files.write(main, new byte[]{(byte) value});
        Files.write(patch, new byte[]{(byte) (value + 1)});
        XrGuestLayout layout = new XrGuestLayout(base, pkg);
        Path folder = layout.obb.toPath();
        Path old = folder.resolve("main.1." + pkg + ".obb");
        Path conflict = folder.resolve("patch.1." + pkg + ".obb");
        if (!Files.exists(old)) {
            Files.copy(main, old);
            Files.write(conflict, new byte[]{0});
            try {
                GameStore.expansions(base, build, pkg,
                        new JSONArray().put(main.toString()).put(patch.toString()));
                throw new AssertionError("Accepted conflicting expansion");
            } catch (java.io.IOException expected) {
                check(expected.getMessage().contains("differs"), "unexpected plan error");
                check(Files.readAllBytes(old)[0] == value && Files.readAllBytes(conflict)[0] == 0,
                        "partial migration after conflict");
            }
            Files.delete(conflict);
            System.out.println("PASS rejected conflicting patch before migrating main");
        }
        Path plan = library.resolve("plan.json");
        Files.write(plan, ("{\"package\":\"" + pkg + "\"}").getBytes(StandardCharsets.UTF_8));
        GameStore.expansions(base, build, pkg,
                new JSONArray().put(patch.toString()).put(main.toString()).put(plan.toString()));
        check(Files.readAllLines(build.toPath().resolve("expansions")).equals(
                Arrays.asList(main.toString(), patch.toString())), "expansion order");
        check(Files.size(old) == 0 && Files.size(conflict) == 0, "duplicate OBB retained");
        check(!Files.exists(folder.resolve("plan.json")), "plan.json leaked into guest OBB dir");
        check(Files.isRegularFile(base.getObbDir().toPath().resolve("plan.json")),
                "plan.json missing in host OBB dir");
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

    private static Method findMethod(Class<?> cls, String name, int arity) {
        for (Method m : cls.getMethods()) {
            if (name.equals(m.getName()) && m.getParameterCount() == arity) return m;
        }
        throw new AssertionError("Missing method " + cls.getName() + "." + name + "/" + arity);
    }

    private static Object invokeWithFlags(Object proxy, String name, Object target, int flags, int userId)
            throws Exception {
        Method m = findMethod(proxy.getClass(), name, 3);
        Class<?> flagType = m.getParameterTypes()[1];
        Object boxedFlags = flagType == long.class ? (Object) Long.valueOf(flags) : Integer.valueOf(flags);
        return m.invoke(proxy, target, boxedFlags, Integer.valueOf(userId));
    }

    private static IBinder getServiceBinder(String name) throws Exception {
        Class<?> sm = Class.forName("android.os.ServiceManager");
        return (IBinder) sm.getMethod("getService", String.class).invoke(null, name);
    }

    private static void checkNativeBinderProxies(File root, String pkg, File apk) throws Exception {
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
        guestApp.dataDir = "/data/user/0/" + pkg;
        guestApp.uid = Process.myUid();
        guestApp.metaData = new android.os.Bundle();
        guestApp.metaData.putString("xrdroid.test.meta", "guest-val");
        guestInfo.applicationInfo = guestApp;

        Signature guestSig = new Signature("3082010a");
        guestInfo.signatures = new Signature[]{guestSig};

        ActivityInfo guestAct = new ActivityInfo();
        guestAct.packageName = pkg;
        guestAct.name = ACTIVITY;
        guestAct.applicationInfo = guestApp;
        guestAct.metaData = new android.os.Bundle();
        guestAct.metaData.putString("xrdroid.test.act", "guest-act");
        guestInfo.activities = new ActivityInfo[]{guestAct};

        ProviderInfo guestProv = new ProviderInfo();
        guestProv.packageName = pkg;
        guestProv.name = "androidx.startup.InitializationProvider";
        guestProv.authority = pkg + ".androidx-startup";
        guestProv.applicationInfo = guestApp;
        guestProv.metaData = new android.os.Bundle();
        guestProv.metaData.putString("xrdroid.test.prov", "guest-prov");
        guestInfo.providers = new ProviderInfo[]{guestProv};

        SandboxPackageStore.installForTest(guestInfo, ACTIVITY);
        SandboxBinderBridge.nativeInit(pkg, HOST);
        SandboxBinderBridge.nativeInstallHooks();

        // 1) IPackageManager$Stub$Proxy
        IBinder pmReal = getServiceBinder("package");
        check(pmReal != null, "missing system package binder");
        IBinder pmProxyBinder = SandboxBinderBridge.nativeWrapService(
                "package", "android.content.pm.IPackageManager", pmReal, false);
        Object pmProxy = SandboxBinderBridge.asInterface(
                "android.content.pm.IPackageManager$Stub", pmProxyBinder);
        check(pmProxy != null && !java.lang.reflect.Proxy.isProxyClass(pmProxy.getClass())
                && "android.content.pm.IPackageManager$Stub$Proxy".equals(pmProxy.getClass().getName()),
                "unexpected PM proxy class");

        PackageInfo gp = (PackageInfo) invokeWithFlags(pmProxy, "getPackageInfo", pkg,
                PackageManager.GET_SIGNATURES, 0);
        check(gp != null && pkg.equals(gp.packageName) && "9.8.7".equals(gp.versionName)
                && gp.versionCode == 987 && gp.signatures != null && gp.signatures.length == 1
                && guestSig.equals(gp.signatures[0]), "guest getPackageInfo mismatch");

        ApplicationInfo ga = (ApplicationInfo) invokeWithFlags(pmProxy, "getApplicationInfo", pkg, 0, 0);
        check(ga != null && pkg.equals(ga.packageName) && ("/data/user/0/" + pkg).equals(ga.dataDir),
                "guest getApplicationInfo mismatch");

        ActivityInfo gAct = (ActivityInfo) invokeWithFlags(pmProxy, "getActivityInfo",
                new ComponentName(pkg, ACTIVITY), PackageManager.GET_META_DATA, 0);
        check(gAct != null && ACTIVITY.equals(gAct.name) && gAct.metaData != null
                && "guest-act".equals(gAct.metaData.getString("xrdroid.test.act")),
                "guest getActivityInfo mismatch");

        ProviderInfo gProv = (ProviderInfo) invokeWithFlags(pmProxy, "getProviderInfo",
                new ComponentName(pkg, "androidx.startup.InitializationProvider"),
                PackageManager.GET_META_DATA, 0);
        check(gProv != null && gProv.metaData != null
                && "guest-prov".equals(gProv.metaData.getString("xrdroid.test.prov")),
                "guest getProviderInfo mismatch");

        String installer = (String) findMethod(pmProxy.getClass(), "getInstallerPackageName", 1)
                .invoke(pmProxy, pkg);
        check("com.oculus.ocms".equals(installer), "getInstallerPackageName mismatch: " + installer);

        Method getIsi = null;
        for (Method m : pmProxy.getClass().getMethods()) {
            if ("getInstallSourceInfo".equals(m.getName())) {
                getIsi = m;
                break;
            }
        }
        check(getIsi != null, "missing getInstallSourceInfo");
        Object[] isiArgs = getIsi.getParameterCount() == 1 ? new Object[]{pkg}
                : new Object[]{pkg, Integer.valueOf(0)};
        InstallSourceInfo isi = (InstallSourceInfo) getIsi.invoke(pmProxy, isiArgs);
        check(isi != null && "com.oculus.ocms".equals(isi.getInstallingPackageName()),
                "getInstallSourceInfo mismatch");

        int uid = ((Integer) invokeWithFlags(pmProxy, "getPackageUid", pkg, 0, 0)).intValue();
        check(uid == Process.myUid(), "getPackageUid mismatch");

        int granted = ((Integer) findMethod(pmProxy.getClass(), "checkPermission", 3)
                .invoke(pmProxy, "android.permission.INTERNET", pkg, 0)).intValue();
        int denied = ((Integer) findMethod(pmProxy.getClass(), "checkPermission", 3)
                .invoke(pmProxy, "com.xrdroid.test.DENIED", pkg, 0)).intValue();
        check(granted == PackageManager.PERMISSION_GRANTED && denied == PackageManager.PERMISSION_DENIED,
                "checkPermission mismatch");

        // 2) IAppOpsService$Stub$Proxy (generic signature-driven rewriter test)
        int myUid = Process.myUid();
        String effHost = myUid == 2000 ? "com.android.shell" : HOST;
        SandboxBinderBridge.nativeInit(pkg, effHost);
        IBinder appOpsReal = getServiceBinder("appops");
        check(appOpsReal != null, "missing system appops binder");
        Class<?> appOpsStub = Class.forName("com.android.internal.app.IAppOpsService$Stub");
        Class<?> appOpsIface = Class.forName("com.android.internal.app.IAppOpsService");
        for (java.lang.reflect.Field f : appOpsStub.getDeclaredFields()) {
            if (!java.lang.reflect.Modifier.isStatic(f.getModifiers()) || f.getType() != int.class) continue;
            if (!f.getName().startsWith("TRANSACTION_")) continue;
            f.setAccessible(true);
            String mName = f.getName().substring("TRANSACTION_".length());
            for (Method m : appOpsIface.getDeclaredMethods()) {
                if (mName.equals(m.getName())) {
                    StringBuilder sig = new StringBuilder("(");
                    for (Class<?> pt : m.getParameterTypes()) {
                        if (pt == int.class) sig.append('I');
                        else if (pt == String.class) sig.append("Ljava/lang/String;");
                        else if (pt == boolean.class) sig.append('Z');
                        else sig.append('L').append(pt.getName().replace('.', '/')).append(';');
                    }
                    sig.append(")I");
                    SandboxBinderBridge.nativeRegisterTxSig("com.android.internal.app.IAppOpsService",
                            f.getInt(null), sig.toString());
                    break;
                }
            }
        }
        IBinder appOpsProxyBinder = SandboxBinderBridge.nativeWrapService(
                "appops", "com.android.internal.app.IAppOpsService", appOpsReal, false);
        Object appOpsProxy = SandboxBinderBridge.asInterface(
                "com.android.internal.app.IAppOpsService$Stub", appOpsProxyBinder);
        check(appOpsProxy != null && !java.lang.reflect.Proxy.isProxyClass(appOpsProxy.getClass())
                && "com.android.internal.app.IAppOpsService$Stub$Proxy".equals(appOpsProxy.getClass().getName()),
                "unexpected AppOps proxy class");
        int mode = ((Integer) findMethod(appOpsProxy.getClass(), "checkPackage", 2)
                .invoke(appOpsProxy, Integer.valueOf(myUid), pkg)).intValue();
        check(mode == 0, "proxied checkPackage failed: mode=" + mode);
        int opMode = ((Integer) findMethod(appOpsProxy.getClass(), "checkOperation", 3)
                .invoke(appOpsProxy, Integer.valueOf(3), Integer.valueOf(myUid), pkg)).intValue();
        check(opMode >= 0, "proxied checkOperation failed: " + opMode);

        // 3) Verify WindowSession / ActivityManager / ActivityTaskManager wrap as genuine $Stub$Proxy
        for (String[] spec : new String[][]{
                {"activity", "android.app.IActivityManager", "android.app.IActivityManager$Stub"},
                {"activity_task", "android.app.IActivityTaskManager", "android.app.IActivityTaskManager$Stub"},
        }) {
            IBinder real = getServiceBinder(spec[0]);
            if (real == null) continue;
            IBinder proxy = SandboxBinderBridge.nativeWrapService(spec[0], spec[1], real, false);
            Object iface = SandboxBinderBridge.asInterface(spec[2], proxy);
            check(iface != null && !java.lang.reflect.Proxy.isProxyClass(iface.getClass())
                    && (spec[1] + "$Stub$Proxy").equals(iface.getClass().getName()),
                    "unexpected proxy class for " + spec[0]);
        }

        // Restore host package for any subsequent checks.
        SandboxBinderBridge.nativeInit(pkg, HOST);
        System.out.println("PASS native AIBinder proxies (PM+sig+InstallSource/AppOps-sig-rw/AM/ATM)");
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
        Files.write(selection.toPath(), key.getBytes(StandardCharsets.UTF_8));
        File apk = new File(GameStore.active(base.getFilesDir()), "base.apk");
        ActivityInfo dex = new ActivityInfo();
        dex.name = ACTIVITY;
        Path marker = apk.toPath().resolveSibling("activity");
        Files.write(marker, new byte[]{1});
        GuestArchive.prepareEntry(apk.getParentFile(), dex);
        check(ACTIVITY.equals(new String(Files.readAllBytes(marker), StandardCharsets.UTF_8)), "DEX activity repair");

        FeatureInfo hand = new FeatureInfo();
        hand.name = "oculus.software.handtracking";
        hand.flags = FeatureInfo.FLAG_REQUIRED;
        base.info.reqFeatures = new FeatureInfo[]{hand};
        GuestPlatformInit platform = new GuestPlatformInit();
        check(GuestPlatformInit.needsHandTracking(base.info), "required hand feature");
        check(platform.gameFeatures(base)[0] == hand && base.permissionLookups == 0, "granted hand check");
        base.handGranted = false;
        check(platform.gameFeatures(base)[0] == hand && base.permissionLookups == 1, "hand permission lookup");
        base.info.packageName = HOST;
        check(platform.gameFeatures(base) == null, "host features rejected");
        base.info.packageName = pkg;
        System.out.println("PASS guest XR features and mismatched package rejection");

        int value = GAME.equals(pkg) ? 42 : 99;
        boolean noObb = "apk-only".equals(args[2]);
        if (noObb) Files.deleteIfExists(apk.toPath().resolveSibling("expansions"));
        else prepare(base, apk.getParentFile(), pkg, value);

        System.load(new File(root, "libxrdroid_seccomp.so").getPath());
        SandboxCompat.nativeEnableHiddenApiExemptions();
        SandboxRuntime.installGuestFilter();
        if (GAME.equals(pkg) && "create".equals(args[2])) {
            checkNativeBinderProxies(root, pkg, apk);
        }

        // Pure seccomp-bpf mount: files, external dirs, /proc/self/cmdline, and guest-named OBB markers.
        XrGuestLayout layout = new XrGuestLayout(base, pkg);
        SandboxRuntime.registerSaveDirectory(base.getFilesDir().getPath(), layout.files.getPath());
        SandboxRuntime.registerSaveDirectory(base.getExternalFilesDir(null).getPath(), layout.externalFiles.getPath());
        SandboxRuntime.registerSaveDirectory(base.getExternalCacheDir().getPath(), layout.externalCache.getPath());
        SandboxRuntime.registerPathPrefix("/data/user/0/" + pkg, layout.root.getPath(), false);
        File cmdFile = new File(layout.tmpDir, ".cmdline." + Process.myPid());
        Files.write(cmdFile.toPath(), (pkg + "\0").getBytes(StandardCharsets.UTF_8));
        SandboxRuntime.registerExactFile("/proc/self/cmdline", cmdFile.getPath());
        if (!noObb) {
            Path index = apk.toPath().resolveSibling("expansions");
            for (String p : Files.readAllLines(index)) {
                File src = new File(p);
                SandboxRuntime.registerExpansion(new File(layout.obb, src.getName()).getPath(), p);
            }
        }
        SandboxRuntime.mountArchive(base.getPackageCodePath(), apk.getPath(), new int[0], false);

        // Verify /proc/self/cmdline reports the guest package name!
        byte[] cmdBytes = Files.readAllBytes(new File("/proc/self/cmdline").toPath());
        String cmdStr = new String(cmdBytes, StandardCharsets.UTF_8).replace("\0", "");
        check(pkg.equals(cmdStr), "virtual /proc/self/cmdline mismatch: " + cmdStr);

        // Verify OBB markers contain the real guest-named file with redirected bytes.
        if (!noObb) {
            try (InputStream data = Files.newInputStream(new File(layout.obb, "main.1." + pkg + ".obb").toPath())) {
                check(data.read() == value && data.read() == -1, "seccomp main OBB view");
            }
            try (InputStream data = Files.newInputStream(new File(layout.obb, "patch.1." + pkg + ".obb").toPath())) {
                check(data.read() == value + 1 && data.read() == -1, "seccomp patch OBB view");
            }
        }

        if ("create".equals(args[2])) {
            check(!new File(layout.files, "save").exists(), "cross-game save");
            Files.write(new File(base.getFilesDir(), "save").toPath(), new byte[]{(byte) value});
            Files.write(new File(base.getExternalFilesDir(null), "ext-save").toPath(), new byte[]{(byte) value});
            Files.write(new File(base.getExternalCacheDir(), "ext-cache").toPath(), new byte[]{(byte) value});
            File hostSave = new File(base.getFilesDir(), "save");
            check(Os.access(hostSave.getPath(), OsConstants.R_OK), "faccessat/faccessat2 failed");
            check(Os.statvfs(hostSave.getPath()).f_bsize > 0, "statfs failed");
            Path sym = new File(base.getFilesDir(), "sym").toPath();
            Os.symlink(hostSave.getPath(), sym.toString());
            String target = Files.readSymbolicLink(sym).toString();
            check(hostSave.getPath().equals(target), "readlinkat reverse-translate mismatch: " + target);
            Files.delete(sym);
            File tmpOps = new File(base.getFilesDir(), "tmp-ops");
            File tmpLink = new File(base.getFilesDir(), "tmp-link");
            Files.write(tmpOps.toPath(), new byte[]{1, 2, 3, 4});
            Os.chmod(tmpOps.getPath(), 0600);
            check(tmpOps.setLastModified(1700000000000L), "utimensat failed");
            check(tmpOps.renameTo(tmpLink), "renameat failed");
            check(new File(layout.files, "tmp-link").exists()
                    && !new File(layout.files, "tmp-ops").exists(), "renameat not redirected");
            check(tmpLink.delete(), "cleanup tmp-link");
            System.out.println("PASS seccomp Android 16 path syscalls + cmdline + readlinkat reverse");
        }

        check(Files.readAllBytes(new File(layout.files, "save").toPath())[0] == value, "save restore");
        check(Files.readAllBytes(new File(layout.externalFiles, "ext-save").toPath())[0] == value, "ext save restore");
        check(Files.readAllBytes(new File(layout.externalCache, "ext-cache").toPath())[0] == value, "ext cache restore");
        java.io.FileDescriptor dir = Os.open(base.getFilesDir().getPath(),
                OsConstants.O_RDONLY | OsConstants.O_CLOEXEC, 0);
        try {
            StructStat actual = Os.fstat(dir);
            StructStat expected = Os.stat(layout.files.getPath());
            check(OsConstants.S_ISDIR(actual.st_mode) && actual.st_dev == expected.st_dev
                    && actual.st_ino == expected.st_ino, "directory fd mismatch");
        } finally {
            Os.close(dir);
        }
        String[] listed = base.getFilesDir().list();
        check(listed != null && Arrays.asList(listed).contains("save")
                && !Arrays.asList(listed).contains("virtual"), "save listing");
        System.out.println("PASS packaged Sanbuff sandbox, pkg=" + pkg
                + " " + args[2] + " save=" + value + " pid=" + Process.myPid());
    }
}
