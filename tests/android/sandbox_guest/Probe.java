// SPDX-License-Identifier: GPL-3.0-or-later
package org.example.sandboxprobe;

import android.app.Activity;
import android.app.AppComponentFactory;
import android.app.Application;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.zip.ZipFile;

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

        @Override public ContentProvider instantiateProvider(ClassLoader cl, String name)
                throws InstantiationException, IllegalAccessException, ClassNotFoundException {
            checkPhase(name.equals(Early.class.getName()) ? 2 : 4);
            return super.instantiateProvider(cl, name);
        }

        @Override public Activity instantiateActivity(ClassLoader cl, String name, Intent intent)
                throws InstantiationException, IllegalAccessException, ClassNotFoundException {
            checkPhase(7);
            return super.instantiateActivity(cl, name, intent);
        }
    }

    public static final class Early extends Initializer {}
    public static final class Late extends Initializer {}
    public static final class Remote extends Initializer {}

    public abstract static class Initializer extends ContentProvider {
        @Override public boolean onCreate() {
            if (this instanceof Remote) throw new AssertionError("Remote provider in main process");
            checkPhase(this instanceof Early ? 3 : 5);
            if (!(getContext() instanceof App)) throw new AssertionError("Wrong provider context");
            checkResources(getContext());
            Log.i("XRdroid", "Provider APK view OK " + getClass().getSimpleName());
            return true;
        }
        @Override public Cursor query(Uri uri, String[] p, String s, String[] a, String o) { return null; }
        @Override public String getType(Uri uri) { return null; }
        @Override public Uri insert(Uri uri, ContentValues values) { return null; }
        @Override public int delete(Uri uri, String s, String[] a) { return 0; }
        @Override public int update(Uri uri, ContentValues values, String s, String[] a) { return 0; }
    }

    public static final class App extends Application {
        @Override protected void attachBaseContext(Context base) {
            checkPhase(1);
            super.attachBaseContext(base);
        }

        @Override public void onCreate() {
            super.onCreate();
            checkPhase(6);
            checkResources(this);
            Log.i("XRdroid", "Guest Application assets OK");
        }
    }

    private static void checkResources(Context context) {
        try (InputStream stream = context.getAssets().open("probe.txt");
             ZipFile apk = new ZipFile(context.getPackageCodePath())) {
            if (stream.read() != 'X' || context.getClassLoader() != Probe.class.getClassLoader())
                throw new AssertionError("Guest resources or class loader mismatch");
            if (apk.getEntry("assets/probe.txt") == null)
                throw new AssertionError("Guest APK view not installed");
        } catch (IOException e) {
            throw new AssertionError(e);
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        checkPhase(8);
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
        checkPhase(9);
        finish();
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        checkPhase(10);
        Log.i("XRdroid", "DEX destroyed in " + Application.getProcessName());
    }
}
