// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.fixture;

import android.content.Intent;

public final class Entry extends android.app.Activity {
    private static final String KEY = "com.xrdroid.fixture.resumed";
    private static final String CROSS = "com.xrdroid.fixture.cross";
    private boolean launched;
    private int results;
    private static boolean repeated;
    private static int destroyed;
    private static final StringBuilder callbacks = new StringBuilder();
    private int nextRequest = 43;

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
            callbacks.setLength(0);
            getWindow().getDecorView().post(() -> startActivityForResult(
                    new Intent().setClassName("com.xrdroid.fixture", Detail.class.getName()), 42));
        } else {
            // Android may resume the caller before destroying the callee.
            getWindow().getDecorView().post(this::checkReturn);
        }
    }

    private void checkReturn() {
        if (System.getProperty(KEY) != null) return;
        String trace = callbacks.toString();
        if (results != nextRequest - 42 || !repeated || destroyed > 1) {
            System.setProperty(KEY, "bad-return-" + results + "-" + repeated + "-" + destroyed);
            return;
        }
        if (destroyed == 0 || (results > 1 && !trace.endsWith("D"))) {
            getWindow().getDecorView().postDelayed(this::checkReturn, 25);
            return;
        }
        if ((results == 2 && !"CD".equals(trace)) || (results == 3 && !"CDCSTD".equals(trace))) {
            System.setProperty(KEY, "bad-lifecycle-" + trace);
        } else if (results == 3) {
            System.setProperty(KEY, "ready");
        } else {
            int request = nextRequest++;
            startActivityForResult(new Intent(request == 43 ? "create" : "start")
                    .setClassName("com.xrdroid.fixture", Instant.class.getName()), request);
        }
    }

    @Override protected void onDestroy() {
        System.setProperty(KEY, "root-destroyed");
        super.onDestroy();
    }

    private static void noteResult(String event) {
        String key = "com.xrdroid.fixture.claims";
        System.setProperty(key, System.getProperty(key, "") + event + " ");
    }

    @Override public void onRequestPermissionsResult(int request, String[] names, int[] grants) {
        if (request >= 91 && request <= 93) {
            System.setProperty(CROSS, System.getProperty(CROSS) + "/P" + request);
            return;
        }
        if (request >= 80 && request <= 88) {
            noteResult(names.length == 1 && "fixture".equals(names[0])
                    && grants.length == 1 && grants[0] == -1 ? "P" + request : "bad-permission");
            return;
        }
        super.onRequestPermissionsResult(request, names, grants);
    }

    @Override protected void onActivityResult(int request, int code, Intent data) {
        super.onActivityResult(request, code, data);
        if (request >= 91 && request <= 93) {
            String value = System.getProperty(CROSS, "");
            System.setProperty(CROSS, value + (code == RESULT_OK && data != null
                    && "cross".equals(data.getAction()) ? "/" + request : "/bad"));
            return;
        }
        if (request >= 80 && request <= 88) {
            noteResult(code == RESULT_OK && data != null && "probe".equals(data.getAction())
                    ? "A" + request : "bad-activity");
            return;
        }
        if (results >= 3) {
            android.util.Log.e("XrServiceProbe", "unexpected result " + request);
            System.setProperty(KEY, "unexpected-result-" + request);
            return;
        }
        String expected = request == 42 ? "detail" : request == 43 ? "create" : "start";
        if (code == RESULT_OK && data != null && request == 42 + results
                && expected.equals(data.getAction()))
            results++;
        else
            results = -100;
    }

    public static final class Instant extends android.app.Activity {
        @Override protected void onCreate(android.os.Bundle state) {
            super.onCreate(state);
            callbacks.append('C');
            if ("create".equals(getIntent().getAction())) {
                setResult(RESULT_OK, new Intent("create"));
                finish();
            }
        }

        @Override protected void onStart() {
            super.onStart();
            callbacks.append('S');
            if ("start".equals(getIntent().getAction())) {
                setResult(RESULT_OK, new Intent("start"));
                finish();
            }
        }

        @Override protected void onResume() {
            super.onResume();
            callbacks.append('R');
        }

        @Override protected void onStop() {
            super.onStop();
            callbacks.append('T');
        }

        @Override protected void onDestroy() {
            super.onDestroy();
            callbacks.append('D');
            android.util.Log.i("XrServiceProbe", "Instant callbacks " + callbacks);
        }
    }

    public static final class Detail extends android.app.Activity {
        @Override protected void onResume() {
            super.onResume();
            android.util.Log.i("XrServiceProbe", "Detail task=" + getTaskId()
                    + " root=" + isTaskRoot() + " caller=" + getCallingActivity());
            if (isTaskRoot() || getCallingActivity() == null || getIntent().getAction() != null)
                System.setProperty(KEY, "missing-system-caller");
            setResult(RESULT_OK, new Intent("detail"));
            getWindow().getDecorView().post(() -> {
                System.setProperty(CROSS, "detail");
                awaitRelease();
            });
        }

        private void awaitRelease() {
            if ("done".equals(System.getProperty(CROSS))) finish();
            else getWindow().getDecorView().postDelayed(this::awaitRelease, 25);
        }

        @Override protected void onActivityResult(int request, int code, Intent data) {
            super.onActivityResult(request, code, data);
            System.setProperty(CROSS, "wrong-recipient-" + request);
        }

        @Override protected void onPause() {
            super.onPause();
            // The second finish must still address the child token.
            repeated = true;
            finish();
        }

        @Override protected void onDestroy() {
            super.onDestroy();
            destroyed++;
        }
    }
}
