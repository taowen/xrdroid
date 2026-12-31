// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.content.Context;
import android.os.IBinder;
import android.os.RemoteException;
import android.os.SystemClock;
import android.util.Log;
import java.util.List;
import java.util.HashMap;
import java.util.UUID;
import org.json.JSONObject;

/** Launcher-only registration. Neither the launch record nor its scope travels on Binder. */
public final class SandboxSession implements IBinder.DeathRecipient {
    private static SandboxSession current;
    // Launcher process only. An opaque scope distinguishes owners and
    // sign-in generations without passing account identifiers to a guest.
    private static final HashMap<String, String> scopes = new HashMap<>();
    private final String build;
    private final String scope;
    private final long started;
    private IBinder client;
    private int pid;
    private boolean reported;
    private String registration;

    private static void checkBuild(String build, JSONObject info, long version) throws Exception {
        String prefix = info.getString("package") + "/" + Long.toHexString(version) + "-";
        if (build == null || !build.startsWith(prefix)) throw new SecurityException("Invalid launch build");
    }

    private static String launchRecord(String build, String scope, String account,
                                       JSONObject info, long version) throws Exception {
        return new JSONObject().put("launch", UUID.randomUUID().toString())
                .put("build", build).put("scope", scope).put("account", account)
                .put("package", info.getString("package")).put("versionCode", version)
                .put("versionName", info.optString("versionName", ""))
                .put("appId", info.optString("appId", ""))
                .put("binaryId", info.optString("binaryId", "")).toString();
    }

    public static synchronized SandboxSession beginStore(String build, String scope, JSONObject info,
                                                         long version) throws Exception {
        String owner = null;
        for (java.util.Map.Entry<String, String> entry : scopes.entrySet())
            if (entry.getValue().equals(scope)) owner = entry.getKey();
        if (owner == null) throw new SecurityException("Invalid store launch");
        checkBuild(build, info, version);
        String record = launchRecord(build, scope, owner, info, version);
        SandboxSession session = begin(build, scope);
        if (session.client == null || session.registration == null) session.registration = record;
        return session;
    }

    public static synchronized SandboxSession beginLocal(String build, JSONObject info,
                                                         long version) throws Exception {
        checkBuild(build, info, version);
        String account = info.optString("account", "local");
        if (account.isEmpty()) account = "local";
        String record = launchRecord(build, "", account, info, version);
        SandboxSession session = begin(build, "");
        if (session.client == null || session.registration == null) session.registration = record;
        return session;
    }

    static synchronized String registration(int pid, IBinder client) {
        return matches(pid, client) ? current.registration : null;
    }

    private SandboxSession(String build, String scope, long now) {
        this.build = build;
        this.scope = scope;
        started = now;
    }

    static synchronized String scopeFor(String owner) {
        if (owner == null || owner.isEmpty()) throw new IllegalArgumentException("Missing owner");
        String scope = scopes.get(owner);
        if (scope == null) {
            scope = UUID.randomUUID().toString();
            scopes.put(owner, scope);
        }
        return scope;
    }

    static synchronized void revoke(String owner) {
        scopes.remove(owner);
    }

    private static boolean valid(String scope) {
        return scope != null && (scope.isEmpty() || scopes.containsValue(scope));
    }

    public static SandboxSession begin(String build, String scope) {
        return begin(build, scope, SystemClock.elapsedRealtime());
    }

    static synchronized SandboxSession begin(String build, String scope, long now) {
        if (!valid(scope)) throw new IllegalStateException("账号已退出，请重新启动游戏。");
        if (current != null && current.client == null && now - current.started <= 120000)
            throw new IllegalStateException("游戏正在启动，请稍后重试。");
        if (current != null && current.client != null && current.client.isBinderAlive()) {
            if (current.build.equals(build) && current.scope.equals(scope)) return current;
            throw new IllegalStateException("请先退出正在运行的游戏。");
        }
        return current = new SandboxSession(build, scope, now);
    }

    public static synchronized boolean canReuse(String build, String scope) {
        if (current == null) return true;
        return valid(scope) && current.client != null && current.client.isBinderAlive()
                && current.build.equals(build) && current.scope.equals(scope);
    }

    public static synchronized void reset() {
        if (current == null) return;
        SandboxSession old = current;
        current = null;
        if (old.client != null) {
            try {
                old.client.unlinkToDeath(old, 0);
            } catch (RuntimeException ignored) {
            }
        }
        Log.i("XRdroid", "Sandbox session cleared pid=" + old.pid);
    }

    public static synchronized void cancel(SandboxSession launch) {
        if (current == launch && launch.client == null) current = null;
    }

    static synchronized boolean attach(String build, int pid, IBinder client, long now) {
        SandboxSession launch = current;
        if (launch == null || !valid(launch.scope) || pid <= 0 || client == null || !launch.build.equals(build))
            return false;
        if (launch.client != null)
            return launch.pid == pid && launch.client == client && client.isBinderAlive();
        if (now < launch.started || now - launch.started > 120000) return false;
        try {
            client.linkToDeath(launch, 0);
        } catch (RemoteException dead) {
            return false;
        }
        launch.pid = pid;
        launch.client = client;
        Log.i("XRdroid", "Sandbox session attached pid=" + pid);
        return true;
    }

    static boolean connect(Context context, int pid, String build, IBinder client) {
        if (pid <= 0 || pid == android.os.Process.myPid() || client == null) return false;
        List<ActivityManager.RunningAppProcessInfo> processes =
                context.getSystemService(ActivityManager.class).getRunningAppProcesses();
        if (processes == null) return false;
        for (ActivityManager.RunningAppProcessInfo p : processes) {
            if (p.pid == pid && p.uid == android.os.Process.myUid()
                    && (context.getPackageName() + ":stub1").equals(p.processName))
                return attach(build, pid, client, SystemClock.elapsedRealtime());
        }
        return false;
    }

    static synchronized boolean matches(int pid, IBinder client) {
        return current != null && valid(current.scope) && client != null && current.pid == pid && current.client == client
                && client.isBinderAlive();
    }

    static synchronized boolean reportOnce(int pid, IBinder client) {
        if (!matches(pid, client) || current.reported) return false;
        current.reported = true;
        return true;
    }

    @Override public void binderDied() {
        synchronized (SandboxSession.class) {
            if (current == this) current = null;
        }
        Log.i("XRdroid", "Sandbox session ended pid=" + pid);
    }
}
