// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.pm.ComponentInfo;
import android.content.pm.PackageManager;

/** Keep framework objects on the Java side. Only their immutable keys cross JNI. */
class XrComponents<T extends ComponentInfo> {
    enum Kind { ACTIVITY, RECEIVER, SERVICE, PROVIDER }
    private final Kind kind;
    final T[] entries;

    XrComponents(Kind kind, T[] entries) {
        this.kind = kind;
        this.entries = entries;
        int count = entries == null ? 0 : entries.length;
        String[] names = new String[count];
        boolean[] enabled = new boolean[count];
        for (int i = 0; i < count; i++) {
            names[i] = entries[i].name;
            enabled[i] = entries[i].enabled;
        }
        XrRuntime.publishComponents(kind.ordinal(), names, enabled);
    }

    final T declared(String name) { return lookup(name, 0); }

    final T lookup(String name, long flags) {
        if (name == null || (flags & PackageManager.MATCH_SYSTEM_ONLY) != 0) return null;
        int index = XrRuntime.componentIndex(kind.ordinal(), name,
                (flags & PackageManager.MATCH_DISABLED_COMPONENTS) != 0);
        return index < 0 ? null : entries[index];
    }
}
