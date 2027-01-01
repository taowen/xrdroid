// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.handdiag;

import android.app.Activity;
import android.os.Bundle;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

import java.io.File;

public final class DiagActivity extends Activity implements SurfaceHolder.Callback {
    static {
        System.loadLibrary("handdiag");
    }

    private boolean started;
    private Thread worker;

    private static native void nativeStart(Activity activity, String logDir);
    private static native void nativeStop();

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        setContentView(view);
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        if (started) return;
        started = true;
        File dir = getExternalFilesDir(null);
        if (dir == null) dir = getFilesDir();
        final String logDir = dir != null ? dir.getAbsolutePath() : "";
        final Activity self = this;
        worker = new Thread(new Runnable() {
            @Override public void run() {
                nativeStart(self, logDir);
            }
        }, "HandDiagWorker");
        worker.start();
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

    @Override public void surfaceDestroyed(SurfaceHolder holder) {}

    @Override protected void onDestroy() {
        nativeStop();
        if (worker != null) {
            try {
                worker.join(2000);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
            worker = null;
        }
        super.onDestroy();
    }
}
