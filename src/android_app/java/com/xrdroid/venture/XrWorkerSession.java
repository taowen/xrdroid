// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.os.Bundle;
import android.os.IBinder;
import android.os.Binder;
import android.os.ResultReceiver;
import android.os.RemoteException;
import java.util.HashMap;
import java.util.Map;

/** Session-scoped Binder channel between the guest process and its component workers. */
final class XrWorkerSession {
    private final Context host;
    private final String session;
    private final IBinder owner = new Binder();
    // Keep the remote Binder alive for the lifetime of its death notification.
    private IBinder coordinator;
    private final Map<IBinder, ResultReceiver> workers = new HashMap<>();
    private boolean stopping;

    final boolean isWorker;

    XrWorkerSession(Context host, String session) {
        this.host = host;
        this.session = session;
        isWorker = XrProcesses.workerIndex(android.app.Application.getProcessName()) >= 0;
    }

    void joinWorker(XrServices services) {
        if (!isWorker) return;
        Bundle args = new Bundle();
        args.putBinder("worker", owner);
        ResultReceiver callback = new ResultReceiver(null) {
            @Override protected void onReceiveResult(int code, Bundle data) {
                if (!services.beginClose()) return;
                new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                    services.disconnect();
                    request("drained", null);
                });
            }
        };
        // ContentProvider.call() unmarshals using the framework class loader.
        // Send a platform ResultReceiver carrying only the local callback binder.
        android.os.Parcel parcel = android.os.Parcel.obtain();
        try {
            callback.writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            args.putParcelable("close", ResultReceiver.CREATOR.createFromParcel(parcel));
        } finally { parcel.recycle(); }
        request("join", null, args);
    }

    private void join(IBinder worker, ResultReceiver close) {
        if (worker == null || close == null) throw new IllegalArgumentException("Invalid worker registration");
        synchronized (workers) {
            if (!stopping) {
                workers.put(worker, close);
                try { worker.linkToDeath(() -> drained(worker), 0); }
                catch (RemoteException e) { workers.remove(worker); }
                return;
            }
        }
        close.send(0, null);
    }

    private void drained(IBinder worker) {
        synchronized (workers) { workers.remove(worker); }
    }

    void closeWorkers() {
        java.util.List<ResultReceiver> closing;
        synchronized (workers) {
            stopping = true;
            closing = new java.util.ArrayList<>(workers.values());
        }
        for (ResultReceiver worker : closing) worker.send(0, null);
    }

    boolean waitingForWorkers() {
        synchronized (workers) { return stopping && !workers.isEmpty(); }
    }

    // Only the main guest process writes the slot table. Binder calls in a
    // worker cannot use a stale SharedPreferences snapshot.
    String request(String method, String name) {
        return request(method, name, new Bundle());
    }

    private String request(String method, String name, Bundle args) {
        args.putString("name", name);
        if ("drained".equals(method)) args.putBinder("worker", owner);
        Bundle reply = host.getContentResolver().call(XrComponentFactory.STARTUP, method, session, args);
        if (reply == null) throw new IllegalStateException("Private session unavailable");
        if ("join".equals(method)) {
            coordinator = reply.getBinder("owner");
            try {
                coordinator.linkToDeath(() -> android.os.Process.killProcess(android.os.Process.myPid()), 0);
            } catch (RemoteException e) { throw new IllegalStateException("Private session closed", e); }
        }
        return reply.getString("value");
    }

    Bundle dispatch(String method, String id, Bundle args, XrGuestContext context, XrComponentSlots slots) {
        if (isWorker || !session.equals(id) || args == null) return null;
        String name = args.getString("name");
        String value;
        switch (method) {
            case "join": join(args.getBinder("worker"), args.getParcelable("close")); value = null; break;
            case "drained": drained(args.getBinder("worker")); value = null; break;
            case "assigned": value = slots.assigned(name); break;
            case "target": value = slots.target(name); break;
            case "activity": value = slots.activity(XrComponentFactory.declaredActivity(name)); break;
            case "service": value = context.services.allocate(name); break;
            default: return null;
        }
        Bundle reply = new Bundle();
        reply.putBinder("owner", owner);
        reply.putString("value", value);
        return reply;
    }
}
