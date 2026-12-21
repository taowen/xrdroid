// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.*;
import android.content.pm.*;
import android.os.*;
import java.io.File;
import java.util.UUID;
import java.util.function.BiConsumer;

/** A connection owns one result. Closing it invalidates every pending callback. */
final class XrInspection implements ServiceConnection {
    static final class Entry {
        final String name, implementation, matchedCategory;
        final boolean panel;
        Entry(String name, String implementation, String matchedCategory, boolean panel) {
            this.name = name;
            this.implementation = implementation;
            this.matchedCategory = matchedCategory;
            this.panel = panel;
        }
    }

    private final Context host;
    private final PackageInfo game;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final BiConsumer<Entry, String> done;
    private boolean bound;

    XrInspection(Context host, PackageInfo game, BiConsumer<Entry, String> done) {
        this.host = host;
        this.game = game;
        this.done = done;
    }

    void start() {
        try {
            bound = host.bindIsolatedService(new Intent(host, XrInspector.class), Context.BIND_AUTO_CREATE,
                    UUID.randomUUID().toString().replace("-", ""), host.getMainExecutor(), this);
            if (!bound) done.accept(null, "无法启动隔离进程");
            else handler.postDelayed(() -> finish("检查超时"), 30000);
        } catch (RuntimeException e) { done.accept(null, e.toString()); }
    }

    void close() {
        if (!bound) return;
        bound = false;
        handler.removeCallbacksAndMessages(null);
        host.unbindService(this);
    }

    private void finish(String result) { finish(null, result); }

    private void finish(Entry entry, String result) {
        if (!bound) return;
        close();
        done.accept(entry, result);
    }

    @Override public void onServiceDisconnected(ComponentName name) { finish("检查进程已退出"); }
    @Override public void onBindingDied(ComponentName name) { finish("检查服务已断开"); }
    @Override public void onNullBinding(ComponentName name) { finish("检查服务不可用"); }

    @Override public void onServiceConnected(ComponentName serviceName, IBinder service) {
        if (!bound) return;
        try (ParcelFileDescriptor apk = ParcelFileDescriptor.open(new File(game.applicationInfo.sourceDir),
                ParcelFileDescriptor.MODE_READ_ONLY)) {
            Message msg = Message.obtain();
            msg.getData().putParcelable("apk", apk);
            msg.getData().putParcelable("configuration", host.getResources().getConfiguration());
            msg.replyTo = new Messenger(new Handler(host.getMainLooper(), result -> {
                String error = result.getData().getString("error");
                String name = result.getData().getString("component");
                String implementation = result.getData().getString("implementation");
                String category = result.getData().getString("matchedCategory");
                if (error != null || name == null || implementation == null || category == null ||
                        !result.getData().containsKey("panel")) {
                    finish(error == null ? "缺少应用入口" : error);
                    return true;
                }
                boolean panel = result.getData().getBoolean("panel");
                android.util.Log.i("XrGame", "Inspected " + game.packageName + " " + name + (panel ? " PANEL" : " XR"));
                finish(new Entry(name, implementation, category, panel), null);
                return true;
            }));
            new Messenger(service).send(msg);
        } catch (Exception e) { finish(e.toString()); }
    }
}
