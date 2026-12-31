// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.os.Binder;

public final class SandboxSessionTest {
    private static void check(boolean value) {
        if (!value) throw new AssertionError("sandbox session invariant");
    }

    private static void reject(String build, String scope, long now) {
        try {
            SandboxSession.begin(build, scope, now);
            throw new AssertionError("accepted stale or overlapping launch");
        } catch (IllegalStateException expected) {
        }
    }

    public static void run() {
        String build = "org.example.game/1-a";
        Binder one = new Binder(), two = new Binder();
        String owner = SandboxSession.scopeFor("first");
        String other = SandboxSession.scopeFor("second");
        check(!owner.equals(other) && owner.equals(SandboxSession.scopeFor("first")));
        check(!SandboxSession.matches(10, one));
        SandboxSession pending = SandboxSession.begin(build, owner, 1);
        reject(build, other, 2);
        check(!SandboxSession.attach(build, 10, one, 120002));
        SandboxSession.cancel(pending);
        check(!SandboxSession.attach(build, 10, one, 2));
        SandboxSession first = SandboxSession.begin(build, owner, 3);
        check(!SandboxSession.attach("org.example.game/2-b", 10, one, 4));
        check(!SandboxSession.attach("org.example.other/1-a", 10, one, 4));
        check(SandboxSession.attach(build, 10, one, 4));
        check(SandboxSession.registration(10, one) == null);
        check(SandboxSession.attach(build, 10, one, 5));
        check(!SandboxSession.attach(build, 11, one, 5));
        check(!SandboxSession.attach(build, 10, two, 5));
        check(!SandboxSession.matches(10, null));
        check(!SandboxSession.reportOnce(10, two));
        check(SandboxSession.reportOnce(10, one));
        check(!SandboxSession.reportOnce(10, one));
        check(SandboxSession.begin(build, owner, 6) == first);
        check(SandboxSession.canReuse(build, owner));
        check(!SandboxSession.canReuse("org.example.other/1-a", owner));
        check(!SandboxSession.canReuse(build, other));
        check(!SandboxSession.canReuse(build, ""));
        reject("org.example.other/1-a", owner, 6);
        reject(build, other, 6);
        reject(build, "", 6);
        SandboxSession.reset();
        check(SandboxSession.canReuse("org.example.other/1-a", owner));
        SandboxSession switched = SandboxSession.begin("org.example.other/1-a", owner, 6);
        check(SandboxSession.attach("org.example.other/1-a", 12, two, 6));
        first.binderDied();
        check(SandboxSession.matches(12, two) && !SandboxSession.matches(10, one));
        switched.binderDied();
        check(SandboxSession.canReuse(build, owner));
        first = SandboxSession.begin(build, owner, 6);
        check(SandboxSession.attach(build, 10, one, 6));
        SandboxSession.revoke("second");
        check(SandboxSession.matches(10, one));
        SandboxSession.revoke("first");
        check(!SandboxSession.matches(10, one));
        reject(build, owner, 6);
        String renewed = SandboxSession.scopeFor("first");
        check(!owner.equals(renewed));
        reject(build, renewed, 6);
        first.binderDied();
        check(!SandboxSession.matches(10, one));
        reject(build, owner, 7);
        SandboxSession next = SandboxSession.begin(build, renewed, 7);
        check(SandboxSession.attach(build, 10, two, 8));
        first.binderDied();
        check(SandboxSession.matches(10, two) && !SandboxSession.matches(10, one));
        next.binderDied();
        SandboxSession waiting = SandboxSession.begin(build, renewed, 9);
        SandboxSession.revoke("first");
        check(!SandboxSession.attach(build, 10, one, 10));
        SandboxSession.cancel(waiting);
        SandboxSession local = SandboxSession.begin(build, "", 11);
        check(SandboxSession.attach(build, 11, two, 12));
        check(SandboxSession.registration(11, two) == null);
        local.binderDied();
        try {
            String activeScope = SandboxSession.scopeFor("store-test");
            org.json.JSONObject storeInfo = new org.json.JSONObject()
                    .put("package", "org.example.game")
                    .put("sha256", "")
                    .put("versionName", "1.0")
                    .put("appId", "123456")
                    .put("binaryId", "654321");
            SandboxSession store = SandboxSession.beginStore(build, activeScope, storeInfo, 1);
            store.binderDied();
            SandboxSession.revoke("store-test");
            org.json.JSONObject localInfo = new org.json.JSONObject()
                    .put("package", "org.example.game")
                    .put("versionName", "1.0")
                    .put("appId", "")
                    .put("binaryId", "")
                    .put("account", "local");
            SandboxSession localLaunch = SandboxSession.beginLocal(build, localInfo, 1);
            localLaunch.binderDied();
        } catch (Exception e) {
            throw new AssertionError("beginStore/beginLocal failed", e);
        }
        System.out.println("PASS sandbox session owner, sign-out, expiry, package, build, PID, Binder, death and reuse");
    }
}
