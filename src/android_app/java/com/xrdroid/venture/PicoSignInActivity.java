// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.DialogInterface;
import android.content.Intent;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Bundle;
import android.os.Message;
import android.util.Log;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.webkit.CookieManager;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;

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

    private static String extractCallback(Uri uri) {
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
            setResult(RESULT_OK);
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
                !SignInOrigin.isStart(start.toString())) {
            finish();
            return;
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        loadSignIn();
    }

    private void loadSignIn() {
        if (finished || isFinishing() || isDestroyed()) return;
        try {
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
                    if (request.isForMainFrame()) {
                        view.post(new Runnable() {
                            @Override public void run() { if (page == view) showFailure(); }
                        });
                    }
                }

                @Override public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
                    Log.w("Venture", "PicoSignInActivity renderProcessGone didCrash=" + detail.didCrash());
                    // Android also terminates the launcher if a dead renderer is
                    // left unhandled. Never reuse that WebView or its last URL.
                    if (page == view) showFailure();
                    return true;
                }
            });
            page.setWebChromeClient(new WebChromeClient() {
                @Override public boolean onCreateWindow(WebView view, boolean isDialog, boolean isUserGesture,
                                                        Message resultMsg) {
                    final WebView temp;
                    try {
                        temp = new WebView(PicoSignInActivity.this);
                    } catch (RuntimeException unavailable) {
                        view.post(new Runnable() {
                            @Override public void run() { if (page == view) showFailure(); }
                        });
                        return false;
                    }
                    temp.setWebViewClient(new WebViewClient() {
                        private boolean handled;

                        @Override public boolean onRenderProcessGone(WebView popup, RenderProcessGoneDetail detail) {
                            if (!handled) {
                                handled = true;
                                popup.destroy();
                                if (page == view) showFailure();
                            }
                            return true;
                        }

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
            setContentView(page);
            page.loadUrl(start.toString());
        } catch (RuntimeException unavailable) {
            Log.w("Venture", "Sign-in WebView unavailable: " + unavailable.getClass().getSimpleName());
            showFailure();
        }
    }

    private void showFailure() {
        destroyPage();
        if (finished || isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this)
                .setMessage(R.string.sign_in_unavailable)
                .setPositiveButton(R.string.sign_in_retry, new DialogInterface.OnClickListener() {
                    @Override public void onClick(DialogInterface dialog, int which) { loadSignIn(); }
                })
                .setNegativeButton(android.R.string.cancel, new DialogInterface.OnClickListener() {
                    @Override public void onClick(DialogInterface dialog, int which) { finish(); }
                })
                .setOnCancelListener(new DialogInterface.OnCancelListener() {
                    @Override public void onCancel(DialogInterface dialog) { finish(); }
                }).show();
    }

    private void destroyPage() {
        if (page != null) {
            if (page.getParent() instanceof ViewGroup) ((ViewGroup) page.getParent()).removeView(page);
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
