// SPDX-License-Identifier: GPL-3.0-or-later
package com.vdesk;

import com.sanbuff.virtual.VApp;
import java.io.IOException;
import java.util.zip.ZipFile;
import org.json.JSONException;
import org.json.JSONObject;

/** Only report compatibility for a WebView bundled in the selected archive.
 * Never load the library, retain offsets or inspect a running process. */
final class ChromiumSslDb {
    private ChromiumSslDb() {}

    private static boolean locateNative(String apk, String entry) throws JSONException {
        Object value = VApp.nativeExc(VApp.NC_CHROMIUM_LOCATE, apk, entry == null ? "" : entry, null);
        return value instanceof String && !new JSONObject((String) value).has("error");
    }

    static String summary(String apk) {
        if (apk == null) return "未指定安装包";
        try (ZipFile zip = new ZipFile(apk)) {
            for (String abi : android.os.Build.SUPPORTED_ABIS) {
                String entry = "lib/" + abi + "/libwebviewchromium.so";
                if (zip.getEntry(entry) != null)
                    return locateNative(apk, entry) ? "内置 WebView 可识别" : "内置 WebView 未识别";
            }
            return "安装包未包含独立 WebView 库";
        } catch (IOException | JSONException | RuntimeException error) {
            return "无法检查安装包";
        }
    }
}
