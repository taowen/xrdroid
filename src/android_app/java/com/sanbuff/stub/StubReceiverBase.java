// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;
import com.xrdroid.venture.XrStubRuntime;

/** Original Sanbuff receiver base retained for framework cache parity. */
public class StubReceiverBase extends BroadcastReceiver {
    public static volatile Intent sLastIntent;
    public static volatile StubReceiverBase sLastStub;

    public StubReceiverBase() {}

    @Override public void onReceive(Context context, Intent intent) {
        sLastStub = this;
        sLastIntent = intent;
        try {
            XrStubRuntime.receive(context, intent);
        } catch (Throwable error) {
            Log.w("StubReceiver", "stub receive failed: " + error);
        }
    }
}
