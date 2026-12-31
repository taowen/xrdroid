// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.net.Uri;
import android.os.Parcel;

/** Android runtime test using only synthetic manifest entries and local Parcels. */
public final class ReceiverRoutesTest {
    private static final String HOST = "org.example.host", GAME = "org.example.game";

    private static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }

    private static Intent copy(Intent in) {
        Parcel parcel = Parcel.obtain();
        try {
            in.writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            return Intent.CREATOR.createFromParcel(parcel);
        } finally {
            parcel.recycle();
        }
    }

    private static GuestReceiver.Routes routes(String pkg) {
        PackageInfo info = new PackageInfo();
        info.packageName = pkg;
        info.applicationInfo = new ApplicationInfo();
        info.applicationInfo.processName = pkg;
        info.receivers = new ActivityInfo[5];
        for (int i = 0; i < info.receivers.length; ++i) {
            ActivityInfo r = info.receivers[i] = new ActivityInfo();
            r.name = GAME + ".R" + i;
            r.packageName = pkg;
            r.processName = i == 1 ? pkg + ":other" : pkg;
            r.enabled = i != 2;
            r.exported = i == 3;
            r.permission = i == 4 ? "org.example.RESTRICTED" : null;
        }
        return new GuestReceiver.Routes(info, HOST);
    }

    public static void main(String[] args) {
        GuestReceiver.Routes routes = routes(GAME);
        for (String pkg : new String[]{GAME, HOST}) {
            ComponentName receiver = new ComponentName(pkg, GAME + ".R0");
            Intent original = new Intent("check", Uri.parse("example://test"))
                    .setComponent(receiver).putExtra("value", 123);
            if (pkg.equals(GAME)) original.setPackage(pkg);
            Intent routed = routes.route(original);
            check(routed != original && original.getExtras().size() == 1);
            check(routed.getComponent().equals(new ComponentName(HOST, GuestReceiver.class.getName())));
            check(routes("org.example.other").restore(copy(routed)) == null);
            Intent stale = copy(routed);
            android.os.Bundle envelope = stale.getBundleExtra("com.xrdroid.sandbox.RECEIVER_ROUTE");
            envelope.putInt("pid", -1);
            check(routes.restore(stale) == null);
            Intent delivered = copy(routed);
            check(receiver.getClassName().equals(routes.restore(delivered)));
            check(delivered.filterEquals(original) && delivered.getExtras().size() == 1);
            check(delivered.getIntExtra("value", 0) == 123 && routes.restore(delivered) == null);
            original.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            check(routes.route(original) == original);
        }
        for (int i = 1; i <= 5; ++i) {
            Intent request = new Intent().setClassName(GAME, GAME + ".R" + i);
            check(routes.route(request) == request);
        }
        Intent other = new Intent().setClassName("org.example.other", GAME + ".R0");
        check(routes.route(other) == other);
        System.out.println("PASS Android Parcels, original extras, target checks, stale and cross-game rejection");
    }
}
