// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioManager;
import android.media.AudioPlaybackConfiguration;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.KeyEvent;

/**
 * Centralized per-guest compatibility quirks that cannot be inferred from the
 * manifest or standard Android/OpenXR APIs alone.
 */
final class GuestQuirks {
    private static final String TAG = "XRdroid";
    private static final String YOUTUBE_VR_PKG = "com.google.android.apps.youtube.vr.oculus";

    private GuestQuirks() {}

    /**
     * YouTube VR's 2D panel also advertises VR categories, while its private
     * playback Activities (legacy and Impress XR renderer) can be launched by
     * explicit component without an intent filter.
     */
    static boolean forcesVrWindow(String pkg, String activity) {
        if (!YOUTUBE_VR_PKG.equals(pkg) || activity == null) return false;
        return "com.google.android.apps.youtube.vr.activities.InternalYouTubeVrActivity".equals(activity)
                || "com.google.android.apps.youtube.vr.activities.impress.InternalYouTubeVrImpressActivity".equals(activity)
                || "com.google.android.apps.youtube.vr.activities.impress.YouTubeVrImpressActivity".equals(activity)
                || "com.google.android.apps.youtube.vr.activities.YouTubeVrActivity".equals(activity);
    }

    // Both players can pause their shared MediaSession while the other
    // Activity attaches. Remember playback before either Activity pauses.
    static boolean hasVideoAudio(StubActivity host) {
        if (host == null || !YOUTUBE_VR_PKG.equals(SandboxPackageStore.guestPackage())) return false;
        AudioManager audio = (AudioManager) host.getSystemService(Context.AUDIO_SERVICE);
        if (audio == null) return false;
        // PICO keeps a USAGE_MEDIA / CONTENT_TYPE_UNKNOWN system track
        // running in Home, even when the video has stopped.
        for (AudioPlaybackConfiguration track : audio.getActivePlaybackConfigurations()) {
            AudioAttributes attrs = track.getAudioAttributes();
            if (attrs.getUsage() == AudioAttributes.USAGE_MEDIA
                    && (attrs.getContentType() == AudioAttributes.CONTENT_TYPE_MUSIC
                    || attrs.getContentType() == AudioAttributes.CONTENT_TYPE_MOVIE)) return true;
        }
        return false;
    }

    static void resumeMedia(final StubActivity host) {
        final Handler main = new Handler(Looper.getMainLooper());
        main.postDelayed(new Runnable() {
            @Override public void run() {
                if (SandboxHostCoordinator.activeHost() != host || host.isFinishing() || host.isDestroyed()) return;
                try {
                    AudioManager audio = (AudioManager) host.getSystemService(Context.AUDIO_SERVICE);
                    if (audio == null || hasVideoAudio(host)) return;
                    audio.dispatchMediaKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_MEDIA_PLAY));
                    audio.dispatchMediaKeyEvent(new KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_MEDIA_PLAY));
                    Log.i(TAG, "Requested media playback after host switch");
                } catch (RuntimeException e) {
                    Log.w(TAG, "Media resume failed", e);
                }
            }
        }, 1800L);
    }
}
