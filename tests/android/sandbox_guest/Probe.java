// SPDX-License-Identifier: GPL-3.0-or-later
package org.example.sandboxprobe;

import android.app.Activity;
import android.app.AppComponentFactory;
import android.app.Application;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;

public final class Probe extends Activity {
    private static int phase;

    private static void checkPhase(int expected) {
        if (phase != expected) throw new AssertionError("Guest lifecycle phase " + phase);
        ++phase;
    }

    public static final class Factory extends AppComponentFactory {
        @Override public Application instantiateApplication(ClassLoader cl, String name)
                throws InstantiationException, IllegalAccessException, ClassNotFoundException {
            checkPhase(0);
            return super.instantiateApplication(cl, name);
        }

        @Override public Activity instantiateActivity(ClassLoader cl, String name, Intent intent)
                throws InstantiationException, IllegalAccessException, ClassNotFoundException {
            checkPhase(3);
            return super.instantiateActivity(cl, name, intent);
        }
    }

    public static final class App extends Application {
        @Override protected void attachBaseContext(Context base) {
            checkPhase(1);
            super.attachBaseContext(base);
        }

        @Override public void onCreate() {
            super.onCreate();
            checkPhase(2);
            checkResources(this);
            Log.i("XRdroid", "Guest Application assets OK");
        }
    }

    private static void checkResources(Context context) {
        try (InputStream stream = context.getAssets().open("probe.txt")) {
            if (stream.read() != 'X' || context.getClassLoader() != Probe.class.getClassLoader())
                throw new AssertionError("Guest resources or class loader mismatch");
        } catch (IOException e) {
            throw new AssertionError(e);
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        checkPhase(4);
        if (!(getApplication() instanceof App)) throw new AssertionError("Wrong application");
        checkResources(this);
        try {
            boolean first = new File(getFilesDir(), "test-save").createNewFile();
            Log.i("XRdroid", "DEX created assets OK, first=" + first + " files=" + getFilesDir());
        } catch (IOException e) {
            throw new AssertionError(e);
        }
    }

    @Override protected void onResume() {
        super.onResume();
        checkPhase(5);
        finish();
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        checkPhase(6);
        Log.i("XRdroid", "DEX destroyed in " + Application.getProcessName());
    }
}
