// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.app.Application;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Build;
import android.os.Process;
import android.util.AtomicFile;
import android.util.Log;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * Startup checkpoints for one private session.
 *
 * Every process launch in the session appends its own record (pid, process,
 * start time, stage). A failed process does not erase the records of earlier
 * processes: the library reports the first failed launch and logs the later
 * automatic restarts, so a second crash (for example an OOM after a signed
 * process exit) cannot overwrite the original failure stage.
 */
final class XrLaunchStatus {
    private static final String TAG = "XrGame";
    private static final String FILE = "xr-startup";
    private static final int VERSION = 2;
    private static final int MAX_RECORDS = 8;
    private static XrLaunchStatus pending;

    private static final class Record {
        final int pid;
        final long started;
        final String process;
        String stage;
        String error;

        Record(int pid, long started, String process) {
            this.pid = pid;
            this.started = started;
            this.process = process == null ? "" : process;
        }
    }

    private final AtomicFile file;
    private final String session;
    private final List<Record> records;
    private final Record current;

    private XrLaunchStatus(File files, String session, List<Record> existing) {
        file = new AtomicFile(new File(files, FILE));
        this.session = session;
        records = existing == null ? new ArrayList<>() : existing;
        int pid = Process.myPid();
        // A pid is reused only after the old process exited; drop any stale
        // record for the same pid but keep other processes' launch records.
        records.removeIf(record -> record.pid == pid);
        current = new Record(pid, System.currentTimeMillis(), currentProcessName());
        records.add(current);
        trim();
    }

    private static String currentProcessName() {
        if (Build.VERSION.SDK_INT >= 28) {
            String name = Application.getProcessName();
            if (name != null && !name.isEmpty()) return name;
        }
        return "";
    }

    private void trim() {
        // Keep the earliest failure candidate and the most recent restarts.
        while (records.size() > MAX_RECORDS) records.remove(1);
    }

    /** Loads records for this session; returns null when no matching state exists. */
    private static List<Record> load(AtomicFile file, String session) {
        File base = file.getBaseFile();
        if (!base.isFile()) return null;
        try (DataInputStream in = new DataInputStream(file.openRead())) {
            if (in.readInt() != VERSION) return null;
            if (!session.equals(in.readUTF())) return null;
            int count = in.readInt();
            if (count < 0 || count > MAX_RECORDS * 2) return null;
            List<Record> records = new ArrayList<>();
            for (int i = 0; i < count; i++) {
                int pid = in.readInt();
                long started = in.readLong();
                String process = in.readUTF();
                String stage = in.readUTF();
                String error = in.readUTF();
                Record record = new Record(pid, started, process);
                record.stage = stage;
                record.error = error;
                records.add(record);
            }
            return records;
        } catch (IOException e) {
            return null;
        }
    }

    private static void store(AtomicFile file, String session, List<Record> records) {
        FileOutputStream stream = null;
        try {
            stream = file.startWrite();
            DataOutputStream out = new DataOutputStream(stream);
            out.writeInt(VERSION);
            out.writeUTF(session);
            out.writeInt(records.size());
            for (Record record : records) {
                out.writeInt(record.pid);
                out.writeLong(record.started);
                out.writeUTF(record.process);
                out.writeUTF(record.stage == null ? "" : record.stage);
                out.writeUTF(record.error == null ? "" : record.error);
            }
            file.finishWrite(stream);
        } catch (IOException e) {
            file.failWrite(stream);
            Log.w(TAG, "Cannot record startup status", e);
        }
    }

    static void begin(File files, String session) {
        AtomicFile file = new AtomicFile(new File(files, FILE));
        List<Record> existing = load(file, session);
        pending = new XrLaunchStatus(files, session, existing);
        pending.write();
    }

    private void write() {
        store(file, session, records);
    }

    static void enter(String stage) {
        if (pending == null || stage == null || stage.equals(pending.current.stage)) return;
        pending.current.stage = stage;
        pending.write();
    }

    static void failed(Throwable error) {
        if (pending == null) return;
        Throwable cause = error.getCause() == null ? error : error.getCause();
        Log.e(TAG, "Failed during " + pending.current.stage, error);
        pending.current.error = cause.getClass().getSimpleName();
        pending.write();
        // A later generic reentry failure must not replace the bootstrap cause.
        pending = null;
    }

    static XrLaunchStatus active() { return pending; }

    void ready() {
        if (pending != this) return;
        pending = null;
        List<Record> saved = load(file, session);
        if (saved == null || !saved.removeIf(r -> r.pid == current.pid && r.started == current.started))
            return;
        if (saved.isEmpty()) file.delete();
        else store(file, session, saved);
    }

    private static String describeExit(Context host, Record record) {
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        if (manager == null) return null;
        List<ApplicationExitInfo> exits;
        try {
            exits = manager.getHistoricalProcessExitReasons(host.getPackageName(), record.pid, 1);
        } catch (RuntimeException e) {
            return null;
        }
        for (ApplicationExitInfo exit : exits) {
            if (exit.getPid() != record.pid || exit.getTimestamp() < record.started) continue;
            String name = exit.getProcessName();
            if (record.process != null && !record.process.isEmpty()
                    && name != null && !name.isEmpty() && !record.process.equals(name)) continue;
            switch (exit.getReason()) {
                case ApplicationExitInfo.REASON_CRASH: return "应用崩溃";
                case ApplicationExitInfo.REASON_CRASH_NATIVE: return "原生代码崩溃";
                case ApplicationExitInfo.REASON_ANR: return "应用无响应";
                case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return "系统初始化失败";
                case ApplicationExitInfo.REASON_LOW_MEMORY: return "系统内存不足";
                case ApplicationExitInfo.REASON_SIGNALED:
                    return "被信号终止 (" + signalName(exit.getStatus()) + ")";
                case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE:
                    return "资源使用过多被系统终止";
                case ApplicationExitInfo.REASON_DEPENDENCY_DIED:
                    return "依赖进程已退出";
                default: return null;
            }
        }
        return null;
    }

    private static String signalName(int signal) {
        switch (signal) {
            case 4: return "SIGILL " + signal;
            case 5: return "SIGTRAP " + signal;
            case 6: return "SIGABRT " + signal;
            case 7: return "SIGBUS " + signal;
            case 8: return "SIGFPE " + signal;
            case 9: return "SIGKILL " + signal;
            case 11: return "SIGSEGV " + signal;
            case 15: return "SIGTERM " + signal;
            default: return "signal " + signal;
        }
    }

    // An unfinished checkpoint alone is not evidence of failure. In particular
    // the library can be opened while the private process is still starting.
    static String take(Context host, String session) {
        AtomicFile file = new AtomicFile(new File(host.getFilesDir(), FILE));
        List<Record> records = load(file, session);
        if (records == null || records.isEmpty()) return null;
        String first = null;
        try {
            for (Record record : records) {
                String reason = record.error == null ? "" : record.error;
                if (reason.isEmpty()) reason = describeExit(host, record);
                if (reason == null || reason.isEmpty()) continue;
                String stage = record.stage == null || record.stage.isEmpty()
                        ? "启动" : record.stage;
                String message = stage + "失败 · " + reason;
                if (first == null) {
                    first = message;
                } else {
                    Log.w(TAG, "Later private launch failure pid=" + record.pid
                            + " process=" + record.process + ": " + message);
                }
            }
        } catch (SecurityException e) {
            Log.w(TAG, "Cannot read startup status", e);
            return null;
        }
        if (first != null) file.delete();
        return first;
    }
}
