// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

/**
 * ADB-driven debug receiver: forwards a com.xrdroid.venture.DEBUG broadcast to
 * {@link XrDebugActivity}.  The receiver runs in the default process so it can
 * log and start the activity without an already-visible window.
 *
 *   adb shell am broadcast -a com.xrdroid.venture.DEBUG -n com.xrdroid.venture/.XrDebugReceiver \
 *       --es cmd launch --es pkg io.github.vvb2060.mahoshojo
 */
public final class XrDebugReceiver extends BroadcastReceiver {
    private static final String TAG = "XrDebug";

    @Override public void onReceive(Context context, Intent intent) {
        String action = intent == null ? "" : String.valueOf(intent.getAction());
        if (!"com.xrdroid.venture.DEBUG".equals(action)) return;
        Log.i(TAG, "receiver action=" + action + " cmd=" + intent.getStringExtra("cmd")
                + " pkg=" + intent.getStringExtra("pkg"));
        Intent next = new Intent(intent).setClass(context, XrDebugActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            context.startActivity(next);
        } catch (RuntimeException exception) {
            Log.e(TAG, "receiver cannot start debug activity", exception);
        }
    }
}
