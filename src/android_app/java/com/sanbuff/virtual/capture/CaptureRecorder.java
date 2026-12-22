// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.virtual.capture;

/** JNI declaration matching the original CaptureRecorder signature. */
public final class CaptureRecorder {
    private CaptureRecorder() {}

    public static native long nativeWaitNotify(String path, long generation, int timeoutMs);
}
