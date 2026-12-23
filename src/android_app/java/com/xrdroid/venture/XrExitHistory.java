// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.os.Build;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Method;
import java.util.Collections;
import java.util.List;

/** Keep a guest from reading traces of other applications sharing this UID. */
final class XrExitHistory {
    private final Method query;
    private final Constructor<?> slice;

    XrExitHistory(Class<?> api) {
        // Service publication is needed on API 29 too. The optional exit
        // history API must not determine whether the observer can be installed.
        Method history = null;
        Constructor<?> result = null;
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                Method method = api.getMethod("getHistoricalProcessExitReasons",
                        String.class, int.class, int.class, int.class);
                if ("android.content.pm.ParceledListSlice".equals(method.getReturnType().getName())) {
                    result = method.getReturnType().getConstructor(List.class);
                    history = method;
                }
            } catch (ReflectiveOperationException | SecurityException | LinkageError e) {
                Log.w("XrGame", "Exit history method unavailable", e);
            }
        }
        query = history;
        slice = result;
    }

    boolean matches(Method method, Object[] args, String guest, String host) {
        if (!method.equals(query)) return false;
        Object pkg = args[0];
        return pkg == null || guest.equals(pkg) || host.equals(pkg);
    }

    Object empty() throws ReflectiveOperationException {
        return slice.newInstance(Collections.emptyList());
    }
}
