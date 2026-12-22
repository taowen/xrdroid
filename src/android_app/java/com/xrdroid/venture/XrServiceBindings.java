// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import java.util.HashMap;

/** Per-ServiceSlot adapter for Android Intent.filterEquals and Binder identity.
 * Each routed client has a unique outer Intent so Android cannot reuse a
 * destroyed target's Binder while sibling services keep the worker alive. */
public final class XrServiceBindings {
    private static final class Filter {
        final IBinder binder;
        int clients;
        boolean rebind;

        Filter(IBinder binder) { this.binder = binder; }
    }

    private final HashMap<Intent.FilterComparison, Filter> filters = new HashMap<>();

    IBinder bind(Service service, Intent original) {
        Intent.FilterComparison key = new Intent.FilterComparison(original.cloneFilter());
        Filter filter = filters.get(key);
        if (filter == null) {
            filter = new Filter(service.onBind(original));
            filters.put(key, filter);
        } else if (filter.clients == 0 && filter.rebind) {
            service.onRebind(original);
            android.util.Log.i("XrGame", "Service rebound " + service.getClass().getName());
            filter.rebind = false;
        }
        filter.clients++;
        return filter.binder;
    }

    void unbind(Service service, Intent original) {
        Filter filter = filters.get(new Intent.FilterComparison(original));
        if (filter == null || filter.clients == 0)
            throw new IllegalStateException("No binding for this service intent");
        if (--filter.clients == 0) filter.rebind = service.onUnbind(original);
    }
}
