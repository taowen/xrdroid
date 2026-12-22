// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.virtual.capture;

/** JNI declarations matching the original CaptureDecoder signatures. */
public final class CaptureDecoder {
    private CaptureDecoder() {}

    private static native long nativeNew();
    private static native void nativeFree(long handle);
    private static native byte[] nativeFeed(long handle, long session, int kind, byte[] data, long length);
}
