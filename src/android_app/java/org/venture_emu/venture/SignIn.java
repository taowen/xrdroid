// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.os.Bundle;
import android.util.Log;

/**
 * Meta sign-in happens in the device's browser; Venture receives the oculus://
 * address Meta's Continue button opens through its intent filter and hands it
 * to the waiting sign-in (launcher/platform/android/sign_in.cpp).
 */
final class SignIn {
    private SignIn() {}
    private static final int AUTH = 0x5642;

    static boolean open(Activity activity, Intent view) {
        view.addCategory(Intent.CATEGORY_BROWSABLE);
        PackageManager pm = activity.getPackageManager();
        ResolveInfo target = pm.resolveActivity(view, PackageManager.MATCH_DEFAULT_ONLY);
        if (target == null || target.activityInfo == null) return openWebView(activity, view);

        // Some headset browsers open a Custom Tab for SESSION but never
        // return an auth result or dispatch the custom scheme from that tab.
        Intent service = new Intent("android.support.customtabs.action.CustomTabsService")
                .setPackage(target.activityInfo.packageName)
                .addCategory("androidx.browser.auth.category.AuthTab");
        if (pm.resolveService(service, 0) == null) {
            return openWebView(activity, view);
        }

        // AndroidX AuthTabIntent's wire contract.
        view.setPackage(target.activityInfo.packageName);
        Bundle options = new Bundle();
        options.putBinder("android.support.customtabs.extra.SESSION", null);
        view.putExtras(options);
        view.putExtra("androidx.browser.auth.extra.LAUNCH_AUTH_TAB", true);
        view.putExtra("androidx.browser.auth.extra.REDIRECT_SCHEME", "oculus");
        activity.startActivityForResult(view, AUTH);
        return true;
    }

    private static boolean openWebView(Activity activity, Intent view) {
        Intent page = new Intent(activity, MetaSignInActivity.class);
        page.putExtra("startUrl", view.getDataString());
        activity.startActivityForResult(page, AUTH);
        return true;
    }

    static boolean onResult(int request, int result, Intent data) {
        if (request != AUTH) return false;
        // Auth Tabs return the URI as result data, without ACTION_VIEW.
        if (result == Activity.RESULT_OK && data != null && data.getData() != null) {
            String url = data.getDataString();
            if (url != null && Native.isCallback(url)) {
                Native.signInLink(url);
                Log.i("Venture", "Received sign-in activity result");
                return true;
            }
        }
        Log.i("Venture", "Sign-in activity closed without a result");
        return true;
    }

    /** An oculus:// address the browser handed to Venture. */
    static void deliverIntent(Intent intent) {
        if (intent == null || !Intent.ACTION_VIEW.equals(intent.getAction()) || intent.getData() == null) return;
        String url = intent.getDataString();
        if (url != null && Native.isCallback(url)) {
            Log.i("Venture", "Received browser sign-in intent");
            Native.signInLink(url);
        }
    }
}
