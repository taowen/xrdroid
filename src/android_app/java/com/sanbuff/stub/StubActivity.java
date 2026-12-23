// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.R;
import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Message;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.WindowManager;
import com.sanbuff.virtual.VApp;
import com.xrdroid.venture.XrStubRuntime;

/**
 * Original Sanbuff stub Activity entry point: Android launches this Activity
 * for the allocated slot, shows the splash/floating frame and calls
 * VApp.nativeStubReentry().  The C++ target host creates the target
 * Application and Activity and attaches their window to this stub.
 */
public class StubActivity extends Activity {
    private static final String TAG = "VDeskStub";
    public static final int STUB_EV_PAUSE = 2;
    public static final int STUB_EV_RESUME = 1;
    public static volatile int sHideState;
    public static volatile StubActivity sInstance;
    public static volatile Intent sLaunchIntent;
    private SplashView mSplash;
    private Activity inputTarget;
    private static final String GUEST_STATE = "com.xrdroid.venture.guestState";
    private static final String REQUESTS = "com.xrdroid.venture.pendingRequests";
    private static final String PROCESS_START = "com.xrdroid.venture.processStart";
    private int[] restoredRequests;
    private Bundle restoredState;
    private Runnable releaseBack;

    // Each system stub owns one guest. Rebinding after a configuration
    // change must not leave a callback pointing at the previous window.
    private void bindInputTarget(Activity target) {
        inputTarget = target;
        // The guest Window saves its own hierarchy, including guest Parcelables.
        target.getWindow().getDecorView().setSaveFromParentEnabled(false);
        if (android.os.Build.VERSION.SDK_INT >= 33 && releaseBack == null)
            releaseBack = BackApi33.register(this);
    }

    private static final class BackApi33 {
        static Runnable register(StubActivity host) {
            android.window.OnBackInvokedDispatcher dispatcher = host.getOnBackInvokedDispatcher();
            android.window.OnBackInvokedCallback callback = host::onBackPressed;
            dispatcher.registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback);
            return () -> dispatcher.unregisterOnBackInvokedCallback(callback);
        }
    }

    @Override public void onBackPressed() {
        Activity target = inputTarget;
        if (target == null) super.onBackPressed();
        else if (!target.isFinishing() && !target.isDestroyed()) target.onBackPressed();
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        Activity target = inputTarget;
        if (target == null) return super.dispatchKeyEvent(event);
        if (target.isFinishing() || target.isDestroyed()) return true;
        if (target.dispatchKeyEvent(event)) return true;
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK) {
            if (event.getAction() == KeyEvent.ACTION_UP && !event.isCanceled()) onBackPressed();
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        Activity target = inputTarget;
        if (target == null) return super.dispatchTouchEvent(event);
        return target.isFinishing() || target.isDestroyed() || target.dispatchTouchEvent(event)
                || super.dispatchTouchEvent(event);
    }
    private static final HideTask HIDE_TASK = new HideTask();
    private static final FinishTask FINISH_TASK = new FinishTask();
    private static final BgClear BG_CLEAR = new BgClear();

    public static void nativeStubActivityResult(int requestCode, int resultCode, Intent data) {
        VApp.nativeExc(VApp.NC_STUB_ACTIVITY_RESULT, Integer.valueOf(requestCode),
                Integer.valueOf(resultCode), data);
    }

    // Select only a live owner. Keep the original nativeExc(14) arguments.
    private native boolean selectRegisteredHost();
    private native void setRegisteredStarted(boolean started, Bundle saved);
    private native boolean saveRegisteredState(Bundle out);
    private native int[] saveRegisteredRequests();
    private native void releaseRegisteredHost(boolean changing, boolean finishing);

    public static void nativeStubLifecycle(int event) {
        VApp.nativeExc(VApp.NC_STUB_LIFECYCLE, Integer.valueOf(event), null, null);
    }

    @Override protected void onCreate(Bundle state) {
        XrStubRuntime.prepareWebView(this);
        super.onCreate(state);
        restoredState = state == null ? null : state.getBundle(GUEST_STATE);
        // Same-process recreation already retains the live Binder and table.
        if (state != null && state.containsKey(PROCESS_START)
                && state.getLong(PROCESS_START) != android.os.Process.getStartElapsedRealtime())
            restoredRequests = state.getIntArray(REQUESTS);
        sLaunchIntent = getIntent();
        sInstance = this;
        sHideState = 0;
        try {
            VApp.nativeSetFloatDialogMode(getIntent() != null
                    ? getIntent().getIntExtra("TARGET_FLOAT_MODE", 0) : 0);
        } catch (Throwable error) {
            Log.w(TAG, "nativeSetFloatDialogMode failed: " + error);
        }
        try {
            VApp.nativeStubDisplay(getIntent() != null
                    ? getIntent().getIntExtra("TARGET_DISPLAY", 0) : 0);
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubDisplay failed: " + error);
        }
        if (getIntent() != null && (getIntent().getBooleanExtra("vdesk_nofocus", false)
                || getIntent().getIntExtra("vdesk_nofocus_ms", 0) > 0)) {
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);
            final int delay = getIntent().getIntExtra("vdesk_nofocus_ms", 0);
            if (delay > 0) {
                getWindow().getDecorView().postDelayed(new Runnable() {
                    @Override public void run() {
                        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);
                    }
                }, delay);
            }
        }
        showSplash();
        applyFloatingWindow();
        boolean prepared;
        try {
            prepared = XrStubRuntime.prepare(this);
        } catch (Throwable error) {
            Log.e(TAG, "stub bootstrap failed", error);
            prepared = false;
        }
        boolean launched = false;
        if (prepared) {
            try {
                VApp.nativeStubReentry();
                launched = XrStubRuntime.dispatchActivity(this);
            } catch (Throwable error) {
                Log.w(TAG, "nativeStubReentry failed: " + error);
            }
        }
        restoredRequests = null;
        try {
            XrStubRuntime.afterReentry(this, launched);
        } catch (Throwable error) {
            Log.w(TAG, "post-reentry setup failed: " + error);
        }
        try {
            VApp.nativeAgentCapture(getIntent());
        } catch (Throwable error) {
            Log.w(TAG, "nativeAgentCapture failed: " + error);
        }
    }

    private void showSplash() {
        try {
            Intent intent = sLaunchIntent;
            String pkg = intent != null ? intent.getStringExtra("TARGET_PACKAGE") : null;
            String cls = intent != null ? intent.getStringExtra("TARGET_CLASS") : null;
            String label = intent != null ? intent.getStringExtra("TARGET_LABEL") : null;
            SplashView splash = SplashView.forTarget(this, pkg, cls, label);
            setContentView(splash);
            mSplash = splash;
            Log.i(TAG, "splash shown: pkg=" + pkg + " label=" + label);
            splash.playEnter();
        } catch (Throwable error) {
            Log.e(TAG, "splash failed, fallback to plain background", error);
        }
    }

    private void applyFloatingWindow() {
        try {
            int mode = VApp.nativeFloatDialogMode();
            if (mode != 1 && mode != 2) {
                VApp.nativeSetFloatTopOffset(0);
                return;
            }
            DisplayMetrics metrics = getResources().getDisplayMetrics();
            int width, height, gravity;
            if (mode == 1) {
                width = (metrics.widthPixels * 60) / 100;
                height = (metrics.heightPixels * 55) / 100;
                gravity = android.view.Gravity.CENTER;
            } else {
                width = (metrics.widthPixels * 50) / 100;
                height = (metrics.heightPixels * 50) / 100;
                gravity = android.view.Gravity.TOP | android.view.Gravity.CENTER_HORIZONTAL;
            }
            SplashView splash = mSplash;
            if (splash != null) splash.setContentScale((float) width / metrics.widthPixels);
            WindowManager.LayoutParams attributes = getWindow().getAttributes();
            attributes.width = width;
            attributes.height = height;
            attributes.gravity = gravity;
            attributes.x = 0;
            int statusBar = 0;
            try {
                int id = getResources().getIdentifier("status_bar_height", "dimen", "android");
                if (id > 0) statusBar = getResources().getDimensionPixelSize(id);
            } catch (Throwable ignored) {}
            attributes.y = mode == 2 ? statusBar : 0;
            VApp.nativeSetFloatTopOffset(mode == 2 ? statusBar : 0);
            VApp.nativeSetFloatWindowMetrics(metrics.widthPixels, metrics.heightPixels);
            getWindow().setAttributes(attributes);
            Log.i(TAG, "floating window mode=" + mode + " " + width + "x" + height
                    + " y=" + attributes.y);
        } catch (Throwable error) {
            Log.w(TAG, "applyFloatingWindow failed: " + error);
        }
    }

    public static void engineHideLater(long delayMs) {
        Activity stub = sInstance;
        if (stub == null || stub.isFinishing()) return;
        stub.getWindow().getDecorView().postDelayed(HIDE_TASK, delayMs);
    }

    public static void finishHost() {
        Activity stub = sInstance;
        if (stub == null || stub.isFinishing()) return;
        stub.getWindow().getDecorView().post(FINISH_TASK);
    }

    public void engineHide() {
        try {
            sHideState = 1;
            getWindow().addFlags(24);
            SplashView splash = mSplash;
            if (splash == null) {
                getWindow().setBackgroundDrawableResource(R.color.transparent);
            } else {
                splash.playExit();
                getWindow().getDecorView().postDelayed(BG_CLEAR, 180L);
            }
        } catch (Throwable ignored) {}
    }

    private static final class HideTask implements Runnable {
        @Override public void run() {
            Activity stub = sInstance;
            if (stub == null || stub.isFinishing()) return;
            if (stub instanceof StubActivity) ((StubActivity) stub).engineHide();
        }
    }

    private static final class FinishTask implements Runnable {
        @Override public void run() {
            Activity stub = sInstance;
            if (stub == null || stub.isFinishing()) return;
            try { stub.finish(); }
            catch (Throwable error) { Log.w(TAG, "finishHost failed: " + error); }
        }
    }

    private static final class BgClear implements Runnable {
        @Override public void run() {
            Activity stub = sInstance;
            if (stub == null || stub.isFinishing()) return;
            try {
                stub.getWindow().setBackgroundDrawableResource(R.color.transparent);
            } catch (Throwable ignored) {}
        }
    }

    private native void dispatchActivityTransaction(int slot, int event, long generation,
                                                    Object token, Handler handler, Message message);

    // ActivityThread owns scheduling. Scope the recipient change to the exact
    // local transaction while H handles it. No request codes or result data here.
    private static final class TransactionScope implements Handler.Callback {
        private final Handler handler;
        private final Handler.Callback prior;
        private final java.lang.reflect.Field callback;
        private final java.util.IdentityHashMap<Object, Recipient> recipients =
                new java.util.IdentityHashMap<>();

        TransactionScope(Handler handler, Handler.Callback prior, java.lang.reflect.Field callback) {
            this.handler = handler;
            this.prior = prior;
            this.callback = callback;
        }

        private Recipient take(Object transaction) {
            Recipient recipient = recipients.remove(transaction);
            if (recipient != null && recipients.isEmpty()) {
                try {
                    if (callback.get(handler) == this) callback.set(handler, prior);
                } catch (IllegalAccessException error) {
                    Log.w(TAG, "Could not detach transaction scope", error);
                }
            }
            return recipient;
        }

        @Override public boolean handleMessage(Message message) {
            Recipient owner = take(message.obj);
            if (owner == null) return prior != null && prior.handleMessage(message);
            owner.stub.dispatchActivityTransaction(owner.slot, owner.event, owner.generation,
                    owner.token, handler, message);
            return true;
        }
    }

    private static final class Recipient {
        final StubActivity stub;
        final int slot;
        final int event;
        final long generation;
        final Object token;

        Recipient(StubActivity stub, int slot, int event, long generation, Object token) {
            this.stub = stub;
            this.slot = slot;
            this.event = event;
            this.generation = generation;
            this.token = token;
        }
    }

    private boolean scheduleActivityTransaction(Handler handler, Object transaction, int slot,
            int event, long generation, Object token) throws ReflectiveOperationException {
        if (android.os.Looper.myLooper() != handler.getLooper()) return false;
        java.lang.reflect.Field field = Handler.class.getDeclaredField("mCallback");
        field.setAccessible(true);
        Handler.Callback prior = (Handler.Callback) field.get(handler);
        TransactionScope scope = prior instanceof TransactionScope ? (TransactionScope) prior
                : new TransactionScope(handler, prior, field);
        scope.recipients.put(transaction, new Recipient(this, slot, event, generation, token));
        boolean sent = false;
        try {
            if (scope != prior) field.set(handler, scope);
            sent = submitTransaction(transaction);
            return sent;
        } finally {
            if (!sent) scope.take(transaction);
        }
    }

    private static native boolean submitTransaction(Object transaction);

    // Only recover from the Framework wrapper around a failed result.
    // A failure inside onPause or onResume must not replay that callback.
    private static boolean interruptedResult(Throwable error) {
        if (!(error instanceof RuntimeException)) return false;
        StackTraceElement[] frames = error.getStackTrace();
        return frames.length > 0 && "android.app.ActivityThread".equals(frames[0].getClassName())
                && "deliverResults".equals(frames[0].getMethodName());
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        try {
            nativeStubActivityResult(requestCode, resultCode, data);
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubActivityResult failed: " + error);
        }
    }

    // The deferred permission payload belongs to the request table. Do not
    // retain the posting Activity or choose a recipient on the Java side.
    private static final class PermResultPost implements Runnable {
        private final int rc;
        private final String[] perms;
        private final int[] grants;

        PermResultPost(int requestCode, String[] permissions, int[] results) {
            rc = requestCode;
            perms = permissions;
            grants = results;
        }

        @Override public void run() {
            try {
                VApp.nativeExc(VApp.NC_STUB_PERMISSION_RESULT, Integer.valueOf(rc), perms, grants);
            } catch (Throwable error) {
                Log.w(TAG, "nativeStubPermissionResult failed", error);
            }
        }
    }

    @Override public void onRequestPermissionsResult(int requestCode,
            String[] permissions, int[] grants) {
        super.onRequestPermissionsResult(requestCode, permissions, grants);
        if (!getWindow().getDecorView().post(new PermResultPost(requestCode, permissions, grants)))
            Log.w(TAG, "Permission result post rejected");
    }

    private Bundle guestState(ClassLoader loader) {
        if (restoredState != null) restoredState.setClassLoader(loader);
        return restoredState;
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        Bundle guest = new Bundle();
        if (saveRegisteredState(guest)) state.putBundle(GUEST_STATE, guest);
        int[] codes = saveRegisteredRequests();
        if (codes != null) {
            state.putLong(PROCESS_START, android.os.Process.getStartElapsedRealtime());
            state.putIntArray(REQUESTS, codes);
        }
    }

    @Override protected void onStart() {
        super.onStart();
        Bundle saved = restoredState;
        restoredState = null;
        setRegisteredStarted(true, saved);
    }

    @Override protected void onStop() {
        setRegisteredStarted(false, null);
        super.onStop();
    }

    @Override protected void onPause() {
        super.onPause();
        try {
            if (selectRegisteredHost()) nativeStubLifecycle(STUB_EV_PAUSE);
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubLifecycle(pause) failed: " + error);
        }
    }

    @Override protected void onResume() {
        super.onResume();
        sInstance = this;
        sLaunchIntent = getIntent();
        try {
            if (selectRegisteredHost()) nativeStubLifecycle(STUB_EV_RESUME);
        } catch (Throwable error) {
            Log.w(TAG, "nativeStubLifecycle(resume) failed: " + error);
        }
    }

    @Override protected void onDestroy() {
        inputTarget = null;
        if (releaseBack != null) {
            releaseBack.run();
            releaseBack = null;
        }
        Log.i(TAG, "onDestroy: isFinishing=" + isFinishing()
                + " changingConfigurations=" + isChangingConfigurations());
        if (sInstance == this) {
            sInstance = null;
            sLaunchIntent = null;
        }
        try {
            releaseRegisteredHost(isChangingConfigurations(), isFinishing());
        } finally {
            try {
                int count = com.xrdroid.venture.XrServiceConnection.releaseHost(this);
                if (count > 0) Log.i("XrGame", "Service connections released=" + count);
            } catch (RuntimeException failure) {
                Log.w(TAG, "Service connection cleanup failed", failure);
            } finally {
                super.onDestroy();
            }
        }
    }
}
