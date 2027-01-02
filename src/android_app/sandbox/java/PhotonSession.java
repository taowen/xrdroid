// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.util.Base64;
import android.util.Log;
import java.io.File;
import java.net.URLDecoder;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.json.JSONObject;

/**
 * Ported from arctrl PhotonSession: Photon keeps its account session in Unity
 * PlayerPrefs. The game only stores what its own login produced, so the
 * launcher obtains a real session through the WebView sign-in
 * (PhotonLoginActivity) and hands it over by writing the same entries.
 *
 * Unity URL-encodes both names and values when it persists PlayerPrefs, e.g.
 * `2026%2F02%2F04` for a date value. The entries written here follow that
 * encoding or the client reads a different value than the one it wrote.
 */
public final class PhotonSession {
    public static final String PACKAGE_NAME = "com.interdime.photon";
    private static final String TAG = "PhotonSession";
    private static final String PREFERENCES_NAME = "com.interdime.photon.v2.playerprefs";
    private static final String KEY_ACCESS = "accessToken";
    private static final String KEY_REFRESH = "refreshToken";
    private static final String PACKAGE_ROOT = "virtual/default/" + PACKAGE_NAME;
    /** Treat a session that is about to lapse as already gone; signing in takes longer than that. */
    private static final long SIGN_IN_SKEW_MS = 5 * 60 * 1000L;
    private static final String EMPTY_PREFERENCES =
            "<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<map>\n</map>\n";
    private static final Pattern ACCESS_ENTRY = entryPattern(KEY_ACCESS);
    private static final Pattern REFRESH_ENTRY = entryPattern(KEY_REFRESH);

    public static final class Tokens {
        public final String access;
        public final String refresh;

        public Tokens(String access, String refresh) {
            this.access = access;
            this.refresh = refresh;
        }
    }

    private PhotonSession() {}

    public static boolean isPhoton(String packageName) {
        return PACKAGE_NAME.equals(packageName);
    }

    /** Whether launching this package has to go through the WebView sign-in first. */
    public static boolean needsSignIn(Context context, String packageName) {
        return isPhoton(packageName) && !isSignedIn(context);
    }

    /**
     * True when the stored session can still be turned into a fresh access
     * token. The client renews the access token from the refresh token on its
     * own, so only the refresh token decides whether launching is worthwhile.
     * Values that are not JWTs cannot be dated here and are left to the client.
     */
    public static boolean isSignedIn(Context context) {
        Tokens tokens = read(context);
        if (tokens == null) return false;
        long expiresAt = expiry(tokens.refresh);
        if (expiresAt == 0L) return true;
        long remaining = expiresAt - System.currentTimeMillis();
        if (remaining <= SIGN_IN_SKEW_MS) {
            Log.i(TAG, "Photon session has " + (remaining / 1000L) + "s left, sign-in required");
            return false;
        }
        return true;
    }

    public static Tokens read(Context context) {
        File file = preferencesFile(context);
        if (!file.isFile()) return null;
        String xml;
        try {
            xml = new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
        } catch (Exception e) {
            Log.w(TAG, "Cannot read Photon preferences", e);
            return null;
        }
        String access = entryValue(xml, ACCESS_ENTRY);
        String refresh = entryValue(xml, REFRESH_ENTRY);
        return access == null || refresh == null ? null : new Tokens(access, refresh);
    }

    public static boolean write(Context context, Tokens tokens) {
        try {
            File file = preferencesFile(context);
            File parent = file.getParentFile();
            if (parent != null) parent.mkdirs();
            String existing = file.isFile()
                    ? new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8)
                    : EMPTY_PREFERENCES;
            String xml = existing.contains("<map") ? existing : EMPTY_PREFERENCES;
            xml = upsertEntry(xml, KEY_ACCESS, encode(tokens.access));
            xml = upsertEntry(xml, KEY_REFRESH, encode(tokens.refresh));
            File staging = new File(parent, file.getName() + ".tmp");
            Files.write(staging.toPath(), xml.getBytes(StandardCharsets.UTF_8));
            if (!staging.renameTo(file)) {
                Files.write(file.toPath(), xml.getBytes(StandardCharsets.UTF_8));
                staging.delete();
            }
            Log.i(TAG, "Photon session written accessLength=" + tokens.access.length()
                    + " refreshLength=" + tokens.refresh.length());
            return true;
        } catch (Exception e) {
            Log.w(TAG, "Cannot write Photon session", e);
            return false;
        }
    }

    private static long expiry(String token) {
        String[] parts = token.split("\\.");
        if (parts.length != 3) return 0L;
        try {
            byte[] raw = Base64.decode(parts[1], Base64.URL_SAFE | Base64.NO_PADDING | Base64.NO_WRAP);
            long seconds = new JSONObject(new String(raw, StandardCharsets.UTF_8)).optLong("exp");
            return seconds > 0L ? seconds * 1000L : 0L;
        } catch (Exception e) {
            return 0L;
        }
    }

    private static File preferencesFile(Context context) {
        File root = new File(context.getDataDir(), PACKAGE_ROOT);
        return new File(new File(root, "shared_prefs"), PREFERENCES_NAME + ".xml");
    }

    private static Pattern entryPattern(String name) {
        return Pattern.compile("<string name=\"" + Pattern.quote(name) + "\">([^<]*)</string>");
    }

    private static String entryValue(String xml, Pattern pattern) {
        Matcher matcher = pattern.matcher(xml);
        if (!matcher.find()) return null;
        String raw = matcher.group(1);
        if (raw.trim().isEmpty()) return null;
        try {
            return URLDecoder.decode(raw, "UTF-8");
        } catch (Exception e) {
            return raw;
        }
    }

    private static String upsertEntry(String xml, String name, String encodedValue) {
        String openTag = "<string name=\"" + name + "\">";
        String element = openTag + encodedValue + "</string>";
        int start = xml.indexOf(openTag);
        if (start >= 0) {
            int close = xml.indexOf("</string>", start);
            if (close >= 0) return xml.substring(0, start) + element + xml.substring(close + 9);
        }
        int mapEnd = xml.lastIndexOf("</map>");
        if (mapEnd < 0) return EMPTY_PREFERENCES;
        return xml.substring(0, mapEnd) + "    " + element + "\n" + xml.substring(mapEnd);
    }

    private static String encode(String value) {
        try {
            return URLEncoder.encode(value, "UTF-8").replace("+", "%20");
        } catch (Exception e) {
            return value;
        }
    }
}
