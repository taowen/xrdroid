// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.fixture;

import android.content.ContentProviderClient;
import android.content.Context;
import android.os.*;
import java.lang.reflect.Field;
import java.util.Map;

/** Observe the failing worker before its queued process retirement. */
final class ProviderFailure {
    private static final String KEY = "com.xrdroid.fixture.providerRollback";

    static void request(Bundle reply) {
        if (!"pending".equals(System.getProperty(KEY))) return;
        reply.putParcelable(KEY, new ResultReceiver(null) {
            @Override protected void onReceiveResult(int code, Bundle data) {
                System.setProperty(KEY, data.getString("state"));
            }
        });
    }

    private static Object field(Object owner, String name) throws ReflectiveOperationException {
        Field field = owner.getClass().getDeclaredField(name);
        field.setAccessible(true);
        return field.get(owner);
    }

    static void check(Context worker) {
        String authority = "com.xrdroid.fixture.primary";
        ResultReceiver observer;
        IBinder binder;
        try (ContentProviderClient client = worker.getContentResolver()
                .acquireUnstableContentProviderClient(authority)) {
            if (client == null) return;
            Bundle reply = client.call("owner", null, null);
            reply.setClassLoader(worker.getClassLoader());
            observer = reply.getParcelable(KEY);
            if (reply.getInt("pid") == android.os.Process.myPid() || !reply.getBoolean("application"))
                throw new AssertionError("wrong primary owner");
            binder = ((IInterface) field(client, "mContentProvider")).asBinder();
            Object thread = Class.forName("android.app.ActivityThread")
                    .getMethod("currentActivityThread").invoke(null);
            Map<?, ?> providers = (Map<?, ?>) field(thread, "mProviderMap");
            Map<?, ?> references = (Map<?, ?>) field(thread, "mProviderRefCountMap");
            Object record;
            synchronized (providers) {
                record = field(references.get(binder), "client");
                if (!providers.containsValue(record)) throw new AssertionError("no imported record");
            }
            Object holder = field(record, "mHolder");
            android.content.pm.ProviderInfo info = (android.content.pm.ProviderInfo) field(holder, "info");
            String process = reply.getString("process");
            if (process == null || !process.equals(info.applicationInfo.processName)
                    || !authority.equals(info.authority) || !process.equals(info.processName)
                    || ((IInterface) field(holder, "provider")).asBinder() != binder)
                throw new AssertionError("provider metadata owner " + info.applicationInfo.processName
                        + " expected " + process);
            android.util.Log.i("XrServiceProbe", "Provider holder owner=" + process);
            if (observer == null) return;
            new Handler(Looper.getMainLooper()).post(() -> {
                Bundle result = new Bundle();
                synchronized (providers) {
                    result.putString("state", providers.containsValue(record) ? "authority retained"
                            : references.containsKey(binder) ? "binder retained" : "removed");
                }
                observer.send(0, result);
            });
        } catch (ReflectiveOperationException | RemoteException error) {
            throw new IllegalStateException(error);
        }
        throw new IllegalStateException("fixture abort after provider import");
    }
}
