// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.virtual;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import java.io.File;

public final class DiagWatchdog implements Runnable {
    private static boolean started;
    private final File output;
    private final Handler main = new Handler(Looper.getMainLooper());
    private volatile boolean pending;

    private DiagWatchdog(File files) {
        output = new File(files, "out");
    }

    public static synchronized void start(Context app) {
        if (started || app == null) return;
        File files = app.getFilesDir();
        if (!new File(files, "watchdog_off").exists()) {
            Thread thread = new Thread(new DiagWatchdog(files), "vdesk-watchdog");
            thread.setDaemon(true);
            thread.start();
        }
        started = true;
    }

    @Override public void run() {
        long posted = 0, lastDump = 0;
        boolean dumped = false;
        Runnable ack = () -> pending = false;
        while (!Thread.currentThread().isInterrupted()) {
            long now = SystemClock.uptimeMillis();
            if (!pending) {
                dumped = false;
                posted = now;
                pending = true;
                if (!main.post(ack)) return;
            } else if (!dumped && now - posted >= 10000 && now - lastDump >= 60000) {
                dumped = true;
                lastDump = now;
                DiagCrash.report(output, main.getLooper().getThread(), null);
            }
            try {
                Thread.sleep(1000);
            } catch (InterruptedException stop) {
                return;
            }
        }
    }
}
