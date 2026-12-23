// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.*;
import android.os.*;

public class Worker extends ContextWrapper implements ServiceConnection {
    static native boolean start(String root);
    static native int exitState(String root, boolean issue);
    static Worker owner;
    final Handler main = new Handler(Looper.getMainLooper());
    final IBinder value = new Binder();
    final String root;
    XrServiceConnection client;
    int releases;

    Worker(String root) {
        super(null);
        this.root = root;
    }

    @Override public void unbindService(ServiceConnection connection) {
        if (Looper.myLooper() != Looper.getMainLooper() || connection != client || ++releases != 1)
            throw new AssertionError("wrong registration");
    }

    @Override public void onServiceConnected(ComponentName name, IBinder binder) {
        if (binder != value || !"Cache".equals(name.getClassName())) throw new AssertionError();
        issue();
    }

    @Override public void onServiceDisconnected(ComponentName name) { throw new AssertionError(); }

    void issue() {
        int state = exitState(root, true);
        if (state == -1) main.postDelayed(this::issue, 20);
        else if (state != 1) throw new AssertionError("request " + state);
    }

    void check() {
        int state = exitState(root, false);
        if (state == 1 || state == 2 || state == -1) {
            main.postDelayed(this::check, 20);
            return;
        }
        if (state != 3 || releases != 1 ||
                XrServiceConnection.releaseWorker() != 0)
            throw new AssertionError("ack " + state);
        System.out.println("PASS self bind, target Binder, main-thread unbind, ack");
        System.exit(0);
    }

    void run() {
        if (!start(root)) throw new AssertionError("lease");
        client = new XrServiceConnection(this, this, "app", "Cache");
        client.complete(true);
        client.onServiceConnected(new ComponentName("host", "Stub"), value);
        main.post(this::check);
    }

    public static void main(String[] args) {
        System.load(args[0] + "/libworker.so");
        Looper.prepareMainLooper();
        owner = new Worker(args[0]);
        owner.run();
        Looper.loop();
    }
}
