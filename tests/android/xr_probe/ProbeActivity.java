// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.xrprobe;

import android.app.Activity;
import android.os.Bundle;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

public final class ProbeActivity extends Activity implements SurfaceHolder.Callback {
    static {
        System.loadLibrary("xrprobe");
    }

    private boolean started;

    private static native void nativeRun();

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        setContentView(view);
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        if (started) return;
        started = true;
        Thread worker = new Thread(new Runnable() {
            @Override public void run() {
                try {
                    nativeRun();
                } finally {
                    runOnUiThread(new Runnable() {
                        @Override public void run() {
                            finish();
                        }
                    });
                }
            }
        }, "XrProbeWorker");
        worker.start();
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

    @Override public void surfaceDestroyed(SurfaceHolder holder) {}
}
