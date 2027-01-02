// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import java.io.File;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.Locale;

/** Optional, data-only TextMeshPro translation. Unity objects belong to UnityMain. */
final class UnityTranslation implements Runnable {
    private static final String TAG = "XRTranslation";
    private final Handler main = new Handler(Looper.getMainLooper());
    private final HashMap<String,String> text = new HashMap<>();
    private final String font;
    private final Field activity;
    private int attempts;
    private Method enqueue;
    private Field player;

    static void start(String pkg) {
        try {
            // GameDataMounter maps the selected data folder here, including SAF sources.
            File dir = new File("/sdcard/Android/obb/" + pkg, "VR魔趣官网汉化_vrmoo.net");
            File mapping = new File(dir, "localized_text.txt");
            File bundle = new File(dir, "arialuni_sdf_u2019");
            if (!mapping.isFile() || !bundle.isFile() || mapping.length() > 1024*1024
                    || bundle.length() > 64*1024*1024) return;
            UnityTranslation job = new UnityTranslation(mapping, bundle);
            if (!job.text.isEmpty()) job.main.postDelayed(job, 3000);
        } catch (Exception | LinkageError e) {
            Log.w(TAG, "Translation unavailable", e);
        }
    }

    private UnityTranslation(File mapping, File bundle) throws Exception {
        font = bundle.getAbsolutePath();
        for (String line : Files.readAllLines(mapping.toPath())) {
            int tab = line.indexOf('\t');
            if (tab <= 0) continue;
            String key = normalize(line.substring(0, tab));
            String value = line.substring(tab + 1).replace("\\n", "\n").trim();
            if (!key.isEmpty() && !value.isEmpty()) text.put(key, value);
        }
        activity = Class.forName("com.unity3d.player.UnityPlayer", false,
                getClass().getClassLoader()).getField("currentActivity");
        Log.i(TAG, "Loaded translations: " + text.size());
    }

    private static String normalize(String key) {
        return key.replace("\\n", "\n").trim().toLowerCase(Locale.ROOT);
    }

    private String translate(String original) {
        return text.get(normalize(original));
    }

    private native int tick(String font);

    @Override public void run() {
        try {
            Activity owner = (Activity)activity.get(null);
            if (owner == null || owner.isDestroyed()) {
                if (++attempts < 30) main.postDelayed(this, 500);
                return;
            }
            if (player == null) {
                player = owner.getClass().getDeclaredField("mUnityPlayer");
                player.setAccessible(true);
                enqueue = player.getType().getDeclaredMethod("queueGLThreadEvent", Runnable.class);
                enqueue.setAccessible(true);
            }
            enqueue.invoke(player.get(owner), new Runnable() {
                @Override public void run() { runUnity(); }
            });
        } catch (Exception | LinkageError e) {
            Log.w(TAG, "Unity player unavailable", e);
        }
    }

    private void runUnity() {
        try {
            int result = tick(font);
            if (result == 0 || (result > 0 && ++attempts < 30))
                main.postDelayed(this, result == 0 ? 350 : 500);
        } catch (LinkageError | RuntimeException e) {
            Log.w(TAG, "Stopped translation", e);
        }
    }
}
