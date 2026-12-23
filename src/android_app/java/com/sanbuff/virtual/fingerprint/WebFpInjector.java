// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.virtual.fingerprint;

import com.sanbuff.virtual.VApp;

/** Read-only profile preview. No WebView or script execution. */
public final class WebFpInjector {
    private WebFpInjector() {}

    private static String scriptFor(String id) {
        Object value = VApp.nativeExc(VApp.NC_PROFILE_WEBJS, id, null, null);
        return value instanceof String ? (String) value : null;
    }

    public static boolean hasScript(String id) {
        String script = scriptFor(id);
        return script != null && !script.isEmpty();
    }
}
