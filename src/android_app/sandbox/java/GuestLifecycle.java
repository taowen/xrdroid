// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.ContextWrapper;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.widget.TextView;
import java.lang.reflect.Field;

/** Attaches guest context, resources, theme, and teardown reporting to guest Activities. */
final class GuestLifecycle implements Application.ActivityLifecycleCallbacks {
    private final GuestFactory.JavaGuest guest;

    GuestLifecycle(GuestFactory.JavaGuest guest) {
        this.guest = guest;
    }

    private void wrapActivityBase(Activity activity) {
        try {
            Field baseField = ContextWrapper.class.getDeclaredField("mBase");
            baseField.setAccessible(true);
            Object current = baseField.get(activity);
            if (current instanceof Context && !(current instanceof GuestActivityContext)) {
                baseField.set(activity, new GuestActivityContext((Context) current, guest));
            }
        } catch (Throwable t) {
            Log.w("XRdroid", "Cannot wrap Activity base context: " + t.getMessage());
        }
    }

    @Override public void onActivityPreCreated(Activity activity, Bundle state) {
        if (activity instanceof DependencyError) return;
        wrapActivityBase(activity);
        if (activity.getResources() != guest.appResources)
            activity.getResources().addLoaders(guest.resources);
        if (guest.theme != 0) activity.setTheme(guest.theme);
    }

    @Override public void onActivityDestroyed(Activity activity) {
        if (!(activity instanceof DependencyError)) GuestFactory.reportArchive();
        StubActivity.exitIfFinished(activity);
    }

    @Override public void onActivityCreated(Activity activity, Bundle state) {}
    @Override public void onActivityStarted(Activity activity) {}

    @Override public void onActivityResumed(Activity activity) {
        if (activity instanceof DependencyError) return;
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() { GuestFactory.reportArchive(); }
        }, 750);
    }

    @Override public void onActivityPaused(Activity activity) {}
    @Override public void onActivityStopped(Activity activity) {}
    @Override public void onActivitySaveInstanceState(Activity activity, Bundle state) {}

    // Keep the failure visible even if an Activity initializer unconditionally
    // loads a disabled dependency. Never swallow unrelated linker errors.
    static final class DependencyError extends Activity {
        private final String library;

        DependencyError(String library) {
            this.library = library;
        }

        @Override protected void onCreate(Bundle state) {
            super.onCreate(state);
            TextView message = new TextView(this);
            message.setGravity(Gravity.CENTER);
            message.setTextSize(22);
            message.setPadding(48, 48, 48, 48);
            message.setText("XRdroid\n\n此 APK 启动时必须加载 " + library
                    + "，沙盒已禁用该库。\n请使用不依赖 Frida 的原版 APK。\n\n点击退出");
            message.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View view) { finish(); }
            });
            setContentView(message);
            Log.i("XRdroid", "Dependency error displayed for " + library);
        }
    }
}
