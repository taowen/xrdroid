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
        Path library = Files.createDirectories(base.root.toPath().resolve("library").resolve(pkg));
        Path main = library.resolve("main.1." + pkg + ".obb");
        Path patch = library.resolve("patch.1." + pkg + ".obb");
        Files.write(main, new byte[]{(byte) value});
        Files.write(patch, new byte[]{(byte) (value + 1)});
        Path folder = Files.createDirectories(build.toPath().resolve("obb_view"));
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
        Path extra = library.resolve("dlc.bundle");
        Files.write(plan, ("{\"package\":\"" + pkg + "\"}").getBytes(StandardCharsets.UTF_8));
        Files.write(extra, new byte[]{(byte) (value + 2)});
        GameStore.expansions(base, build, pkg,
                new JSONArray().put(patch.toString()).put(main.toString())
                        .put(extra.toString()).put(plan.toString()));
        check(Files.readAllLines(build.toPath().resolve("expansions")).equals(
                Arrays.asList(main.toString(), patch.toString())), "expansion order");
        check(Files.size(old) == 0 && Files.size(conflict) == 0, "duplicate OBB retained");
        check(Files.isSymbolicLink(folder.resolve("dlc.bundle")), "non-OBB asset not symlinked");
        check(Files.readAllBytes(folder.resolve("dlc.bundle"))[0] == (byte) (value + 2),
                "symlinked non-OBB asset unreadable");
        check(!Files.exists(folder.resolve("plan.json")), "plan.json leaked into guest OBB dir");
        check(Files.isRegularFile(base.getObbDir().toPath().resolve("plan.json")),
                "plan.json missing in host OBB dir");
    }

    private static void checkNativeCache(Path root) throws Exception {
        Path dir = root.resolve("native"), entry = dir.resolve("libtestgame.so");
        ActivityInfo activity = new ActivityInfo();
        activity.name = "android.app.NativeActivity";
        activity.metaData = new android.os.Bundle();
        activity.metaData.putString("android.app.lib_name", "testgame");
        GuestArchive.prepareEntry(dir.toFile(), activity);
        check(!Files.isWritable(entry) && !Files.exists(dir.resolve("entry.so")),
                "unexpected native extraction");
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

    private static byte[] buildSyntheticPlatformElf(String exportName) {
        byte[] elf = new byte[0x800];
        elf[0] = 127; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[4] = 2; elf[5] = 1; // ELF64, little-endian
        putU16Le(elf, 18, 183); // EM_AARCH64
        putU64Le(elf, 40, 0x400L); // e_shoff
        putU16Le(elf, 58, 64); // e_shentsize
        putU16Le(elf, 60, 3);  // NULL, .dynstr, .dynsym
        byte[] dynstr = ("\0" + exportName + "\0").getBytes(StandardCharsets.US_ASCII);
        System.arraycopy(dynstr, 0, elf, 0x100, dynstr.length);
        // .dynsym entry 1: defined GLOBAL FUNC
        putU32Le(elf, 0x200 + 24, 1);
        elf[0x200 + 24 + 4] = (byte) ((1 << 4) | 2); // STB_GLOBAL | STT_FUNC
        putU16Le(elf, 0x200 + 24 + 6, 1); // non-zero shndx
        int shoff = 0x400;
        putSectionHeader(elf, shoff, 1, 0, 3, 2, 0, 0x100, dynstr.length, 0, 0, 1, 0); // SHT_STRTAB
        putSectionHeader(elf, shoff, 2, 0, 11, 2, 0, 0x200, 48, 1, 1, 8, 24); // SHT_DYNSYM
        return elf;
    }

    private static void checkPlatformLoaderPreservation(Base base, Path root) throws Exception {
        Path hostLibDir = Files.createDirectories(root.resolve("host-libs"));
        Path hostPlatform = hostLibDir.resolve("libovrplatformloader.so");
        Files.write(hostPlatform, new byte[]{1, 2, 3, 4});
        for (String adapter : Arrays.asList("libopenxr_loader.so", "libvrapi.so",
                "libvrintegrationloader.so", "libventure_quest_layer.so", "libventure_gles.so")) {
            Files.write(hostLibDir.resolve(adapter), new byte[]{1});
        }
        String previousDir = base.host.nativeLibraryDir;
        base.host.nativeLibraryDir = hostLibDir.toString();
        try {
            checkPlatformRedirects(base, root, hostPlatform);
        } finally {
            base.host.nativeLibraryDir = previousDir;
        }
    }

    private static void checkPlatformRedirects(Base base, Path root, Path hostPlatform) throws Exception {

        // 1) A non-Meta library named libOVRPlatform64_1.so must NOT be redirected.
        Path decoyDir = Files.createDirectories(root.resolve("plat-decoy"));
        byte[] decoyBytes = buildSyntheticPlatformElf("unrelated_export");
        try (java.util.zip.ZipOutputStream zos = new java.util.zip.ZipOutputStream(
                Files.newOutputStream(decoyDir.resolve("base.apk")))) {
            zos.putNextEntry(new java.util.zip.ZipEntry("classes.dex"));
            zos.write(new byte[]{1, 2, 3});
            zos.closeEntry();
            zos.putNextEntry(new java.util.zip.ZipEntry("lib/arm64-v8a/libOVRPlatform64_1.so"));
            zos.write(decoyBytes);
            zos.closeEntry();
        }
        ActivityInfo dex = new ActivityInfo();
        dex.name = ACTIVITY;
        GuestArchive.prepareEntry(decoyDir.toFile(), dex);
        Path decoySo = decoyDir.resolve("libOVRPlatform64_1.so");
        check(Files.isRegularFile(decoySo, java.nio.file.LinkOption.NOFOLLOW_LINKS)
                && Arrays.equals(decoyBytes, Files.readAllBytes(decoySo)),
                "decoy libOVRPlatform64_1.so must remain verbatim");
        check(GuestArchive.linkerRedirects(base, decoyDir.toFile()).isEmpty(),
                "decoy libOVRPlatform64_1.so must not be flagged as platform loader");

        // 2) Real Meta platform loader exporting ovr_PlatformInitializeAndroidAsynchronous
        //    must remain verbatim on disk AND appear in linkerRedirects -> host shim.
        Path realDir = Files.createDirectories(root.resolve("plat-real"));
        byte[] realBytes = buildSyntheticPlatformElf("ovr_PlatformInitializeAndroidAsynchronous");
        try (java.util.zip.ZipOutputStream zos = new java.util.zip.ZipOutputStream(
                Files.newOutputStream(realDir.resolve("base.apk")))) {
            zos.putNextEntry(new java.util.zip.ZipEntry("classes.dex"));
            zos.write(new byte[]{1, 2, 3});
            zos.closeEntry();
            zos.putNextEntry(new java.util.zip.ZipEntry("lib/arm64-v8a/libOVRPlatform64_1.so"));
            zos.write(realBytes);
            zos.closeEntry();
        }
        GuestArchive.prepareEntry(realDir.toFile(), dex);
        GuestArchive.linkAdapters(base, realDir.toFile());
        Path realSo = realDir.resolve("libOVRPlatform64_1.so");
        check(Files.isRegularFile(realSo, java.nio.file.LinkOption.NOFOLLOW_LINKS)
                && !Files.isSymbolicLink(realSo)
                && Arrays.equals(realBytes, Files.readAllBytes(realSo)),
                "bundled platform loader must stay verbatim (never symlinked)");
        java.util.Map<String, String> redirects = GuestArchive.linkerRedirects(base, realDir.toFile());
        check(hostPlatform.toString().equals(redirects.get(realSo.toString())),
                "bundled platform loader missing linker redirect: " + redirects);
        System.out.println("PASS verbatim platform loader preservation + ELF64 linker redirect");
    }

    private static void putU16Le(byte[] b, int off, int value) {
        b[off] = (byte) (value & 0xff);
        b[off + 1] = (byte) ((value >>> 8) & 0xff);
    }

    private static void putU32Le(byte[] b, int off, int value) {
        b[off] = (byte) (value & 0xff);
        b[off + 1] = (byte) ((value >>> 8) & 0xff);
        b[off + 2] = (byte) ((value >>> 16) & 0xff);
        b[off + 3] = (byte) ((value >>> 24) & 0xff);
    }

    private static void putU64Le(byte[] b, int off, long value) {
        putU32Le(b, off, (int) (value & 0xffffffffL));
        putU32Le(b, off + 4, (int) ((value >>> 32) & 0xffffffffL));
    }

    private static int getU32Le(byte[] b, int off) {
        return (b[off] & 0xff)
                | ((b[off + 1] & 0xff) << 8)
                | ((b[off + 2] & 0xff) << 16)
                | ((b[off + 3] & 0xff) << 24);
    }

    private static byte[] buildSyntheticGlowElf(byte[] buildId, int opcode) {
        byte[] elf = new byte[0x20000];
        elf[0] = 127; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[4] = 2; elf[5] = 1; // ELF64, little-endian
        putU16Le(elf, 18, 183); // EM_AARCH64
        putU64Le(elf, 32, 64);  // e_phoff
        putU16Le(elf, 54, 56);  // e_phentsize
        putU16Le(elf, 56, 1);   // e_phnum
        putU32Le(elf, 64, 1);       // p_type = PT_LOAD
        putU64Le(elf, 64 + 8, 0x1e39cL);  // p_offset
        putU64Le(elf, 64 + 16, 0x1f39cL); // p_vaddr
        putU64Le(elf, 64 + 32, 0x1c64L);  // p_filesz
        System.arraycopy(buildId, 0, elf, 0x318, buildId.length);
        putU32Le(elf, 0x1f034, opcode);
        return elf;
    }

    private static void writeGlowTestApk(Path apk, byte[] soBytes) throws Exception {
        try (java.util.zip.ZipOutputStream zos = new java.util.zip.ZipOutputStream(Files.newOutputStream(apk))) {
            zos.putNextEntry(new java.util.zip.ZipEntry("classes.dex"));
            zos.write(new byte[]{1, 2, 3});
            zos.closeEntry();
            zos.putNextEntry(new java.util.zip.ZipEntry("lib/arm64-v8a/libvulkansurface.so"));
            zos.write(soBytes);
            zos.closeEntry();
        }
    }

    private static void checkGlowBufferPatch(Path root) throws Exception {
        byte[] knownBuildId = new byte[]{
                (byte) 0x43, (byte) 0x17, (byte) 0xe3, (byte) 0x87, (byte) 0x43,
                (byte) 0xe7, (byte) 0xc0, (byte) 0x50, (byte) 0x81, (byte) 0x08,
                (byte) 0x5e, (byte) 0x08, (byte) 0xa4, (byte) 0xd6, (byte) 0x86,
                (byte) 0x25, (byte) 0x33, (byte) 0xcb, (byte) 0x3e, (byte) 0x61
        };
        int acquireOp = 0x9400987b;
        int nopOp = 0xd503201f;
        Path dir = Files.createDirectories(root.resolve("glow-patch"));
        Path apk = dir.resolve("base.apk");
        byte[] original = buildSyntheticGlowElf(knownBuildId, acquireOp);
        writeGlowTestApk(apk, original);
        ActivityInfo dex = new ActivityInfo();
        dex.name = ACTIVITY;

        // 1) Patched on extraction and sealed read-only.
        GuestArchive.prepareEntry(dir.toFile(), dex);
        Path so = dir.resolve("libvulkansurface.so");
        check(!Files.isWritable(so), "patched libvulkansurface.so must be read-only");
        byte[] patched = Files.readAllBytes(so);
        check(getU32Le(patched, 0x1f034) == nopOp, "glow acquire not patched to NOP");

        // 2) Patched cache is reused without replacement.
        long inode = Os.stat(so.toString()).st_ino;
        GuestArchive.prepareEntry(dir.toFile(), dex);
        check(Os.stat(so.toString()).st_ino == inode, "patched libvulkansurface.so replaced unnecessarily");

        // 3) Unpatched read-only cached copy is upgraded to patched.
        Files.delete(so);
        Files.write(so, original);
        check(so.toFile().setReadOnly(), "cannot seal unpatched fixture");
        GuestArchive.prepareEntry(dir.toFile(), dex);
        check(getU32Le(Files.readAllBytes(so), 0x1f034) == nopOp, "unpatched cache not upgraded");

        // 4) Non-matching Build ID with no ELF symbols is left untouched.
        Path otherDir = Files.createDirectories(root.resolve("glow-other"));
        byte[] otherBuildId = knownBuildId.clone();
        otherBuildId[0] ^= 1;
        writeGlowTestApk(otherDir.resolve("base.apk"), buildSyntheticGlowElf(otherBuildId, acquireOp));
        GuestArchive.prepareEntry(otherDir.toFile(), dex);
        check(getU32Le(Files.readAllBytes(otherDir.resolve("libvulkansurface.so")), 0x1f034) == acquireOp,
                "unknown build-id was modified");

        // 5) Future Photon build with unknown Build ID matched automatically via ELF64 symbols + PLT.
        Path dynDir = Files.createDirectories(root.resolve("glow-dyn"));
        byte[] dynElf = buildSyntheticDynamicGlowElf(otherBuildId, false);
        int dynPatchOff = 0x1f048; // SendHardwareBufferToNative file off 0x1f034 + 0x14
        int dynOrigBl = getU32Le(dynElf, dynPatchOff);
        check((dynOrigBl & 0xfc000000) == 0x94000000, "bad synthetic BL");
        writeGlowTestApk(dynDir.resolve("base.apk"), dynElf);
        GuestArchive.prepareEntry(dynDir.toFile(), dex);
        Path dynSo = dynDir.resolve("libvulkansurface.so");
        check(getU32Le(Files.readAllBytes(dynSo), dynPatchOff) == nopOp,
                "dynamic ELF symbol glow patch failed");
        long dynInode = Os.stat(dynSo.toString()).st_ino;
        GuestArchive.prepareEntry(dynDir.toFile(), dex);
        check(Os.stat(dynSo.toString()).st_ino == dynInode,
                "dynamically patched libvulkansurface.so replaced unnecessarily");

        // 6) Safe skip when AHardwareBuffer_release is imported (leak fixed upstream).
        Path fixedDir = Files.createDirectories(root.resolve("glow-fixed"));
        byte[] fixedElf = buildSyntheticDynamicGlowElf(otherBuildId, true);
        int fixedOrigBl = getU32Le(fixedElf, dynPatchOff);
        writeGlowTestApk(fixedDir.resolve("base.apk"), fixedElf);
        GuestArchive.prepareEntry(fixedDir.toFile(), dex);
        check(getU32Le(Files.readAllBytes(fixedDir.resolve("libvulkansurface.so")), dynPatchOff) == fixedOrigBl,
                "patched binary that already imports AHardwareBuffer_release");
        System.out.println("PASS Photon libvulkansurface glow buffer lifetime patch (build-id + elf-symbols)");
    }

    private static int encodeBl(long fromVa, long targetVa) {
        long delta = targetVa - fromVa;
        return 0x94000000 | (int) ((delta >> 2) & 0x03ffffffL);
    }

    private static int encodeAdrpX16(long pc, long targetPage) {
        long immPages = (targetPage - (pc & ~0xfffL)) >> 12;
        int imm21 = (int) (immPages & 0x1fffffL);
        return 0x90000010 | ((imm21 & 3) << 29) | (((imm21 >>> 2) & 0x7ffff) << 5);
    }

    private static void putSectionHeader(byte[] elf, int shoff, int idx, int nameOff, int type,
                                         long flags, long addr, long offset, long size,
                                         int link, int info, long align, long entsize) {
        int s = shoff + idx * 64;
        putU32Le(elf, s, nameOff);
        putU32Le(elf, s + 4, type);
        putU64Le(elf, s + 8, flags);
        putU64Le(elf, s + 16, addr);
        putU64Le(elf, s + 24, offset);
        putU64Le(elf, s + 32, size);
        putU32Le(elf, s + 40, link);
        putU32Le(elf, s + 44, info);
        putU64Le(elf, s + 48, align);
        putU64Le(elf, s + 56, entsize);
    }

    private static byte[] buildSyntheticDynamicGlowElf(byte[] buildId, boolean includeRelease) {
        byte[] elf = new byte[0x21000];
        elf[0] = 127; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[4] = 2; elf[5] = 1;
        putU16Le(elf, 18, 183);   // EM_AARCH64
        putU64Le(elf, 32, 64);    // e_phoff
        putU64Le(elf, 40, 0x20800L); // e_shoff
        putU16Le(elf, 54, 56);    // e_phentsize
        putU16Le(elf, 56, 1);     // e_phnum
        putU16Le(elf, 58, 64);    // e_shentsize
        putU16Le(elf, 60, 6);     // e_shnum (NULL, shstrtab, dynstr, dynsym, rela.plt, plt)
        putU16Le(elf, 62, 1);     // e_shstrndx = 1

        // PT_LOAD covering .text + .plt: file 0x1e39c..0x20600 -> VA 0x1f39c..0x21600
        putU32Le(elf, 64, 1);
        putU64Le(elf, 64 + 8, 0x1e39cL);
        putU64Le(elf, 64 + 16, 0x1f39cL);
        putU64Le(elf, 64 + 32, 0x2264L);
        System.arraycopy(buildId, 0, elf, 0x318, buildId.length);

        // 1: .shstrtab at 0x400
        byte[] shstr = "\0.shstrtab\0.dynstr\0.dynsym\0.rela.plt\0.plt\0".getBytes(StandardCharsets.UTF_8);
        System.arraycopy(shstr, 0, elf, 0x400, shstr.length);
        // 2: .dynstr at 0x500
        String sendName = "Java_com_interdime_myplayer_PlayerAPI_SendHardwareBufferToNative";
        String fromName = "AHardwareBuffer_fromHardwareBuffer";
        String acqName = "AHardwareBuffer_acquire";
        String relName = "AHardwareBuffer_release";
        byte[] dynstr = ("\0" + sendName + "\0" + fromName + "\0" + acqName + "\0"
                + (includeRelease ? (relName + "\0") : "")).getBytes(StandardCharsets.UTF_8);
        System.arraycopy(dynstr, 0, elf, 0x500, dynstr.length);
        int sendNameOff = 1;
        int fromNameOff = sendNameOff + sendName.length() + 1;
        int acqNameOff = fromNameOff + fromName.length() + 1;
        int relNameOff = acqNameOff + acqName.length() + 1;

        // 3: .dynsym at 0x700 (5 entries if includeRelease else 4)
        int symCount = includeRelease ? 5 : 4;
        long funcVa = 0x20034L;
        int funcFileOff = 0x1f034;
        long funcSize = 0x40L;
        // [1] SendHardwareBufferToNative
        putU32Le(elf, 0x700 + 24, sendNameOff);
        putU64Le(elf, 0x700 + 24 + 8, funcVa);
        putU64Le(elf, 0x700 + 24 + 16, funcSize);
        // [2] AHardwareBuffer_fromHardwareBuffer
        putU32Le(elf, 0x700 + 48, fromNameOff);
        // [3] AHardwareBuffer_acquire
        putU32Le(elf, 0x700 + 72, acqNameOff);
        if (includeRelease) {
            putU32Le(elf, 0x700 + 96, relNameOff);
        }

        // 4: .rela.plt at 0x900 (2 R_AARCH64_JUMP_SLOT entries)
        long fromGotVa = 0x4b128L;
        long acqGotVa = 0x4b130L;
        putU64Le(elf, 0x900, fromGotVa);
        putU64Le(elf, 0x900 + 8, (2L << 32) | 1026L);
        putU64Le(elf, 0x900 + 24, acqGotVa);
        putU64Le(elf, 0x900 + 24 + 8, (3L << 32) | 1026L);

        // 5: .plt at file 0x1f800 (VA 0x20800), two 16-byte stubs
        long pltVa = 0x20800L;
        int pltFileOff = 0x1f800;
        putU32Le(elf, pltFileOff, encodeAdrpX16(pltVa, fromGotVa & ~0xfffL));
        putU32Le(elf, pltFileOff + 4, 0xf9400211 | ((int) ((fromGotVa & 0xfffL) >> 3) << 10));
        putU32Le(elf, pltFileOff + 16, encodeAdrpX16(pltVa + 16, acqGotVa & ~0xfffL));
        putU32Le(elf, pltFileOff + 20, 0xf9400211 | ((int) ((acqGotVa & 0xfffL) >> 3) << 10));

        // SendHardwareBufferToNative body: cbz x2; mov x1,x2; bl from; cbz x0; mov x21,x0; bl acquire; ret
        putU32Le(elf, funcFileOff + 0x00, 0xb4000102);
        putU32Le(elf, funcFileOff + 0x04, 0xaa0203e1);
        putU32Le(elf, funcFileOff + 0x08, encodeBl(funcVa + 0x08, pltVa));
        putU32Le(elf, funcFileOff + 0x0c, 0xb40000a0);
        putU32Le(elf, funcFileOff + 0x10, 0xaa0003f5);
        putU32Le(elf, funcFileOff + 0x14, encodeBl(funcVa + 0x14, pltVa + 16));
        putU32Le(elf, funcFileOff + 0x18, 0xd65f03c0);

        int shoff = 0x20800;
        putSectionHeader(elf, shoff, 1, 1, 3, 0, 0, 0x400, shstr.length, 0, 0, 1, 0);        // .shstrtab
        putSectionHeader(elf, shoff, 2, 11, 3, 2, 0, 0x500, dynstr.length, 0, 0, 1, 0);      // .dynstr
        putSectionHeader(elf, shoff, 3, 19, 11, 2, 0, 0x700, symCount * 24L, 2, 1, 8, 24);   // .dynsym
        putSectionHeader(elf, shoff, 4, 27, 4, 2, 0, 0x900, 48, 3, 0, 8, 24);                // .rela.plt
        putSectionHeader(elf, shoff, 5, 37, 1, 6, pltVa, pltFileOff, 32, 0, 0, 16, 0);       // .plt
        return elf;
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
        ActivityInfo shortAct = new ActivityInfo();
        shortAct.packageName = pkg;
        shortAct.name = pkg + ".ShortActivity";
        shortAct.applicationInfo = guestApp;
        guestInfo.activities = new ActivityInfo[]{guestAct, shortAct};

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
        ActivityInfo sAct = (ActivityInfo) invokeWithFlags(pmProxy, "getActivityInfo",
                new ComponentName(pkg, ".ShortActivity"), 0, 0);
        check(sAct != null && (pkg + ".ShortActivity").equals(sAct.name),
                "guest shorthand getActivityInfo mismatch");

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
        String[] uidPkgs = (String[]) findMethod(pmProxy.getClass(), "getPackagesForUid", 1)
                .invoke(pmProxy, Integer.valueOf(Process.myUid()));
        check(uidPkgs != null && uidPkgs.length == 1 && pkg.equals(uidPkgs[0]),
                "getPackagesForUid mismatch");
        String uidName = (String) findMethod(pmProxy.getClass(), "getNameForUid", 1)
                .invoke(pmProxy, Integer.valueOf(Process.myUid()));
        check(pkg.equals(uidName), "getNameForUid mismatch: " + uidName);

        // Verify identical remote binder wrapping is deduplicated without exhausting SB_MAX_NODES (128).
        for (int i = 0; i < 150; ++i) {
            IBinder dup = SandboxBinderBridge.nativeWrapService(
                    "package", "android.content.pm.IPackageManager", pmReal, false);
            check(dup != null, "binder wrap exhausted node table at i=" + i);
        }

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

    private static void checkHybridWindows() {
        ManifestXml.ParsedManifest immersive = new ManifestXml.ParsedManifest();
        immersive.vrApplicationMode = "vr_only";
        immersive.requiresHeadtracking = true;
        ManifestXml.ActivityEntry unity = new ManifestXml.ActivityEntry();
        unity.name = "com.unity3d.player.UnityPlayerGameActivity";
        unity.hasLayout = true;
        unity.allCategories.add("com.oculus.intent.category.VR");
        immersive.activities.add(unity);
        check(SandboxHostPolicy.needsVrHost(GAME, unity.name, immersive, true),
                "VR-only Unity launcher with layout must keep its VR host");
        check(SandboxHostPolicy.needsVrWindow(GAME, unity.name, immersive),
                "VR-only Unity launcher with layout needs VR window metadata");
        unity.allCategories.add("com.oculus.intent.category.2D");
        check(!SandboxHostPolicy.needsVrHost(GAME, unity.name, immersive, true),
                "explicit 2D activity must keep its panel");

        ManifestXml.ParsedManifest manifest = new ManifestXml.ParsedManifest();
        ManifestXml.ActivityEntry panel = new ManifestXml.ActivityEntry();
        panel.name = "com.google.android.apps.youtube.vr.activities.YouTubeVrPanel2Activity";
        panel.allCategories.add("com.oculus.intent.category.VR");
        panel.hasLayout = true;
        manifest.activities.add(panel);
        String youtube = "com.google.android.apps.youtube.vr.oculus";
        String playback = "com.google.android.apps.youtube.vr.activities.InternalYouTubeVrActivity";
        String impressInternal = "com.google.android.apps.youtube.vr.activities.impress.InternalYouTubeVrImpressActivity";
        String impress = "com.google.android.apps.youtube.vr.activities.impress.YouTubeVrImpressActivity";
        check(!SandboxHostPolicy.needsVrWindow(youtube, panel.name, manifest), "YouTube panel opened in VR");
        check(SandboxHostPolicy.needsVrWindow(youtube, playback, manifest),
                "private playback activity missing VR window");
        check(SandboxHostPolicy.needsVrWindow(youtube, impressInternal, manifest),
                "Impress internal playback activity missing VR window");
        check(SandboxHostPolicy.needsVrWindow(youtube, impress, manifest),
                "Impress playback activity missing VR window");
        check(!SandboxHostPolicy.needsVrWindow(youtube, "android.app.Settings", manifest), "unrelated activity");
        check(!SandboxHostPolicy.needsVrHost(youtube, panel.name, manifest, false),
                "hybrid panel should stay on 2D host");
        check(SandboxHostPolicy.needsVrHost(youtube, playback, manifest, false),
                "hybrid playback should switch to VR host");
        check(SandboxHostPolicy.needsVrHost(youtube, impressInternal, manifest, false),
                "hybrid Impress internal playback should switch to VR host");
        check(SandboxHostPolicy.needsVrHost(youtube, impress, manifest, false),
                "hybrid Impress playback should switch to VR host");

        ManifestXml.ActivityEntry panelAlias = new ManifestXml.ActivityEntry();
        panelAlias.name = panel.name + "Alias";
        panelAlias.alias = true;
        panelAlias.targetActivity = panel.name;
        panelAlias.allCategories.add("com.oculus.intent.category.VR");
        manifest.activities.add(panelAlias);
        check(!SandboxHostPolicy.needsVrWindow(GAME, panel.name, manifest),
                "explicit layout panel must stay 2D even if alias has VR category");

        ManifestXml.ActivityEntry vrMetaAct = new ManifestXml.ActivityEntry();
        vrMetaAct.name = "com.example.XrFullSpaceActivity";
        vrMetaAct.hasVrMeta = true;
        manifest.activities.add(vrMetaAct);
        check(SandboxHostPolicy.needsVrWindow(GAME, vrMetaAct.name, manifest),
                "non-layout activity with hasVrMeta should route to VR");

        check(!SandboxHostPolicy.needsVrHost(GAME, panel.name, manifest, true),
                "VR app explicit layout activity should use 2D host");
        check(SandboxHostPolicy.needsVrHost(GAME, "com.example.SecondaryActivity", manifest, true),
                "VR app secondary activity should stay on VR host");
        check(!SandboxHostPolicy.needsVrWindow(GAME, panel.name, manifest), "layout panel");
        manifest.activities.remove(panelAlias);
        panel.hasLayout = false;
        check(SandboxHostPolicy.needsVrWindow(GAME, panel.name, manifest), "immersive category");
        panel.allCategories.add("com.oculus.intent.category.2D");
        check(!SandboxHostPolicy.needsVrWindow(GAME, panel.name, manifest), "explicit panel");
        check(!SandboxHostPolicy.needsVrHost(GAME, panel.name, manifest, true),
                "VR app explicit 2D category should use 2D host");

        check(SandboxHostPolicy.isHostTransition(new Intent("com.xrdroid.venture.action.OPEN_GUEST_VR")),
                "OPEN_VR must be recognized as host transition");
        check(SandboxHostPolicy.isHostTransition(new Intent("com.xrdroid.venture.action.OPEN_GUEST_PANEL")),
                "OPEN_PANEL must be recognized as host transition");
        check(!SandboxHostPolicy.isHostTransition(new Intent(Intent.ACTION_MAIN)),
                "ACTION_MAIN must not be a host transition");

        SandboxHostCoordinator.clear();
        try {
            check(SandboxHostCoordinator.isIdle(), "empty lifecycle should be idle");
            SandboxHostCoordinator.beginPendingSwitch(true);
            check(!SandboxHostCoordinator.isIdle(),
                    "pending host switch must keep sandbox alive when stack is empty");
            SandboxHostCoordinator.clear();
            check(SandboxHostCoordinator.isIdle(), "cleared lifecycle should be idle");
        } finally {
            SandboxHostCoordinator.clear();
        }
        System.out.println("PASS hybrid panel and immersive activity routing");
    }

    private static void exercise(String[] args) throws Exception {
        if (Looper.myLooper() == null) Looper.prepareMainLooper();
        com.xrdroid.venture.SandboxSessionTest.run();
        checkHybridWindows();
        File root = new File(args[0]);
        String pkg = args[1];
        if (GAME.equals(pkg) && "create".equals(args[2])) {
            checkNativeCache(root.toPath());
            checkGlowBufferPatch(root.toPath());
            checkPlatformLoaderPreservation(new Base(root, pkg), root.toPath());
        }
        Base base = new Base(root, pkg);
        String key = pkg + "/1-a";
        File selection = new File(base.getFilesDir(), "virtual/active");
        Files.write(selection.toPath(), key.getBytes(StandardCharsets.UTF_8));
        File apk = new File(GameStore.active(base.getFilesDir()), "base.apk");
        ActivityInfo dex = new ActivityInfo();
        dex.name = ACTIVITY;
        GuestArchive.prepareEntry(apk.getParentFile(), dex);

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
        SandboxRuntime.registerExactFile("/proc/thread-self/cmdline", cmdFile.getPath());
        File obbDir = new File(apk.getParentFile(), "obb_view");
        if (!noObb) {
            Path index = apk.toPath().resolveSibling("expansions");
            for (String p : Files.readAllLines(index)) {
                File src = new File(p);
                SandboxRuntime.registerExpansion(new File(obbDir, src.getName()).getPath(), p);
            }
        }
        File linkerDummy = new File(root, "liblinker_redirect_test.so");
        byte[] dummyBytes = "ORIGINAL_APK_BYTES".getBytes(StandardCharsets.US_ASCII);
        File hostSeccompSo = new File(root, "libxrdroid_seccomp.so");
        if ("create".equals(args[2])) {
            Files.write(linkerDummy.toPath(), dummyBytes);
            SandboxRuntime.registerLinkerRedirect(linkerDummy.getPath(), hostSeccompSo.getPath());
        }
        SandboxRuntime.mountVirtualFs();

        if ("create".equals(args[2])) {
            byte[] seenBytes = Files.readAllBytes(linkerDummy.toPath());
            StructStat seenStat = Os.stat(linkerDummy.getPath());
            check(Arrays.equals(dummyBytes, seenBytes) && seenStat.st_size == dummyBytes.length,
                    "linker redirect leaked to libc file view");
            System.load(linkerDummy.getPath());
            System.out.println("PASS linker64-only seccomp redirect kept guest file view verbatim");
        }

        // Verify /proc/self/cmdline and /proc/thread-self/cmdline report the guest package name!
        byte[] cmdBytes = Files.readAllBytes(new File("/proc/self/cmdline").toPath());
        String cmdStr = new String(cmdBytes, StandardCharsets.UTF_8).replace("\0", "");
        check(pkg.equals(cmdStr), "virtual /proc/self/cmdline mismatch: " + cmdStr);
        byte[] threadCmdBytes = Files.readAllBytes(new File("/proc/thread-self/cmdline").toPath());
        String threadCmdStr = new String(threadCmdBytes, StandardCharsets.UTF_8).replace("\0", "");
        check(pkg.equals(threadCmdStr), "virtual /proc/thread-self/cmdline mismatch: " + threadCmdStr);

        // Verify OBB markers contain the real guest-named file with redirected bytes.
        if (!noObb) {
            try (InputStream data = Files.newInputStream(new File(obbDir, "main.1." + pkg + ".obb").toPath())) {
                check(data.read() == value && data.read() == -1, "seccomp main OBB view");
            }
            try (InputStream data = Files.newInputStream(new File(obbDir, "patch.1." + pkg + ".obb").toPath())) {
                check(data.read() == value + 1 && data.read() == -1, "seccomp patch OBB view");
            }
            try (InputStream data = Files.newInputStream(new File(obbDir, "dlc.bundle").toPath())) {
                check(data.read() == value + 2 && data.read() == -1, "seccomp dlc.bundle symlink view");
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
            // The virtual package advertises /data/user/0/<pkg>, not the fixture root.
            check(("/data/user/0/" + pkg + "/files/save").equals(target),
                    "readlinkat reverse-translate mismatch: " + target);
            check(Files.isSameFile(hostSave.toPath(), new File(target).toPath()),
                    "virtual link target does not resolve to the saved file");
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
