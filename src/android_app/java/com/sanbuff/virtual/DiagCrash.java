// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.virtual;

import android.app.Application;
import android.content.Context;
import android.os.Process;
import android.util.Log;
import java.io.File;
import java.io.PrintWriter;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Date;
import java.util.Locale;

public final class DiagCrash implements Thread.UncaughtExceptionHandler {
    private static boolean installed;
    private final File output;
    private final Thread.UncaughtExceptionHandler previous;

    DiagCrash(File output, Thread.UncaughtExceptionHandler previous) {
        this.output = output;
        this.previous = previous;
    }

    public static synchronized void install(Context app) {
        if (installed || app == null) return;
        Thread.setDefaultUncaughtExceptionHandler(new DiagCrash(new File(app.getFilesDir(), "out"),
                Thread.getDefaultUncaughtExceptionHandler()));
        installed = true;
    }

    @Override public void uncaughtException(Thread thread, Throwable error) {
        try {
            report(output, thread, error);
        } finally {
            if (previous != null) previous.uncaughtException(thread, error);
            else {
                Process.killProcess(Process.myPid());
                System.exit(10);
            }
        }
    }

    // Capture the host directory before the guest Application becomes current.
    static void report(File output, Thread thread, Throwable error) {
        try {
            String prefix = error == null ? "anr_" : "jcrash_";
            String process = Application.getProcessName();
            String safe = process.substring(0, Math.min(60, process.length()))
                    .replace(':', '_').replace('/', '_').replace('\\', '_').replace(' ', '_');
            String time = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
            if (!output.isDirectory() && !output.mkdirs() && !output.isDirectory()) return;
            File file = new File(output, prefix + safe + "_" + Process.myPid() + "_" + time + ".txt");
            try (PrintWriter out = new PrintWriter(file, "UTF-8")) {
                out.println((error == null ? "MAIN THREAD STALL" : "JAVA CRASH")
                        + " proc=" + process + " pid=" + Process.myPid() + " time=" + time);
                out.println(thread);
                if (error != null) error.printStackTrace(out);
                else for (StackTraceElement frame : thread.getStackTrace()) out.println("  at " + frame);
                out.println("--- all threads ---");
                int remaining = 524288;
                for (java.util.Map.Entry<Thread, StackTraceElement[]> entry : Thread.getAllStackTraces().entrySet()) {
                    Thread worker = entry.getKey();
                    out.println(worker + " state=" + worker.getState());
                    for (StackTraceElement frame : entry.getValue()) {
                        String line = "  at " + frame;
                        out.println(line);
                        remaining -= line.length() + 1;
                        if (remaining <= 0) break;
                    }
                    if (remaining <= 0) break;
                }
                if (out.checkError()) throw new java.io.IOException("Incomplete diagnostic report");
            }
            Log.e("VApp", "Diagnostic saved to " + file);
            File[] files = output.listFiles(f -> f.isFile() && f.getName().startsWith(prefix)
                    && f.getName().endsWith(".txt"));
            if (files == null || files.length <= 20) return;
            Arrays.sort(files, Comparator.comparingLong(File::lastModified).reversed());
            for (int i = 20; i < files.length; i++) files[i].delete();
        } catch (Throwable failure) {
            Log.w("VApp", "Cannot save diagnostic", failure);
        }
    }
}
