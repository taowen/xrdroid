// SPDX-License-Identifier: GPL-3.0-or-later
package org.example.sandboxprobe;

import android.app.Activity;
import android.app.Application;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.IBinder;
import android.util.Log;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;

/** Framework default Application probe verifying real Sanbuff guest identity and isolated storage. */
public final class StorageProbe extends Activity {
    private boolean finished;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        Context app = getApplicationContext();
        String expectedPkg = "org.example.defaultprobe";
        if (!expectedPkg.equals(app.getPackageName()) || !expectedPkg.equals(getPackageName()))
            throw new AssertionError("Wrong package identity: " + getPackageName());
        if (!app.getFilesDir().getPath().endsWith("/org.example.defaultprobe/files")
                || !app.getFilesDir().equals(getFilesDir())
                || !app.getDataDir().equals(app.getFilesDir().getParentFile())
                || !app.getObbDir().equals(getObbDir())
                || !getObbDir().getPath().endsWith("/Android/obb/org.example.defaultprobe"))
            throw new AssertionError("Wrong application storage: " + app.getFilesDir() + " / " + getObbDir());
        if (!expectedPkg.equals(Application.getProcessName()))
            throw new AssertionError("Wrong process name: " + Application.getProcessName());
        try {
            if (!expectedPkg.equals(getPackageManager().getPackageInfo(expectedPkg, 0).packageName))
                throw new AssertionError("Wrong PackageInfo identity");
        } catch (PackageManager.NameNotFoundException e) {
            throw new AssertionError("Missing guest PackageInfo", e);
        }
        Log.i("XRdroid", "Guest package identity OK " + getPackageName() + " files=" + getFilesDir());

        String name = "storage-probe";
        SharedPreferences prefs = app.getSharedPreferences(name, MODE_PRIVATE);
        int count = prefs.getInt("count", 0);
        try {
            if (count != 0) {
                try (DataInputStream in = new DataInputStream(app.openFileInput(name))) {
                    if (in.readInt() != count) throw new AssertionError("Save and preferences disagree");
                }
            }
            try (DataOutputStream out = new DataOutputStream(app.openFileOutput(name, MODE_PRIVATE))) {
                out.writeInt(count + 1);
            }
            if (!prefs.edit().putInt("count", count + 1).commit())
                throw new AssertionError("Failed to persist preferences");
            if (!getFileStreamPath(name).exists()
                    || getSharedPreferences(name, MODE_PRIVATE).getInt("count", 0) != count + 1)
                throw new AssertionError("Activity and Application storage disagree");
            Log.i("XRdroid", "Default application save OK previous=" + count);
        } catch (IOException e) {
            throw new AssertionError(e);
        }
    }

    public static final class Result extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {}
    }

    public static final class Local extends Service {
        @Override public IBinder onBind(Intent intent) {
            return null;
        }
    }

    @Override protected void onResume() {
        super.onResume();
        if (finished) return;
        finished = true;
        finish();
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        Log.i("XRdroid", "Default application probe destroyed");
    }
}
