// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.app.Service;
import android.content.Intent;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.os.Process;
import android.os.RemoteException;
import android.os.SystemClock;
import android.widget.Toast;
import com.xrdroid.sandbox.GameStore;
import java.util.List;

/**
 * The Meta Platform broker for games running in Venture's in-app sandbox
 * (:stub1). The game's Platform loader binds this service (PlatformBroker in
 * the game's dex) and sends the requests the PC runtime sends over its pipe.
 * Calls are authorized by the in-process SandboxSession launch record and live
 * :stub1 process Binder, without any APK signature check, and forwarded to
 * Meta through Native.sandboxRequest and CredentialBroker so the account's
 * Meta session never leaves the launcher process.
 */
public final class PlatformService extends Service {
    static final String DESCRIPTOR = "org.venture_emu.platform.Broker";
    static final int CALL = IBinder.FIRST_CALL_TRANSACTION;
    static final int ATTACH_SANDBOX = CALL + 1;
    private static final int SANDBOX_CALL = CALL + 2;
    // ErrorCode::identity_mismatch (hle/ovrplatform/provider.h).
    private static final String REFUSED = "{\"error\":-20005}";
    private static final String BAD_SESSION = "{\"error\":-20005,\"localStage\":\"session\"}";
    private static final String NO_REGISTRATION = "{\"error\":-20005,\"localStage\":\"registry\"}";
    private static final java.util.concurrent.atomic.AtomicBoolean refusedGuest =
            new java.util.concurrent.atomic.AtomicBoolean();

    static boolean takeGuestRefusal() {
        return refusedGuest.getAndSet(false);
    }

    // Only the registered guest can request this fixed, non-interactive notice.
    // A modal Android dialog can trap controller focus in an immersive game.
    private long nextCheckoutNotice;

    private void showCheckoutNotice(final int pid, final IBinder client) {
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                long now = SystemClock.elapsedRealtime();
                if (now < nextCheckoutNotice || SandboxSession.registration(pid, client) == null) return;
                nextCheckoutNotice = now + 6000;
                Toast.makeText(PlatformService.this, R.string.quest_checkout_notice, Toast.LENGTH_LONG).show();
            }
        });
    }

    private final Binder binder = new Binder() {
        @Override
        protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws RemoteException {
            if (code != CALL && code != ATTACH_SANDBOX && code != SANDBOX_CALL) return super.onTransact(code, data, reply, flags);
            data.enforceInterface(DESCRIPTOR);
            int uid = Binder.getCallingUid();
            int pid = Binder.getCallingPid();
            boolean local = uid == android.os.Process.myUid();
            if (code == ATTACH_SANDBOX) {
                boolean attached = local && attachSandbox(pid, data.readString(), data.readStrongBinder());
                reply.writeNoException();
                reply.writeInt(attached ? 1 : 0);
                return true;
            }
            String request = data.readString();
            String answer = REFUSED;
            if (code == SANDBOX_CALL && local && request != null) {
                IBinder client = data.readStrongBinder();
                String record = SandboxSession.registration(pid, client);
                answer = BAD_SESSION;
                if (record != null) {
                    long identity = Binder.clearCallingIdentity();
                    try {
                        String result;
                        if ("{\"op\":\"checkout_notice\"}".equals(request)) {
                            showCheckoutNotice(pid, client);
                            result = "{\"error\":0}";
                        } else {
                            Native.ensure(PlatformService.this);
                            result = Native.sandboxRequest(record, request);
                        }
                        if (record.equals(SandboxSession.registration(pid, client)))
                            answer = result != null ? result : NO_REGISTRATION;
                    } finally {
                        Binder.restoreCallingIdentity(identity);
                    }
                }
                if ((BAD_SESSION.equals(answer) || NO_REGISTRATION.equals(answer))
                        && SandboxSession.reportOnce(pid, client)) {
                    refusedGuest.set(true);
                    android.util.Log.w("XRdroid", "Platform refused unregistered sandbox request");
                }
            }
            reply.writeNoException();
            reply.writeString(answer);
            return true;
        }
    };

    @Override
    public IBinder onBind(Intent intent) {
        return binder;
    }

    @Override
    public boolean onUnbind(Intent intent) {
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                if (GameStore.isLaunching() || DownloadService.isActive()
                        || VentureActivity.isVisibleNow() || VentureActivity.isSmokeMode()) {
                    return;
                }
                ActivityManager am = getSystemService(ActivityManager.class);
                if (am != null) {
                    List<ActivityManager.RunningAppProcessInfo> running = am.getRunningAppProcesses();
                    if (running != null) {
                        String stubName = getPackageName() + ":stub1";
                        int uid = Process.myUid();
                        for (ActivityManager.RunningAppProcessInfo p : running) {
                            if (stubName.equals(p.processName) && p.uid == uid) return;
                        }
                    }
                }
                VentureActivity.finishAfterGuestExit(getApplicationContext());
            }
        }, 250);
        return super.onUnbind(intent);
    }

    private boolean attachSandbox(int pid, String build, IBinder lifetime) {
        if (build == null || lifetime == null) return false;
        long identity = Binder.clearCallingIdentity();
        try {
            return SandboxSession.connect(this, pid, build, lifetime);
        } finally {
            Binder.restoreCallingIdentity(identity);
        }
    }
}
