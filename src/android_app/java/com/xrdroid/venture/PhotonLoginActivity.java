// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.util.Base64;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.CookieManager;
import android.webkit.JavascriptInterface;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import com.xrdroid.sandbox.GameStore;
import com.xrdroid.sandbox.PhotonSession;

import org.json.JSONObject;
import org.json.JSONTokener;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Ported from arctrl PhotonLoginActivity: sign-in for games that authenticate
 * against a service we cannot mint credentials for.
 *
 * Photon has no account of its own: the Android client asks the Meta platform
 * for a token and then trades it at Photon's backend. Neither step is
 * reproducible inside the sandbox, but the desktop web portal exposes the same
 * exchange behind a browser sign-in, so XRdroid runs that sign-in itself, keeps
 * the resulting session and hands it to the guest (PhotonSession) before the
 * game starts.
 */
public final class PhotonLoginActivity extends Activity {
    private static final String TAG = "PhotonLogin";

    private static final int PROBE_TIMEOUT_MS = 8000;
    private static final int EXCHANGE_TIMEOUT_MS = 20000;

    private static final String PORTAL_ORIGIN = "https://photon-xr.com";
    private static final String PHOTON_START_URL = "https://photon-xr.com/auth/android/start";
    private static final String CALLBACK_HOST = "photon-xr.com";
    private static final String META_SSO_URL = "https://auth.oculus.com/sso/";
    private static final String SSO_URL_PREFIX = "https://auth.oculus.com/";
    private static final String EXCHANGE_URL = "https://api.photon-xr.com/api/v1/creator/meta/web";
    private static final String EXCHANGE_USER_AGENT = "PhotonAndroid/1.0.1";
    // Photon's Android sign-in flow only runs for an Android browser identity,
    // and WebView's own marker can be refused by the portal.
    private static final String MOBILE_USER_AGENT =
            "Mozilla/5.0 (Linux; Android 15; Pixel 8) AppleWebKit/537.36 " +
            "(KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36";
    private static final String CAPTURE_WATCH_SCRIPT =
            "(function(){" +
            "if(window.__photonXrdroidWatch)return;window.__photonXrdroidWatch=true;" +
            "function report(){try{var h=String(window.location.href||'');" +
            "var code=h.indexOf('code=')!==-1&&h.indexOf('org_scoped_id=')!==-1;" +
            "var tok=h.indexOf('accessToken=')!==-1||h.indexOf('access_token=')!==-1;" +
            "if((code||tok)&&window.PhotonXrdroid&&window.PhotonXrdroid.callback)" +
            "window.PhotonXrdroid.callback(h);}catch(e){}}" +
            "report();" +
            "window.addEventListener('hashchange',report);" +
            "window.addEventListener('popstate',report);" +
            "setInterval(report,400);" +
            "function scan(){try{var ls=window.localStorage;if(!ls)return;" +
            "var b=ls.getItem('bear-storage');" +
            "if(b&&(b.indexOf('accessToken')!==-1||b.indexOf('access_token')!==-1)&&window.PhotonXrdroid)window.PhotonXrdroid.session(b);" +
            "for(var i=0;i<ls.length;i++){var k=ls.key(i);if(k==='bear-storage')continue;" +
            "var v=ls.getItem(k);if(v&&(v.indexOf('accessToken')!==-1||v.indexOf('access_token')!==-1)&&window.PhotonXrdroid)window.PhotonXrdroid.session(v);}" +
            "}catch(e){}}scan();setInterval(scan,1500);})()";

    private FrameLayout root;
    private WebView webView;
    private TextView status;
    private View networkBlocker;
    private TextView blockerBody;
    private boolean finished;
    private boolean callbackInProgress;
    private String lastError;
    private String expectedState;

    public static Intent intent(android.content.Context context) {
        return new Intent(context, PhotonLoginActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    }

    private static final class ParsedCallback {
        final String code;
        final String orgScopedId;
        final String state;
        final PhotonSession.Tokens tokens;

        ParsedCallback(String code, String orgScopedId, String state, PhotonSession.Tokens tokens) {
            this.code = code;
            this.orgScopedId = orgScopedId;
            this.state = state;
            this.tokens = tokens;
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        buildUi();
        if (PhotonSession.isSignedIn(this)) {
            Log.i(TAG, "Photon session is already valid, skipping sign-in");
            completeSignIn();
            return;
        }
        openSignIn();
    }

    private void buildUi() {
        root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);

        status = new TextView(this);
        status.setTextColor(Color.WHITE);
        status.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f);
        status.setPadding(dp(24), dp(16), dp(24), dp(16));
        status.setGravity(Gravity.CENTER);

        networkBlocker = buildNetworkBlocker();
        networkBlocker.setVisibility(View.GONE);

        attachWebView();
        root.addView(status, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(72), Gravity.BOTTOM));
        FrameLayout.LayoutParams blockerParams = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
        blockerParams.bottomMargin = dp(72);
        root.addView(networkBlocker, blockerParams);
        setContentView(root);
    }

    private void attachWebView() {
        if (webView != null || root == null) return;
        try {
            WebView view = new WebView(this);
            view.setBackgroundColor(Color.BLACK);
            WebSettings settings = view.getSettings();
            settings.setJavaScriptEnabled(true);
            settings.setDomStorageEnabled(true);
            settings.setDatabaseEnabled(true);
            settings.setMediaPlaybackRequiresUserGesture(false);
            settings.setLoadWithOverviewMode(true);
            settings.setUseWideViewPort(true);
            settings.setAllowFileAccess(false);
            settings.setAllowContentAccess(false);
            settings.setUserAgentString(MOBILE_USER_AGENT);
            CookieManager cookies = CookieManager.getInstance();
            cookies.setAcceptCookie(true);
            cookies.setAcceptThirdPartyCookies(view, true);
            view.addJavascriptInterface(new StorageBridge(), "PhotonXrdroid");
            view.setWebViewClient(new LoginClient());
            FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
            params.bottomMargin = dp(72);
            root.addView(view, 0, params);
            webView = view;
        } catch (RuntimeException unavailable) {
            Log.w(TAG, "Sign-in WebView unavailable", unavailable);
            showBlocker(getString(R.string.sign_in_unavailable));
        }
    }

    private void detachWebView() {
        WebView view = webView;
        webView = null;
        if (view == null) return;
        if (view.getParent() instanceof ViewGroup) ((ViewGroup) view.getParent()).removeView(view);
        view.destroy();
    }

    private void openSignIn() {
        if (finished || isFinishing() || isDestroyed()) return;
        if (webView == null) attachWebView();
        if (webView == null) return;
        final String state = generateState();
        expectedState = state;
        final String loginUrl = PHOTON_START_URL + "?v=2&provider=meta&state=" + state;
        showBlocker(null);
        showStatus(R.string.photon_sign_in_checking_network);
        new Thread(new Runnable() {
            @Override public void run() {
                final boolean reachable = probeUrl(loginUrl) && probeUrl(META_SSO_URL);
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        if (finished || isFinishing() || isDestroyed()) return;
                        if (reachable && webView != null) {
                            showStatus(R.string.photon_sign_in_opening);
                            webView.loadUrl(loginUrl);
                        } else {
                            showNetworkUnavailable();
                        }
                    }
                });
            }
        }, "PhotonNetworkProbe").start();
    }

    private static String generateState() {
        byte[] bytes = new byte[32];
        new SecureRandom().nextBytes(bytes);
        return Base64.encodeToString(bytes, Base64.URL_SAFE | Base64.NO_PADDING | Base64.NO_WRAP);
    }

    /** True when the host answers at all; any HTTP status proves the route works. */
    private static boolean probeUrl(String url) {
        HttpURLConnection connection = null;
        try {
            connection = (HttpURLConnection) new URL(url).openConnection();
            connection.setRequestMethod("GET");
            connection.setConnectTimeout(PROBE_TIMEOUT_MS);
            connection.setReadTimeout(PROBE_TIMEOUT_MS);
            connection.setInstanceFollowRedirects(false);
            connection.setRequestProperty("User-Agent", MOBILE_USER_AGENT);
            int code = connection.getResponseCode();
            Log.i(TAG, "Sign-in host probe " + Uri.parse(url).getHost() + " answered HTTP " + code);
            return true;
        } catch (Exception error) {
            Log.w(TAG, "Sign-in host probe failed for " + safeHost(url) + ": " + error.getMessage());
            return false;
        } finally {
            if (connection != null) connection.disconnect();
        }
    }

    private static String safeHost(String url) {
        try {
            String host = Uri.parse(url).getHost();
            return host == null ? "" : host;
        } catch (Exception e) {
            return "";
        }
    }

    private void showNetworkUnavailable() {
        showStatus(R.string.photon_sign_in_network_unavailable);
        showBlocker(getString(R.string.photon_sign_in_network_help));
    }

    private View buildNetworkBlocker() {
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setGravity(Gravity.CENTER);
        layout.setBackgroundColor(Color.BLACK);
        layout.setPadding(dp(32), dp(24), dp(32), dp(24));

        TextView title = new TextView(this);
        title.setTextColor(Color.WHITE);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22f);
        title.setGravity(Gravity.CENTER);
        title.setText(R.string.photon_sign_in_vpn_title);

        blockerBody = new TextView(this);
        blockerBody.setTextColor(Color.parseColor("#B0BEC5"));
        blockerBody.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f);
        blockerBody.setGravity(Gravity.CENTER);
        blockerBody.setPadding(0, dp(8), 0, dp(14));

        TextView retry = new TextView(this);
        retry.setTextColor(Color.WHITE);
        retry.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f);
        retry.setGravity(Gravity.CENTER);
        retry.setPadding(dp(18), dp(8), dp(18), dp(8));
        GradientDrawable background = new GradientDrawable();
        background.setCornerRadius(dp(30));
        background.setColor(Color.parseColor("#1976D2"));
        retry.setBackground(background);
        retry.setClickable(true);
        retry.setFocusable(true);
        retry.setText(R.string.photon_sign_in_check_again);
        retry.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { openSignIn(); }
        });

        layout.addView(title, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        layout.addView(blockerBody, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        layout.addView(retry, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return layout;
    }

    /** Null hides the blocker and shows the page; a message replaces the page with an explanation. */
    private void showBlocker(String message) {
        if (message == null) {
            networkBlocker.setVisibility(View.GONE);
            if (webView != null) webView.setVisibility(View.VISIBLE);
            return;
        }
        blockerBody.setText(message);
        if (webView != null) webView.setVisibility(View.INVISIBLE);
        networkBlocker.setVisibility(View.VISIBLE);
    }

    private void showStatus(int resource) {
        showStatus(getString(resource));
    }

    private void showStatus(CharSequence text) {
        status.setText(text);
    }

    @Override public void onBackPressed() {
        if (!finished && webView != null && webView.canGoBack()) {
            webView.goBack();
            return;
        }
        cancelSignIn();
    }

    private void cancelSignIn() {
        if (finished) return;
        finished = true;
        GameStore.clearPendingPhotonLaunch();
        setResult(RESULT_CANCELED);
        finish();
    }

    private void handleCallback(final ParsedCallback parsed) {
        if (finished || callbackInProgress) return;
        callbackInProgress = true;
        String returnedState = parsed.state;
        if (returnedState != null && !returnedState.isEmpty() && expectedState != null
                && !returnedState.equals(expectedState)) {
            Log.w(TAG, "Callback state does not match the sign-in attempt, continuing with exchange");
        }
        if (parsed.tokens != null) {
            finishWithSession(parsed.tokens);
            return;
        }
        if (isEmpty(parsed.code) || isEmpty(parsed.orgScopedId)) {
            callbackInProgress = false;
            showStatus(R.string.photon_sign_in_missing_params);
            Log.w(TAG, "Callback without code/org_scoped_id");
            return;
        }
        showStatus(R.string.photon_sign_in_exchanging);
        final String code = parsed.code;
        final String org = parsed.orgScopedId;
        new Thread(new Runnable() {
            @Override public void run() {
                final PhotonSession.Tokens tokens = exchange(code, org);
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        if (finished || isFinishing()) return;
                        if (tokens == null) {
                            callbackInProgress = false;
                            String detail = lastError == null ? "" : lastError;
                            showStatus(getString(R.string.photon_sign_in_exchange_failed, detail));
                            return;
                        }
                        finishWithSession(tokens);
                    }
                });
            }
        }, "PhotonSessionExchange").start();
    }

    private void finishWithSession(PhotonSession.Tokens tokens) {
        if (finished) return;
        if (!PhotonSession.write(this, tokens)) {
            callbackInProgress = false;
            showStatus(R.string.photon_sign_in_store_failed);
            return;
        }
        completeSignIn();
    }

    private void completeSignIn() {
        if (finished) return;
        finished = true;
        setResult(RESULT_OK);
        String error = GameStore.resumePhotonLaunch(this);
        if (error != null) {
            Log.w(TAG, "Game launch failed: " + error);
            Toast.makeText(this, error, Toast.LENGTH_LONG).show();
        }
        finish();
    }

    /**
     * Captures Meta's result from either the Photon start flow
     * (`/auth/android/complete#...` or `/auth/meta/callback#...`) or a direct
     * token redirect. Both the query and fragment are inspected; Photon puts
     * the OAuth result in the fragment.
     */
    private static ParsedCallback parseCallback(String rawUrl) {
        Uri uri;
        try {
            uri = Uri.parse(rawUrl);
        } catch (Exception e) {
            return null;
        }
        Map<String, String> params = new LinkedHashMap<>();
        collectParams(params, uri.getEncodedQuery());
        String rawFragment = uri.getEncodedFragment();
        if (isEmpty(rawFragment)) rawFragment = uri.getFragment();
        if (!isEmpty(rawFragment)) {
            String fragment = rawFragment.startsWith("#") ? rawFragment.substring(1) : rawFragment;
            if (fragment.indexOf('=') >= 0) collectParams(params, fragment);
            // Photon's legacy browser hand-off encodes the OAuth result as base64 JSON.
            JSONObject json = null;
            String[] candidates = {fragment, decode(fragment)};
            for (String candidate : candidates) {
                if (json != null) break;
                try {
                    String normalized = candidate.replace('-', '+').replace('_', '/');
                    byte[] bytes = Base64.decode(normalized, Base64.DEFAULT);
                    json = new JSONObject(new String(bytes, StandardCharsets.UTF_8));
                } catch (Exception ignored) {
                }
            }
            if (json != null) {
                PhotonSession.Tokens tokens = tokensFrom(json);
                if (tokens != null) return new ParsedCallback(null, null, null, tokens);
                putIfAbsent(params, "code", json.optString("code"));
                putIfAbsent(params, "org_scoped_id", json.optString("org_scoped_id"));
                putIfAbsent(params, "state", json.optString("state"));
            }
        }
        String access = firstNonEmpty(params.get("accessToken"), params.get("access_token"));
        String refresh = firstNonEmpty(params.get("refreshToken"), params.get("refresh_token"));
        if (!access.isEmpty() && !refresh.isEmpty()) {
            return new ParsedCallback(null, null, params.get("state"),
                    new PhotonSession.Tokens(access, refresh));
        }
        String code = emptyToNull(params.get("code"));
        String org = emptyToNull(params.get("org_scoped_id"));
        if (code != null && org != null) return new ParsedCallback(code, org, params.get("state"), null);
        return null;
    }

    private static void collectParams(Map<String, String> params, String encoded) {
        if (isEmpty(encoded)) return;
        String body = encoded;
        while (body.startsWith("?") || body.startsWith("#")) body = body.substring(1);
        for (String part : body.split("&")) {
            int separator = part.indexOf('=');
            if (separator <= 0) continue;
            String key = decode(part.substring(0, separator));
            String value = decode(part.substring(separator + 1));
            if (!key.isEmpty()) params.put(key, value);
        }
    }

    private static String decode(String value) {
        try {
            return Uri.decode(value);
        } catch (Exception e) {
            return value;
        }
    }

    private static void putIfAbsent(Map<String, String> params, String key, String value) {
        if (isEmpty(value) || !isEmpty(params.get(key))) return;
        params.put(key, value);
    }

    private static boolean isEmpty(String value) {
        return value == null || value.isEmpty();
    }

    private static String emptyToNull(String value) {
        return isEmpty(value) ? null : value;
    }

    private static String firstNonEmpty(String first, String second) {
        if (!isEmpty(first)) return first;
        return second == null ? "" : second;
    }

    /** Parses only callbacks belonging to Photon's sign-in origin. */
    private static ParsedCallback captureCallback(String rawUrl) {
        Uri uri;
        try {
            uri = Uri.parse(rawUrl);
        } catch (Exception e) {
            return null;
        }
        String host = uri.getHost();
        if (host == null || !(host.equals(CALLBACK_HOST) || host.endsWith("." + CALLBACK_HOST))) return null;
        return parseCallback(rawUrl);
    }

    private PhotonSession.Tokens exchange(String code, String orgScopedId) {
        HttpURLConnection connection = null;
        try {
            connection = (HttpURLConnection) new URL(EXCHANGE_URL).openConnection();
            connection.setRequestMethod("POST");
            connection.setConnectTimeout(EXCHANGE_TIMEOUT_MS);
            connection.setReadTimeout(EXCHANGE_TIMEOUT_MS);
            connection.setDoOutput(true);
            connection.setRequestProperty("Content-Type", "application/json");
            connection.setRequestProperty("User-Agent", EXCHANGE_USER_AGENT);
            JSONObject body = new JSONObject()
                    .put("code", code)
                    .put("org_scoped_id", orgScopedId);
            OutputStream output = connection.getOutputStream();
            try {
                output.write(body.toString().getBytes(StandardCharsets.UTF_8));
            } finally {
                output.close();
            }
            int statusCode = connection.getResponseCode();
            InputStream input = statusCode >= 200 && statusCode < 300
                    ? connection.getInputStream() : connection.getErrorStream();
            String text = readText(input);
            Log.i(TAG, "Photon session exchange HTTP " + statusCode);
            if (statusCode < 200 || statusCode >= 300) {
                lastError = "HTTP " + statusCode;
                return null;
            }
            return tokensFrom(new JSONObject(text));
        } catch (Exception error) {
            lastError = error.getMessage();
            Log.w(TAG, "Photon session exchange failed", error);
            return null;
        } finally {
            if (connection != null) connection.disconnect();
        }
    }

    private static String readText(InputStream input) throws Exception {
        if (input == null) return "";
        try (InputStream stream = input) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[8192];
            for (int n; (n = stream.read(buffer)) > 0;) out.write(buffer, 0, n);
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        }
    }

    private static PhotonSession.Tokens tokensFrom(JSONObject root) {
        PhotonSession.Tokens tokens = pair(root);
        if (tokens != null) return tokens;
        JSONObject state = root.optJSONObject("state");
        if (state != null) {
            tokens = pair(state.optJSONObject("tokens"));
            if (tokens != null) return tokens;
        }
        tokens = pair(root.optJSONObject("tokens"));
        if (tokens != null) return tokens;
        tokens = pair(root.optJSONObject("data"));
        if (tokens != null) return tokens;
        if (state != null) {
            tokens = pair(state);
            if (tokens != null) return tokens;
        }
        return null;
    }

    private static PhotonSession.Tokens pair(JSONObject source) {
        if (source == null) return null;
        String access = firstNonEmpty(source.optString("accessToken"), source.optString("access_token"));
        String refresh = firstNonEmpty(source.optString("refreshToken"), source.optString("refresh_token"));
        return !access.isEmpty() && !refresh.isEmpty()
                ? new PhotonSession.Tokens(access, refresh) : null;
    }

    /** Handles JSON text whose value may itself be a quoted JSON string. */
    private static PhotonSession.Tokens tokensFromRaw(String raw) {
        Object value = null;
        try {
            value = new JSONTokener(raw).nextValue();
        } catch (Exception ignored) {
        }
        for (int depth = 0; value instanceof String && depth < 3; ++depth) {
            try {
                value = new JSONTokener((String) value).nextValue();
            } catch (Exception e) {
                value = null;
            }
        }
        return value instanceof JSONObject ? tokensFrom((JSONObject) value) : null;
    }

    private final class StorageBridge {
        @JavascriptInterface public void callback(final String rawUrl) {
            runOnUiThread(new Runnable() {
                @Override public void run() {
                    if (finished || callbackInProgress) return;
                    ParsedCallback parsed = captureCallback(rawUrl);
                    if (parsed == null) return;
                    Log.i(TAG, "Captured sign-in callback from page script");
                    handleCallback(parsed);
                }
            });
        }

        @JavascriptInterface public void session(final String raw) {
            runOnUiThread(new Runnable() {
                @Override public void run() {
                    if (finished) return;
                    PhotonSession.Tokens tokens = tokensFromRaw(raw);
                    if (tokens != null) finishWithSession(tokens);
                }
            });
        }
    }

    private final class LoginClient extends WebViewClient {
        @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
            return intercept(request.getUrl() == null ? "" : request.getUrl().toString());
        }

        @SuppressWarnings("deprecation")
        @Override public boolean shouldOverrideUrlLoading(WebView view, String url) {
            return intercept(url);
        }

        @Override public void onPageStarted(WebView view, String url, Bitmap favicon) {
            super.onPageStarted(view, url, favicon);
            Log.i(TAG, "Page started host=" + safeHost(url));
            if (finished || url == null) return;
            ParsedCallback parsed = captureCallback(url);
            if (parsed == null) return;
            Log.i(TAG, "Captured sign-in callback on page start");
            view.stopLoading();
            handleCallback(parsed);
        }

        @Override public void onPageFinished(WebView view, String url) {
            super.onPageFinished(view, url);
            Log.i(TAG, "Page finished host=" + safeHost(url));
            if (finished || url == null) return;
            ParsedCallback parsed = captureCallback(url);
            if (parsed != null) {
                Log.i(TAG, "Captured sign-in callback on page finish");
                handleCallback(parsed);
                return;
            }
            if (!url.startsWith(SSO_URL_PREFIX) && !url.startsWith(PORTAL_ORIGIN)) return;
            view.evaluateJavascript(CAPTURE_WATCH_SCRIPT, null);
        }

        @Override public void onReceivedError(WebView view, WebResourceRequest request, WebResourceError error) {
            super.onReceivedError(view, request, error);
            Log.w(TAG, "Page error " + error.getErrorCode() + " " + error.getDescription()
                    + " for " + request.getUrl());
            if (!request.isForMainFrame() || finished || isFinishing()) return;
            // The route can drop between the probe and the page load, so treat
            // a transport failure on the page itself as an unreachable host.
            switch (error.getErrorCode()) {
                case WebViewClient.ERROR_HOST_LOOKUP:
                case WebViewClient.ERROR_CONNECT:
                case WebViewClient.ERROR_TIMEOUT:
                case WebViewClient.ERROR_IO:
                case WebViewClient.ERROR_FAILED_SSL_HANDSHAKE:
                    showNetworkUnavailable();
                    break;
                default:
                    break;
            }
        }

        @Override public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
            Log.w(TAG, "WebView renderer gone crashed=" + detail.didCrash());
            if (webView == view) {
                detachWebView();
                showBlocker(getString(R.string.sign_in_unavailable));
            }
            return true;
        }

        private boolean intercept(String url) {
            ParsedCallback parsed = captureCallback(url);
            if (parsed == null) return false;
            Log.i(TAG, "Captured sign-in callback by navigation");
            handleCallback(parsed);
            return true;
        }
    }

    @Override protected void onDestroy() {
        try {
            CookieManager.getInstance().flush();
        } catch (RuntimeException ignored) {
        }
        detachWebView();
        super.onDestroy();
    }

    private int dp(int value) {
        return (int) (value * getResources().getDisplayMetrics().density);
    }
}
