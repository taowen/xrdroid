// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.fixture;

import android.content.Intent;

public final class Entry extends android.app.Activity {
    private static final String KEY = "com.xrdroid.fixture.resumed";
    private boolean launched;
    private int results;
    private static boolean repeated;
    private static int destroyed;

    @Override protected void onCreate(android.os.Bundle state) {
        super.onCreate(state);
        android.widget.TextView label = new android.widget.TextView(this);
        label.setText("XRDroid activity fixture");
        setContentView(label);
    }

    @Override protected void onResume() {
        super.onResume();
        if (!Bootstrap.owns(getApplication())) {
            System.setProperty(KEY, "bad-owner");
        } else if (!launched) {
            launched = true;
            repeated = false;
            destroyed = 0;
            getWindow().getDecorView().post(() -> startActivityForResult(
                    new Intent().setClassName("com.xrdroid.fixture", Detail.class.getName()), 42));
        } else {
            // Inspect both lifecycles after the complete main-thread transaction.
            getWindow().getDecorView().post(() -> {
                if (System.getProperty(KEY) == null)
                    System.setProperty(KEY, results == 1 && repeated && destroyed == 1
                            ? "ready" : "bad-return-" + results + "-" + repeated + "-" + destroyed);
            });
        }
    }

    @Override protected void onDestroy() {
        System.setProperty(KEY, "root-destroyed");
        super.onDestroy();
    }

    @Override protected void onActivityResult(int request, int code, Intent data) {
        super.onActivityResult(request, code, data);
        if (request == 42 && code == RESULT_OK && data != null && "detail".equals(data.getAction()))
            results++;
        else
            results = -1;
    }

    public static final class Detail extends android.app.Activity {
        @Override protected void onResume() {
            super.onResume();
            android.util.Log.i("XrServiceProbe", "Detail.onResume");
            setResult(RESULT_OK, new Intent("detail"));
            getWindow().getDecorView().post(this::finish);
        }

        @Override protected void onPause() {
            super.onPause();
            // Repeat finish during the pending pop. It still belongs to Detail.
            repeated = true;
            finish();
        }

        @Override protected void onDestroy() {
            super.onDestroy();
            destroyed++;
        }
    }
}
