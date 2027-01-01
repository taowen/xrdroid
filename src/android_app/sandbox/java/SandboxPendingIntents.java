// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ComponentName;
import android.content.Intent;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.RemoteException;
import java.util.ArrayList;
import java.util.List;
import java.util.WeakHashMap;

/**
 * In-process virtual PendingIntent / IIntentSender registry for guest Intents
 * (Activity, Broadcast, Service). Preserves guest creator identity, flags
 * (NO_CREATE, UPDATE_CURRENT, CANCEL_CURRENT, ONE_SHOT, IMMUTABLE), and
 * dispatches directly into SandboxLifecycle / SandboxPackageStore / SandboxServices.
 */
final class SandboxPendingIntents {
    private static final int TYPE_BROADCAST = 1;
    private static final int TYPE_ACTIVITY = 2;
    private static final int TYPE_SERVICE = 4;
    private static final int TYPE_FOREGROUND_SERVICE = 5;

    private static final int FLAG_ONE_SHOT = 0x40000000;
    private static final int FLAG_NO_CREATE = 0x20000000;
    private static final int FLAG_CANCEL_CURRENT = 0x10000000;
    private static final int FLAG_UPDATE_CURRENT = 0x08000000;
    private static final int FLAG_IMMUTABLE = 0x04000000;

    private static final int START_CANCELED = -96;
    private static final int NOT_LOCAL = -999;

    private static final String IINTENT_SENDER_DESC = "android.content.IIntentSender";

    private static final class SenderBinder extends Binder {
        SenderBinder() {
            attachInterface(null, IINTENT_SENDER_DESC);
        }

        @Override public String getInterfaceDescriptor() {
            return IINTENT_SENDER_DESC;
        }

        @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
                throws RemoteException {
            if (code == INTERFACE_TRANSACTION) {
                if (reply != null) reply.writeString(IINTENT_SENDER_DESC);
                return true;
            }
            return super.onTransact(code, data, reply, flags);
        }
    }

    private static final class Entry {
        final int type;
        final String pkg;
        final int requestCode;
        Intent[] intents;
        int flags;
        boolean canceled;
        boolean consumed;
        final IBinder binder = new SenderBinder();

        Entry(int type, String pkg, int requestCode, Intent[] intents, int flags) {
            this.type = type;
            this.pkg = pkg;
            this.requestCode = requestCode;
            this.intents = intents;
            this.flags = flags;
        }
    }

    private static final List<Entry> sEntries = new ArrayList<>();
    private static final WeakHashMap<IBinder, Boolean> sKnownBinders = new WeakHashMap<>();

    private SandboxPendingIntents() {}

    private static Intent[] cloneIntents(Intent[] src) {
        if (src == null || src.length == 0) return new Intent[0];
        Intent[] copy = new Intent[src.length];
        for (int i = 0; i < src.length; ++i) {
            copy[i] = src[i] != null ? new Intent(src[i]) : null;
        }
        return copy;
    }

    private static boolean targetsGuest(int type, Intent intent, String guestPkg) {
        if (intent == null || guestPkg == null) return false;
        ComponentName cn = intent.getComponent();
        if (cn != null) return guestPkg.equals(cn.getPackageName());
        if (guestPkg.equals(intent.getPackage())) return true;
        if (type == TYPE_ACTIVITY) return SandboxPackageStore.resolveIntent(intent) != null;
        if (type == TYPE_SERVICE || type == TYPE_FOREGROUND_SERVICE) {
            return SandboxPackageStore.resolveService(intent) != null;
        }
        return false;
    }

    static boolean shouldIntercept(int type, String pkg, Intent[] intents) {
        if (type != TYPE_BROADCAST && type != TYPE_ACTIVITY
                && type != TYPE_SERVICE && type != TYPE_FOREGROUND_SERVICE) {
            return false;
        }
        String guestPkg = SandboxPackageStore.guestPackage();
        if (guestPkg == null || !guestPkg.equals(pkg) || intents == null || intents.length == 0) {
            return false;
        }
        for (Intent it : intents) {
            if (targetsGuest(type, it, guestPkg)) return true;
        }
        return false;
    }

    private static Entry findMatchingLocked(int type, String pkg, int reqCode, Intent base) {
        for (Entry e : sEntries) {
            if (e.canceled || e.type != type || e.requestCode != reqCode) continue;
            if (pkg != null ? !pkg.equals(e.pkg) : e.pkg != null) continue;
            Intent existing = e.intents.length > 0 ? e.intents[e.intents.length - 1] : null;
            if (base == null && existing == null) return e;
            if (base != null && existing != null && base.filterEquals(existing)) return e;
        }
        return null;
    }

    static synchronized IBinder getIntentSender(int type, String pkg, int requestCode,
                                                Intent[] intents, int flags) {
        Intent base = (intents != null && intents.length > 0) ? intents[intents.length - 1] : null;
        Entry existing = findMatchingLocked(type, pkg, requestCode, base);
        if ((flags & FLAG_NO_CREATE) != 0) {
            return existing != null ? existing.binder : null;
        }
        if (existing != null && (flags & FLAG_CANCEL_CURRENT) != 0) {
            existing.canceled = true;
            sEntries.remove(existing);
            existing = null;
        }
        if (existing != null) {
            if ((flags & FLAG_UPDATE_CURRENT) != 0) {
                existing.intents = cloneIntents(intents);
                existing.flags = flags;
            }
            return existing.binder;
        }
        Entry created = new Entry(type, pkg, requestCode, cloneIntents(intents), flags);
        sEntries.add(created);
        sKnownBinders.put(created.binder, Boolean.TRUE);
        return created.binder;
    }

    static synchronized boolean cancelIntentSender(IBinder sender) {
        if (sender == null) return false;
        for (int i = sEntries.size() - 1; i >= 0; --i) {
            Entry e = sEntries.get(i);
            if (e.binder == sender) {
                e.canceled = true;
                sEntries.remove(i);
                return true;
            }
        }
        return sKnownBinders.containsKey(sender);
    }

    static synchronized boolean isLocalSender(IBinder sender) {
        return sender != null && sKnownBinders.containsKey(sender);
    }

    // Encodes (type << 1) | immutableFlag for IActivityManager.getInfoForIntentSender,
    // or -1 when sender is not owned by this sandbox.
    static synchronized int getInfoForSender(IBinder sender) {
        if (sender == null || !sKnownBinders.containsKey(sender)) return -1;
        for (Entry e : sEntries) {
            if (e.binder == sender) {
                int imm = (e.flags & FLAG_IMMUTABLE) != 0 ? 1 : 0;
                return (e.type << 1) | imm;
            }
        }
        return -1;
    }

    static int sendIntentSender(IBinder sender, int sendCode, Intent fillIn,
                                IBinder finishedReceiver, IBinder resultTo,
                                String resultWho, int reqCode) {
        int type;
        Intent[] intents;
        synchronized (SandboxPendingIntents.class) {
            if (sender == null || !sKnownBinders.containsKey(sender)) return NOT_LOCAL;
            Entry found = null;
            for (Entry e : sEntries) {
                if (e.binder == sender) {
                    found = e;
                    break;
                }
            }
            if (found == null || found.canceled || found.consumed) return START_CANCELED;
            if ((found.flags & FLAG_ONE_SHOT) != 0) found.consumed = true;
            type = found.type;
            intents = cloneIntents(found.intents);
            if (fillIn != null && (found.flags & FLAG_IMMUTABLE) == 0 && intents.length > 0) {
                Intent last = intents[intents.length - 1];
                if (last != null) last.fillIn(fillIn, 0);
            }
        }
        if (intents.length == 0) return START_CANCELED;
        int lastIdx = intents.length - 1;
        if (type == TYPE_ACTIVITY) {
            for (int i = 0; i < lastIdx; ++i) {
                if (intents[i] != null) SandboxLifecycle.launchFromBinder(intents[i], null, null, -1);
            }
            if (intents[lastIdx] != null) {
                SandboxLifecycle.launchFromBinder(intents[lastIdx], resultTo, resultWho, reqCode);
                if (finishedReceiver != null) {
                    SandboxBroadcasts.deliverIntentReceiver(
                            finishedReceiver, intents[lastIdx], sendCode, null, null, false);
                }
            }
            return 0;
        }
        if (type == TYPE_BROADCAST) {
            if (intents[lastIdx] != null) {
                SandboxBroadcasts.dispatchStaticBroadcast(
                        intents[lastIdx], finishedReceiver, sendCode, null, null,
                        finishedReceiver != null);
            }
            return 0;
        }
        if (type == TYPE_SERVICE || type == TYPE_FOREGROUND_SERVICE) {
            if (intents[lastIdx] != null) {
                SandboxServices.startService(intents[lastIdx]);
                if (finishedReceiver != null) {
                    SandboxBroadcasts.deliverIntentReceiver(
                            finishedReceiver, intents[lastIdx], sendCode, null, null, false);
                }
            }
            return 0;
        }
        return NOT_LOCAL;
    }
}
