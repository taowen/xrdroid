// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.pm.ServiceInfo;
import java.util.HashMap;
import java.util.Map;

/** Android can recreate a task or restart a Service without its original Intent.
 * Persist each first-use assignment until the library starts a new session. */
final class XrComponentSlots {
    static final String ACTIVITY = "com.xrdroid.venture.XrChildActivity";
    static final String SERVICE = "com.xrdroid.venture.XrService";
    private final Map<String, String> slots = new HashMap<>();
    // Allocations are append-only within a session. Avoid a quadratic scan
    // of SharedPreferences for guests that start many different components.
    private final Map<String, Integer> next = new HashMap<>();
    private final SharedPreferences store;
    final XrWorkerSession workers;

    XrComponentSlots(Context host, String session) {
        workers = new XrWorkerSession(host, session);
        if (workers.isWorker) {
            store = null;
            return;
        }
        store = host.getSharedPreferences("xr-activity-slots", Context.MODE_PRIVATE);
        if (!session.equals(store.getString("session", null))) {
            if (!store.edit().clear().putString("session", session).commit())
                throw new IllegalStateException("Cannot initialize component slots");
            return;
        }
        for (Map.Entry<String, ?> item : store.getAll().entrySet()) {
            String slot = item.getKey();
            if ((slot.startsWith(ACTIVITY) || slot.startsWith(SERVICE)) && item.getValue() instanceof String)
                slots.put((String) item.getValue(), slot);
        }
    }

    String activity(ActivityInfo info) {
        if (workers.isWorker) return workers.request("activity", info.name);
        int mode = info.launchMode;
        if (mode < 0 || mode >= XrSlots.ACTIVITIES.length)
            throw new ActivityNotFoundException("Unknown launch mode for " + info.name);
        String slot = assign(info.name, ACTIVITY + mode + "_", XrSlots.ACTIVITIES[mode]);
        if (slot == null) throw new ActivityNotFoundException("No private activity slot for " + info.name + " mode=" + mode);
        return slot;
    }

    String service(ServiceInfo info, int worker) {
        if (workers.isWorker) return workers.request("service", info.name);
        boolean stop = (info.flags & ServiceInfo.FLAG_STOP_WITH_TASK) != 0;
        String prefix = SERVICE + (stop ? "Task" : "App");
        if (worker >= 0) prefix += "W" + worker + "_";
        String slot = assign(info.name, prefix, worker < 0 ? XrSlots.SERVICES_PER_POLICY : XrSlots.WORKER_SERVICES);
        if (slot == null) throw new IllegalStateException("Private service capacity reached for " + info.name);
        return slot;
    }

    private synchronized String assign(String name, String prefix, int capacity) {
        String existing = slots.get(name);
        if (existing != null) {
            if (!existing.startsWith(prefix)) throw new IllegalStateException("Component policy changed for " + name);
            return existing;
        }
        for (int i = next.getOrDefault(prefix, 0); i < capacity; i++) {
            String slot = prefix + i;
            if (store.contains(slot)) continue;
            if (!store.edit().putString(slot, name).commit())
                throw new IllegalStateException("Cannot persist slot for " + name);
            next.put(prefix, i + 1);
            slots.put(name, slot);
            return slot;
        }
        return null;
    }

    synchronized String assigned(String name) { return workers.isWorker ? workers.request("assigned", name) : slots.get(name); }
    String target(String slot) { return workers.isWorker ? workers.request("target", slot) : store.getString(slot, null); }
}
