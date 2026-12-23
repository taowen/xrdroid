// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.fixture;

public final class Entry extends android.app.Activity {
    @Override protected void onCreate(android.os.Bundle state) {
        super.onCreate(state);
        android.widget.TextView label = new android.widget.TextView(this);
        label.setText("XRDroid activity fixture");
        setContentView(label);
    }
    @Override protected void onResume() {
        super.onResume();
        boolean owner = Bootstrap.owns(getApplication());
        android.util.Log.i("XrServiceProbe", "Entry.onResume owner=" + owner);
        System.setProperty("com.xrdroid.fixture.resumed", owner ? "ready" : "bad-owner");
    }
}
