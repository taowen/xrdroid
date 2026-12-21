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
    private final Context host;
    private final PackageInfo game;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final BiConsumer<String, String> done;
    private boolean bound;

    XrInspection(Context host, PackageInfo game, BiConsumer<String, String> done) {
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

    private void finish(String entry, String result) {
        if (!bound) return;
        close();
        done.accept(entry, result);
    }

    @Override public void onServiceDisconnected(ComponentName name) { finish("检查进程已退出"); }
    @Override public void onBindingDied(ComponentName name) { finish("检查服务已断开"); }
    @Override public void onNullBinding(ComponentName name) { finish("检查服务不可用"); }

    @Override public void onServiceConnected(ComponentName name, IBinder service) {
        if (!bound) return;
        try (ParcelFileDescriptor apk = ParcelFileDescriptor.open(new File(game.applicationInfo.sourceDir),
                ParcelFileDescriptor.MODE_READ_ONLY)) {
            Message msg = Message.obtain();
            msg.getData().putParcelable("apk", apk);
            msg.replyTo = new Messenger(new Handler(host.getMainLooper(), result -> {
                String error = result.getData().getString("error");
                finish(result.getData().getString("component"), error);
                return true;
            }));
            new Messenger(service).send(msg);
        } catch (Exception e) { finish(e.toString()); }
    }
}
