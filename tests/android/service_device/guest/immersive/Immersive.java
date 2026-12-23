package com.xrdroid.fixture;

import android.app.Activity;
import android.app.Application;
import android.content.ComponentName;
import android.os.Bundle;
import android.os.ResultReceiver;

public final class Immersive extends Activity {
    private native String probe();
    private ResultReceiver receiver;
    private boolean resumed;

    private void signal(String value) {
        Bundle data = new Bundle();
        data.putString("event", value);
        receiver.send(0, data);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        receiver = getIntent().getParcelableExtra("callback");
        try {
            Application current = (Application) Class.forName("android.app.ActivityThread")
                    .getMethod("currentApplication").invoke(null);
            ComponentName target = new ComponentName("com.xrdroid.fixture", getClass().getName());
            if (current == getApplication() || !"com.xrdroid.fixturehost".equals(current.getPackageName()))
                throw new AssertionError("host Application");
            if (getApplicationContext() != getApplication() || getApplicationInfo() != getApplication().getApplicationInfo()
                    || getClassLoader() != getApplication().getClassLoader()
                    || getClassLoader() == current.getClassLoader())
                throw new AssertionError("guest owner");
            if (!target.equals(getComponentName()) || !target.equals(getIntent().getComponent())
                    || !target.getPackageName().equals(getPackageName()))
                throw new AssertionError("guest component " + getComponentName());
            if (!getDataDir().getPath().equals(getApplicationInfo().dataDir)
                    || getDataDir().equals(current.getDataDir()))
                throw new AssertionError("guest root");
            if (!getIntent().hasCategory("org.khronos.openxr.intent.category.IMMERSIVE_HMD")
                    || !getIntent().hasCategory("com.picovr.intent.category.VR"))
                throw new AssertionError("categories");
            android.content.Context window = getBaseContext();
            for (int i = 0; i < 8 && !(window instanceof Activity)
                    && window instanceof android.content.ContextWrapper; ++i)
                window = ((android.content.ContextWrapper) window).getBaseContext();
            ComponentName stub = new ComponentName(current, "com.xrdroid.venture.XrImmersiveActivity");
            if (!(window instanceof Activity) || !stub.equals(((Activity) window).getComponentName())
                    || ((Activity) window).getApplication() != current)
                throw new AssertionError("host component");
            signal("created/" + android.os.Process.myPid());
        } catch (Throwable failure) {
            signal(failure.toString());
        }
    }
    @Override protected void onResume() {
        super.onResume();
        if (resumed) return;
        resumed = true;
        signal("resumed");
        new Thread(() -> {
            try {
                System.loadLibrary("openxr_loader");
                System.loadLibrary("xrprobe");
                signal(probe());
            } catch (Throwable failure) {
                signal(failure.toString());
            } finally {
                runOnUiThread(this::finish);
            }
        }, "XRFixtureRender").start();
    }
    @Override protected void onPause() { super.onPause(); signal("paused"); }
    @Override protected void onDestroy() { super.onDestroy(); signal("destroyed"); }
}
