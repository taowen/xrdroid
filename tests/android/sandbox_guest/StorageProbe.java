// SPDX-License-Identifier: GPL-3.0-or-later
package org.example.sandboxprobe;

import android.app.Activity;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.os.Binder;
import android.os.IBinder;
import android.util.Log;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;

/** Framework default Application, as used by the Unity game. */
public final class StorageProbe extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        Context app = getApplicationContext();
        if (!app.getFilesDir().getPath().endsWith("/virtual/default/org.example.defaultprobe/files")
                || !app.getDataDir().equals(app.getFilesDir().getParentFile())
                || !app.getObbDir().equals(getObbDir()))
            throw new AssertionError("Wrong application storage");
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
            if (getFileStreamPath(name).exists() || getSharedPreferences(name, MODE_PRIVATE).contains("count"))
                throw new AssertionError("Save or preferences leaked into the host");
            Log.i("XRdroid", "Default application save OK previous=" + count);
        } catch (IOException e) {
            throw new AssertionError(e);
        }
    }

    public static final class Result extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {
            if (!isOrderedBroadcast() || getResultCode() != 2 || intent.getPackage() != null
                    || !"org.example.defaultprobe.CHECK".equals(intent.getAction())
                    || !Result.class.getName().equals(intent.getComponent().getClassName())
                    || intent.getIntExtra("value", 0) != 5 || intent.getExtras().size() != 1)
                throw new AssertionError("Ordered broadcast did not round-trip");
            PendingResult pending = goAsync();
            pending.setResultCode(7);
            pending.finish();
        }
    }

    private static StorageProbe waiting;
    private static boolean created, started, bound, unbound;
    public static final class Local extends Service {
        final Binder binder = new Binder();

        @Override public void onCreate() {
            super.onCreate();
            if (created || waiting == null || getApplication() != waiting.getApplication())
                throw new AssertionError("Service application mismatch");
            created = true;
        }

        @Override public int onStartCommand(Intent intent, int flags, int id) {
            if (!created || intent == null || intent.getIntExtra("check", 0) != 19 || id <= 0)
                throw new AssertionError("Service start lost request");
            started = true;
            waiting.stopWhenConnected();
            return START_NOT_STICKY;
        }

        @Override public IBinder onBind(Intent intent) {
            if (!created || !"local.bind".equals(intent.getAction()))
                throw new AssertionError("Service bind lost action");
            return binder;
        }

        @Override public boolean onUnbind(Intent intent) {
            unbound = true;
            return false;
        }

        @Override public void onDestroy() {
            super.onDestroy();
            if (!started || !bound || !unbound) throw new AssertionError("Incomplete service lifecycle");
            Log.i("XRdroid", "Local service start bind unbind destroy OK");
            waiting.finish();
            waiting = null;
        }
    }

    private final ServiceConnection connection = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName name, IBinder binder) {
            if (!(binder instanceof Binder)) throw new AssertionError("Expected a local Binder");
            if (!name.equals(new ComponentName(getApplicationContext(), Local.class)))
                throw new AssertionError("Wrong service component");
            bound = true;
            stopWhenConnected();
        }
        @Override public void onServiceDisconnected(ComponentName name) {
            throw new AssertionError("Service unexpectedly disconnected");
        }
    };

    private void stopWhenConnected() {
        if (!started || !bound) return;
        Context app = getApplicationContext();
        if (!app.stopService(new Intent(app, Local.class))) throw new AssertionError("Stop failed");
        app.unbindService(connection);
    }

    private void exerciseService() {
        waiting = this;
        Context app = getApplicationContext();
        Intent start = new Intent(app, Local.class).putExtra("check", 19);
        if (!start.getComponent().equals(app.startService(start)))
            throw new AssertionError("Service start failed");
        Intent bind = new Intent(app, Local.class).setAction("local.bind");
        if (!app.bindService(bind, connection, BIND_AUTO_CREATE))
            throw new AssertionError("Service bind failed");
    }

    private boolean sent;
    @Override protected void onResume() {
        super.onResume();
        if (sent) return;
        sent = true;
        final ComponentName target = new ComponentName("org.example.defaultprobe", Result.class.getName());
        final Intent request = new Intent("org.example.defaultprobe.CHECK")
                .setComponent(target).putExtra("value", 5);
        getApplicationContext().sendOrderedBroadcast(request, null, new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent result) {
                if (getResultCode() != 7 || !target.equals(request.getComponent()))
                    throw new AssertionError("Missing result or changed caller intent");
                Log.i("XRdroid", "Ordered receiver result OK");
                exerciseService();
            }
        }, null, 2, null, null);
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        Log.i("XRdroid", "Default application probe destroyed");
    }
}
