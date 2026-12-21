// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Login surface for headsets without an Auth Tab provider. */
public final class MetaSignInActivity extends Activity {
    private WebView page;
    private TextView status;

    private static boolean allowed(Uri url) {
        if (!"https".equals(url.getScheme()) || url.getUserInfo() != null ||
                (url.getPort() != -1 && url.getPort() != 443)) return false;
        String host = url.getHost();
        if (host == null) return false;
        for (String domain : new String[]{"meta.com", "facebook.com", "fbsbx.com", "oculus.com", "instagram.com"})
            if (host.equals(domain) || host.endsWith("." + domain)) return true;
        return false;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        String start = getIntent().getStringExtra("startUrl");
        if (start == null || !start.startsWith("https://auth.meta.com/native_sso/confirm?") ||
                state != null && isTaskRoot()) {
            finish();
            return;
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        LinearLayout bar = new LinearLayout(this);
        status = new TextView(this);
        status.setText("auth.meta.com");
        status.setPadding(24, 0, 12, 0);
        bar.addView(status, new LinearLayout.LayoutParams(0, -2, 1));
        Button close = new Button(this);
        close.setText(android.R.string.cancel);
        close.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { finish(); }
        });
        bar.addView(close);
        layout.addView(bar);
        page = new WebView(this);
        layout.addView(page, new LinearLayout.LayoutParams(-1, 0, 1));
        setContentView(layout);
        WebSettings settings = page.getSettings();
        settings.setAllowContentAccess(false);
        settings.setAllowFileAccess(false);
        settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        settings.setJavaScriptEnabled(true);
        settings.setDomStorageEnabled(true);
        settings.setUseWideViewPort(true);
        settings.setLoadWithOverviewMode(true);
        page.setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                Uri url = request.getUrl();
                if (!request.isForMainFrame()) return !"https".equals(url.getScheme());
                if (allowed(url)) return false;
                if (("oculus".equals(url.getScheme()) || "oculus-client".equals(url.getScheme()))
                        && view.getUrl() != null && allowed(Uri.parse(view.getUrl()))) {
                    // Venture checks the pending challenge before accepting a callback.
                    setResult(RESULT_OK, new Intent().setData(url));
                    finish();
                    return true;
                }
                if ("intent".equals(url.getScheme())) {
                    Log.i("Venture", "Meta requested an external app in WebView");
                    status.setText("Meta requested an external app. Try signing in from a computer.");
                } else {
                    status.setText("This destination is outside Meta sign-in.");
                }
                return true;
            }

            @Override public void onPageCommitVisible(WebView view, String address) {
                Uri url = Uri.parse(address);
                if (allowed(url)) {
                    status.setText(url.getHost());
                    Log.i("Venture", "Meta sign-in page visible in WebView");
                }
            }
        });
        page.loadUrl(start);
    }

    @Override protected void onDestroy() {
        if (page != null) {
            ((ViewGroup) page.getParent()).removeView(page);
            page.destroy();
        }
        super.onDestroy();
    }
}
