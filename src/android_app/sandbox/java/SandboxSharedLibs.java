// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.SharedLibraryInfo;
import android.content.pm.VersionedPackage;
import android.util.Log;
import java.io.File;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;

/**
 * Resolves guest {@code <uses-library>} entries into {@link ApplicationInfo#sharedLibraryInfos}
 * and {@link ApplicationInfo#sharedLibraryFiles}, and copies host ABI fields to match
 * sanbuff-cpp's vdesk_pkg_loader.c (FUN_00285db8) so Android's LoadedApk builds a real
 * PathClassLoader with the right shared library loaders.
 */
final class SandboxSharedLibs {
    private static final String TAG = "XRdroid";
    private static final String[] FRAMEWORK_ROOTS = {
        "/system/framework/",
        "/system_ext/framework/",
        "/product/framework/",
        "/vendor/framework/"
    };

    private SandboxSharedLibs() {}

    private static final class Result {
        final List<String> jarPaths;
        final List<SharedLibraryInfo> infos;

        Result(List<String> jarPaths, List<SharedLibraryInfo> infos) {
            this.jarPaths = jarPaths;
            this.infos = infos;
        }
    }

    static List<String> apply(Context host, ApplicationInfo ai, ManifestXml.ParsedManifest parsed) {
        ApplicationInfo hostAi = host.getApplicationInfo();
        copyAbiFields(hostAi, ai);

        Result shared = resolve(host, parsed, ai);
        if (!shared.jarPaths.isEmpty()) {
            Log.i(TAG, "Resolved guest <uses-library> jars=" + shared.jarPaths
                    + " infos=" + shared.infos.size());
        }
        // Always set a non-null sharedLibraryInfos list so Android 16's LoadedApk
        // uses the API 29+ sharedLibraryInfos path instead of dumping sharedLibraryFiles
        // into legacy zipPaths.
        try {
            Field f = ApplicationInfo.class.getDeclaredField("sharedLibraryInfos");
            f.setAccessible(true);
            f.set(ai, shared.infos.isEmpty() ? Collections.emptyList() : shared.infos);
        } catch (Throwable t) {
            Log.w(TAG, "Could not set ApplicationInfo.sharedLibraryInfos: " + t.getMessage());
        }

        // Expose resolved <uses-library> JARs and Venture's APK assets
        // (e.g. openxr/1/api_layers/implicit.d/venture_quest_layer.json) at lowest
        // priority inside the guest's AssetManager while guest assets always win.
        LinkedHashSet<String> mergedLibs = new LinkedHashSet<>();
        if (ai.sharedLibraryFiles != null) {
            for (String s : ai.sharedLibraryFiles) {
                if (s != null && !s.isEmpty()) mergedLibs.add(s);
            }
        }
        mergedLibs.addAll(shared.jarPaths);
        String hostApk = hostAi.sourceDir;
        if (hostApk != null && !hostApk.isEmpty()) {
            mergedLibs.add(hostApk);
        }
        if (!mergedLibs.isEmpty()) {
            ai.sharedLibraryFiles = mergedLibs.toArray(new String[0]);
        }
        return shared.jarPaths;
    }

    private static void copyAbiFields(ApplicationInfo src, ApplicationInfo dst) {
        copyStringField(src, dst, "primaryCpuAbi");
        copyStringField(src, dst, "secondaryCpuAbi");
    }

    private static void copyStringField(Object src, Object dst, String fieldName) {
        try {
            Field f = ApplicationInfo.class.getDeclaredField(fieldName);
            f.setAccessible(true);
            Object v = f.get(src);
            if (v instanceof String) f.set(dst, v);
        } catch (Throwable ignored) {
        }
    }

    private static SharedLibraryInfo newSharedLibraryInfo(String name, String jarPath) {
        List<String> codePaths = Collections.singletonList(jarPath);
        List<VersionedPackage> deps = Collections.emptyList();
        List<SharedLibraryInfo> optDeps = Collections.emptyList();
        try {
            // Android 13-16 (trailing boolean isNative).
            Constructor<SharedLibraryInfo> ctor = SharedLibraryInfo.class.getDeclaredConstructor(
                    String.class, String.class, List.class, String.class,
                    long.class, int.class, VersionedPackage.class,
                    List.class, List.class, boolean.class);
            ctor.setAccessible(true);
            return ctor.newInstance(jarPath, null, codePaths, name,
                    0L, SharedLibraryInfo.TYPE_BUILTIN, null, deps, optDeps, false);
        } catch (NoSuchMethodException ignored) {
            // Fallback to Android 10-12 signature below.
        } catch (Throwable t) {
            Log.w(TAG, "SharedLibraryInfo(10-param) failed for " + name + ": " + t.getMessage());
            return null;
        }
        try {
            Constructor<SharedLibraryInfo> ctor = SharedLibraryInfo.class.getDeclaredConstructor(
                    String.class, String.class, List.class, String.class,
                    long.class, int.class, VersionedPackage.class,
                    List.class, List.class);
            ctor.setAccessible(true);
            return ctor.newInstance(jarPath, null, codePaths, name,
                    0L, SharedLibraryInfo.TYPE_BUILTIN, null, deps, optDeps);
        } catch (Throwable t) {
            Log.w(TAG, "SharedLibraryInfo(9-param) failed for " + name + ": " + t.getMessage());
            return null;
        }
    }

    private static Result resolve(Context host, ManifestXml.ParsedManifest parsed,
                                  ApplicationInfo ai) {
        LinkedHashSet<String> requested = new LinkedHashSet<>();
        if (parsed != null) requested.addAll(parsed.usesLibraries);
        if (ai.targetSdkVersion > 0 && ai.targetSdkVersion < 28) {
            requested.add("org.apache.http.legacy");
        }
        if (requested.isEmpty()) {
            return new Result(Collections.emptyList(), Collections.emptyList());
        }

        Map<String, SharedLibraryInfo> sysInfoMap = new HashMap<>();
        Map<String, List<String>> sysPathsMap = new HashMap<>();
        try {
            List<SharedLibraryInfo> libs = host.getPackageManager().getSharedLibraries(0);
            if (libs != null) {
                Method getPath = null;
                Method getAllPaths = null;
                try {
                    getPath = SharedLibraryInfo.class.getMethod("getPath");
                } catch (Throwable ignored) {
                }
                try {
                    getAllPaths = SharedLibraryInfo.class.getMethod("getAllCodePaths");
                } catch (Throwable ignored) {
                }
                for (SharedLibraryInfo sli : libs) {
                    if (sli == null || sli.getName() == null) continue;
                    List<String> paths = new ArrayList<>();
                    if (getPath != null) {
                        try {
                            Object p = getPath.invoke(sli);
                            if (p instanceof String && !((String) p).isEmpty()) paths.add((String) p);
                        } catch (Throwable ignored) {
                        }
                    }
                    if (getAllPaths != null) {
                        try {
                            Object ap = getAllPaths.invoke(sli);
                            if (ap instanceof List<?>) {
                                for (Object item : (List<?>) ap) {
                                    if (item instanceof String && !((String) item).isEmpty()) {
                                        paths.add((String) item);
                                    }
                                }
                            }
                        } catch (Throwable ignored) {
                        }
                    }
                    if (!paths.isEmpty()) {
                        sysInfoMap.put(sli.getName(), sli);
                        sysPathsMap.put(sli.getName(), paths);
                    }
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "getSharedLibraries fallback: " + t.getMessage());
        }

        LinkedHashSet<String> resolvedPaths = new LinkedHashSet<>();
        List<SharedLibraryInfo> resolvedInfos = new ArrayList<>();
        for (String name : requested) {
            boolean found = false;
            List<String> fromPm = sysPathsMap.get(name);
            if (fromPm != null) {
                for (String p : fromPm) {
                    if (!p.endsWith(".jar") && !p.endsWith(".apk")) continue;
                    File f = new File(p);
                    if (f.isFile() && f.canRead()) {
                        resolvedPaths.add(p);
                        found = true;
                    }
                }
                if (found) {
                    SharedLibraryInfo sli = sysInfoMap.get(name);
                    if (sli != null) resolvedInfos.add(sli);
                }
            }
            if (!found) {
                for (String root : FRAMEWORK_ROOTS) {
                    File f = new File(root + name + ".jar");
                    if (f.isFile() && f.canRead()) {
                        resolvedPaths.add(f.getPath());
                        SharedLibraryInfo sli = newSharedLibraryInfo(name, f.getPath());
                        if (sli != null) resolvedInfos.add(sli);
                        break;
                    }
                }
            }
        }
        return new Result(
                resolvedPaths.isEmpty() ? Collections.emptyList() : new ArrayList<>(resolvedPaths),
                resolvedInfos.isEmpty() ? Collections.emptyList() : resolvedInfos);
    }
}
