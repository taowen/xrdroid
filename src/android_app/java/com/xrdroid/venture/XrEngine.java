// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

/** Thin Java facade over the ported Sanbuff native engine surface
 * (com.sanbuff.virtual.VApp). Native method names and signatures stay aligned
 * with the original libnative exports. */
final class XrEngine {
    private static boolean initialized;

    static synchronized void initialize() {
        if (initialized) return;
        try {
            com.sanbuff.virtual.VApp.nativeExc(0, null, null, null);
            android.util.Log.i("XrGame", "Native engine port initialized");
        } catch (RuntimeException | LinkageError error) {
            android.util.Log.w("XrGame", "Native engine unavailable", error);
        }
        initialized = true;
    }

    static Object nativeExc(int code, Object a, Object b, Object c) {
        return com.sanbuff.virtual.VApp.nativeExc(code, a, b, c);
    }

    static boolean nativePrepareDirs(String directory) {
        return com.sanbuff.virtual.VApp.nativePrepareDirs(directory);
    }

    static int nativeAllocateActIdx(String group, String component) {
        return com.sanbuff.virtual.VApp.nativeAllocateActIdx(group, component);
    }

    static void nativeStubDisplay(int display) {
        com.sanbuff.virtual.VApp.nativeStubDisplay(display);
    }

    static int nativeFloatDialogMode() {
        return com.sanbuff.virtual.VApp.nativeFloatDialogMode();
    }

    static void nativeSetFloatDialogMode(int mode) {
        com.sanbuff.virtual.VApp.nativeSetFloatDialogMode(mode);
    }

    static void nativeSetFloatTopOffset(int top) {
        com.sanbuff.virtual.VApp.nativeSetFloatTopOffset(top);
    }

    static void nativeSetFloatWindowMetrics(int width, int height) {
        com.sanbuff.virtual.VApp.nativeSetFloatWindowMetrics(width, height);
    }

    static void nativeStubReentry() {
        com.sanbuff.virtual.VApp.nativeStubReentry();
    }
}
