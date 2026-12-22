// SPDX-License-Identifier: GPL-3.0-or-later
package com.vdesk;

/** JNI declaration matching the original ProxyApplyTask signature. */
public final class ProxyApplyTask {
    private ProxyApplyTask() {}

    public static native void nativeZygotePreload();
}
