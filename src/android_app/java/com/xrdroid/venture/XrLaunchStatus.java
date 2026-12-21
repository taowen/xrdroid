// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Process;
import android.util.AtomicFile;
import android.util.Log;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;

/** A single startup checkpoint, never a crash log. Android owns exception
 * dispatch and exit classification, including for native guest code. */
final class XrLaunchStatus {
    private static final String TAG = "XrGame";
    private static final String FILE = "xr-startup";
    private static XrLaunchStatus pending;

    private final AtomicFile file;
    private final String session;
    private final long started = System.currentTimeMillis();
    private String stage;

    private XrLaunchStatus(File files, String session) {
        file = new AtomicFile(new File(files, FILE));
        this.session = session;
    }

    static void begin(File files, String session) {
        pending = new XrLaunchStatus(files, session);
    }

    static void enter(String stage) {
        if (pending != null && !stage.equals(pending.stage)) {
            pending.stage = stage;
            pending.write(null);
        }
    }

    static void failed(Throwable error) {
        if (pending == null) return;
        Throwable cause = error.getCause() == null ? error : error.getCause();
        Log.e(TAG, "Failed during " + pending.stage, error);
        String detail = cause.getClass().getSimpleName();
        if ("进程限制".equals(pending.stage)) detail += " " + cause.getMessage();
        pending.write(detail);
    }

    static void ready() {
        if (pending == null) return;
        pending.file.delete();
        pending = null;
    }

    private void write(String error) {
        FileOutputStream stream = null;
        try {
            stream = file.startWrite();
            DataOutputStream out = new DataOutputStream(stream);
            out.writeUTF(session);
            out.writeInt(Process.myPid());
            out.writeLong(started);
            out.writeUTF(stage);
            out.writeUTF(error == null ? "" : error);
            file.finishWrite(stream);
        } catch (IOException e) {
            file.failWrite(stream);
            Log.w(TAG, "Cannot record startup status", e);
        }
    }

    // An unfinished checkpoint alone is not evidence of failure. In particular
    // the library can be opened while the private process is still starting.
    static String take(Context host, String session) {
        AtomicFile file = new AtomicFile(new File(host.getFilesDir(), FILE));
        if (!file.getBaseFile().isFile()) return null;
        try (DataInputStream in = new DataInputStream(file.openRead())) {
            if (!session.equals(in.readUTF())) return null;
            int pid = in.readInt();
            long started = in.readLong();
            String stage = in.readUTF();
            String reason = in.readUTF();
            if (reason.isEmpty()) {
                ActivityManager manager = host.getSystemService(ActivityManager.class);
                for (ApplicationExitInfo exit : manager.getHistoricalProcessExitReasons(host.getPackageName(), pid, 1)) {
                    if (exit.getTimestamp() < started || exit.getPid() != pid ||
                            !host.getPackageName().equals(exit.getProcessName())) continue;
                    switch (exit.getReason()) {
                        case ApplicationExitInfo.REASON_CRASH: reason = "应用崩溃"; break;
                        case ApplicationExitInfo.REASON_CRASH_NATIVE: reason = "原生代码崩溃"; break;
                        case ApplicationExitInfo.REASON_ANR: reason = "应用无响应"; break;
                        case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: reason = "系统初始化失败"; break;
                        case ApplicationExitInfo.REASON_LOW_MEMORY: reason = "系统内存不足"; break;
                        default: return null;
                    }
                }
            }
            if (reason.isEmpty()) return null;
            file.delete();
            return stage + "失败 · " + reason;
        } catch (IOException | SecurityException e) {
            Log.w(TAG, "Cannot read startup status", e);
            return null;
        }
    }
}
