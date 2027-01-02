// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.util.Log;

/** Only the private sign-in Activity can complete this request. */
final class SignIn {
    private SignIn() {}
    private static final int AUTH = 0x5642;

    static boolean open(String url) {
        VentureActivity activity = VentureActivity.instance();
        if (!SignInOrigin.isStart(url) || activity == null || activity.isFinishing() || activity.isDestroyed())
            return false;
        try {
            activity.startActivityForResult(new Intent(activity, PicoSignInActivity.class)
                    .setData(Uri.parse(url)), AUTH);
            return true;
        } catch (RuntimeException e) {
            Log.w("Venture", "Cannot start in-app sign-in: " + e.getClass().getSimpleName());
            return false;
        }
    }

    static boolean onResult(int request, int result) {
        if (request != AUTH) return false;
        // Successful callbacks went directly to native code, never via an Android Intent.
        if (result != Activity.RESULT_OK && Native.appContext != null) Native.signInLink("");
        return true;
    }
}
