// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

public final class SignInOriginTest {
    public static void main(String[] args) {
        if (!SignInOrigin.isStart("https://auth.meta.com/native_sso/confirm?native_app_id=123&state=abc"))
            throw new AssertionError("Meta login must open inside XRdroid");
        for (String url : new String[]{null, "http://auth.meta.com/native_sso/confirm?x",
                "https://auth.meta.com.invalid/native_sso/confirm?x",
                "https://auth.meta.com/other?x", "https://facebook.com/native_sso/confirm?x",
                "intent://auth.meta.com/native_sso/confirm?x", "oculus://success"})
            if (SignInOrigin.isStart(url)) throw new AssertionError(url);
        if (!SignInOrigin.isPico("PICO Interactive", "", "") || !SignInOrigin.isPico("", "Pico", "A92U0")
                || SignInOrigin.isPico("Meta", "Oculus", "Quest")) throw new AssertionError("device");
        for (String url : new String[]{"https://auth.meta.com/native_sso/confirm", "https://www.facebook.com/",
                "https://lookaside.fbsbx.com/", "https://instagram.com:443", "https://accountscenter.meta.com/"})
            if (!SignInOrigin.allowed(url)) throw new AssertionError(url);
        for (String url : new String[]{"http://auth.meta.com", "https://notmeta.com", "https://meta.com.invalid",
                "https://meta.com@other.example", "https://meta.com:8443", "file:///example", "javascript:void(0)"})
            if (SignInOrigin.allowed(url)) throw new AssertionError(url);
    }
}
