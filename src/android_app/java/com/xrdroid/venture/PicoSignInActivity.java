// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Bundle;
import android.os.Message;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;
import android.webkit.CookieManager;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.LinearLayout;

/** Meta owns the login page. Only its final navigation goes to the native
 * sign-in flow, which checks the pending challenge before accepting it. */
public final class PicoSignInActivity extends Activity {
    private WebView page;
    private Uri start;
    private boolean finished;

    private static String safeHost(Uri uri) {
        if (uri == null) return "(null)";
        String scheme = uri.getScheme() == null ? "" : uri.getScheme();
        String host = uri.getHost() == null ? "" : uri.getHost();
        return scheme + "://" + host;
    }

    static String extractCallback(Uri uri) {
        if (uri == null || Native.appContext == null) return null;
        String raw = uri.toString();
        if (Native.isCallback(raw)) return raw;
        if ("intent".equalsIgnoreCase(uri.getScheme())) {
            try {
                Intent parsed = Intent.parseUri(raw, Intent.URI_INTENT_SCHEME);
                String data = parsed.getDataString();
                if (data != null && Native.isCallback(data)) return data;
                String fallback = parsed.getStringExtra("browser_fallback_url");
                if (fallback != null && Native.isCallback(fallback)) return fallback;
            } catch (Exception e) {
                Log.w("Venture", "Failed to parse intent:// sign-in URI");
            }
        }
        return null;
    }

    private static String extractIntentFallbackUrl(Uri uri) {
        if (uri == null || !"intent".equalsIgnoreCase(uri.getScheme())) return null;
        try {
            Intent parsed = Intent.parseUri(uri.toString(), Intent.URI_INTENT_SCHEME);
            String fallback = parsed.getStringExtra("browser_fallback_url");
            if (fallback != null && SignInOrigin.allowed(fallback)) return fallback;
        } catch (Exception ignored) {
        }
        return null;
    }

    private boolean deliverCallback(Uri uri) {
        String callback = extractCallback(uri);
        if (callback == null) return false;
        if (!finished && !isFinishing()) {
            finished = true;
            Log.i("Venture", "PicoSignInActivity delivering callback scheme=" + Uri.parse(callback).getScheme());
            Native.signInLink(callback);
            finish();
        }
        return true;
    }

    private boolean handleNavigation(WebView view, Uri uri, boolean mainFrame) {
        if (deliverCallback(uri)) return true;
        if (!mainFrame) return !"https".equalsIgnoreCase(uri.getScheme());
        String raw = uri.toString();
        if (SignInOrigin.allowed(raw)) return false;
        String fallback = extractIntentFallbackUrl(uri);
        if (fallback != null && page != null) {
            Log.i("Venture", "PicoSignInActivity following intent fallback " + safeHost(Uri.parse(fallback)));
            page.loadUrl(fallback);
            return true;
        }
        Log.w("Venture", "PicoSignInActivity blocked " + safeHost(uri));
        return true;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        start = getIntent().getData();
        Log.i("Venture", "PicoSignInActivity onCreate host=" + safeHost(start) + " nativeReady=" + (Native.appContext != null));
        if (Native.appContext == null || start == null ||
                !start.toString().startsWith("https://auth.meta.com/native_sso/confirm?")) {
            finish();
            return;
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        try {
            LinearLayout layout = new LinearLayout(this);
            layout.setOrientation(LinearLayout.VERTICAL);
            Button browser = new Button(this);
            browser.setText(R.string.open_browser);
            browser.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) { openBrowser(); }
            });
            layout.addView(browser);
            page = new WebView(this);
            CookieManager cookies = CookieManager.getInstance();
            cookies.setAcceptCookie(true);
            cookies.setAcceptThirdPartyCookies(page, true);
            WebSettings settings = page.getSettings();
            settings.setAllowFileAccess(false);
            settings.setAllowContentAccess(false);
            settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
            settings.setDomStorageEnabled(true);
            settings.setJavaScriptEnabled(true);
            settings.setJavaScriptCanOpenWindowsAutomatically(true);
            settings.setSupportMultipleWindows(true);
            page.setWebViewClient(new WebViewClient() {
                @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                    return handleNavigation(view, request.getUrl(), request.isForMainFrame());
                }

                @Override public void onPageStarted(WebView view, String url, Bitmap favicon) {
                    if (url != null) {
                        Uri uri = Uri.parse(url);
                        if (deliverCallback(uri)) return;
                        Log.i("Venture", "PicoSignInActivity pageStarted " + safeHost(uri));
                    }
                    super.onPageStarted(view, url, favicon);
                }

                @Override public void onReceivedError(WebView view, WebResourceRequest request, WebResourceError error) {
                    Log.w("Venture", "PicoSignInActivity error main=" + request.isForMainFrame()
                            + " code=" + error.getErrorCode() + " host=" + safeHost(request.getUrl()));
                    super.onReceivedError(view, request, error);
                }

                @Override public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
                    Log.w("Venture", "PicoSignInActivity renderProcessGone didCrash=" + detail.didCrash());
                    // Android also terminates the launcher if a dead renderer is
                    // left unhandled. Never reuse that WebView or its last URL.
                    if (page == view) {
                        destroyPage();
                        openBrowser();
                    }
                    return true;
                }
            });
            page.setWebChromeClient(new WebChromeClient() {
                @Override public boolean onCreateWindow(WebView view, boolean isDialog, boolean isUserGesture,
                                                        Message resultMsg) {
                    final WebView temp = new WebView(PicoSignInActivity.this);
                    temp.setWebViewClient(new WebViewClient() {
                        private boolean handled;

                        private boolean route(Uri uri) {
                            if (handled || uri == null) return true;
                            String raw = uri.toString();
                            if ("about:blank".equalsIgnoreCase(raw)) return false;
                            handled = true;
                            if (deliverCallback(uri)) {
                                temp.post(new Runnable() {
                                    @Override public void run() { temp.destroy(); }
                                });
                                return true;
                            }
                            if (SignInOrigin.allowed(raw) && page != null) {
                                Log.i("Venture", "PicoSignInActivity popup routed to main view " + safeHost(uri));
                                page.loadUrl(raw);
                            } else {
                                Log.w("Venture", "PicoSignInActivity popup blocked " + safeHost(uri));
                            }
                            temp.post(new Runnable() {
                                @Override public void run() { temp.destroy(); }
                            });
                            return true;
                        }

                        @Override public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest req) {
                            return route(req.getUrl());
                        }

                        @Override public void onPageStarted(WebView v, String url, Bitmap favicon) {
                            if (url != null) route(Uri.parse(url));
                        }
                    });
                    WebView.WebViewTransport transport = (WebView.WebViewTransport) resultMsg.obj;
                    transport.setWebView(temp);
                    resultMsg.sendToTarget();
                    return true;
                }
            });
            layout.addView(page, new LinearLayout.LayoutParams(-1, 0, 1));
            setContentView(layout);
            page.loadUrl(start.toString());
        } catch (RuntimeException unavailable) {
            Log.e("Venture", "PicoSignInActivity WebView unavailable", unavailable);
            openBrowser();
        }
    }

    private void openBrowser() {
        if (finished || isFinishing()) return;
        finished = true;
        Log.i("Venture", "PicoSignInActivity openBrowser");
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, start).addCategory(Intent.CATEGORY_BROWSABLE));
        } catch (android.content.ActivityNotFoundException | SecurityException unavailable) {
            Log.w("Venture", "PicoSignInActivity openBrowser failed: " + unavailable.getClass().getSimpleName());
            // The launcher still offers manual sign-in.
        }
        finish();
    }

    private void destroyPage() {
        if (page != null) {
            if (page.getParent() instanceof LinearLayout) ((LinearLayout) page.getParent()).removeView(page);
            page.destroy();
            page = null;
        }
    }

    @Override protected void onDestroy() {
        try {
            CookieManager.getInstance().flush();
        } catch (RuntimeException ignored) {
        }
        destroyPage();
        super.onDestroy();
    }
}
