package com.xrdroid.fixture;
import android.app.Service;
import android.app.PendingIntent;
import android.app.AlarmManager;
import android.content.*;
import android.os.*;
import android.util.Log;

public class Probe extends Service {
    public static final class Nested extends Service {
        @Override public IBinder onBind(Intent intent) {
            Binder result = new Binder();
            result.attachInterface(null, "nested." + android.os.Process.myPid());
            return result;
        }
    }

    public static final class Instance extends Service {
        private final android.os.Binder identity = new android.os.Binder();
        @Override public IBinder onBind(Intent intent) {
            ResultReceiver result = intent.getParcelableExtra("nested");
            if (result != null) {
                Context app = getApplication();
                ServiceConnection connection = new ServiceConnection() {
                    public void onServiceConnected(ComponentName name, IBinder service) {
                        Bundle report = new Bundle();
                        try {
                            report.putString("component", name.flattenToString());
                            report.putString("descriptor", service.getInterfaceDescriptor());
                        } catch (RemoteException ignored) {
                        } finally {
                            app.unbindService(this);
                            result.send(android.os.Process.myPid(), report);
                        }
                    }
                    public void onServiceDisconnected(ComponentName name) {}
                };
                if (!app.bindService(new Intent("fixture.NESTED").setPackage("com.xrdroid.fixture"),
                        connection, BIND_AUTO_CREATE)) result.send(-1, null);
            }
            identity.attachInterface(null, "fixture." + android.os.Process.myPid());
            return identity;
        }
    }

    private android.net.ConnectivityManager retained;
    public static final class Payload implements Parcelable {
        final int value;
        Payload(int value) { this.value = value; }
        @Override public int describeContents() { return 0; }
        @Override public void writeToParcel(Parcel out, int flags) { out.writeInt(value); }
        public static final Creator<Payload> CREATOR = new Creator<Payload>() {
            @Override public Payload createFromParcel(Parcel in) { return new Payload(in.readInt()); }
            @Override public Payload[] newArray(int size) { return new Payload[size]; }
        };
    }

    private static boolean payload(Bundle extras, int expected) {
        Payload value = extras == null ? null : extras.getParcelable("payload");
        return value != null && value.value == expected;
    }

    public static final class Sibling extends Probe {}
    public static final class Primary extends Probe {}
    public static final class Direct1 extends Probe {}
    public static final class Direct2 extends Probe {}
    public static final class Direct3 extends Probe {}
    public static final class Direct4 extends Probe {}
    public static final class Direct5 extends Probe {}
    public static final class Direct6 extends Probe {}
    public static final class Direct7 extends Probe {}
    public static final class Direct8 extends Probe {}
    public static final class Direct9 extends Probe {}
    public static final class EarlyStop extends Probe {
        @Override public void onCreate() {
            super.onCreate();
            stopSelf();
            Log.i("XrServiceProbe", "stopSelf returned during onCreate");
        }
    }
    private static Context boundApplication;
    private static boolean fanout(Context context, Intent intent, boolean ordered) {
        if (!intent.getBooleanExtra("fanout", false)) return false;
        ResultReceiver observer = intent.getParcelableExtra("observer");
        Bundle event = new Bundle();
        boolean valid = !ordered && Bootstrap.owns(context.getApplicationContext())
                && (intent.getBooleanExtra("systemFanout", false)
                    ? (context.getApplicationContext() == boundApplication)
                        == intent.getBooleanExtra("requireService", false)
                    : intent.getIntExtra("origin", 0) == android.os.Process.myPid())
                && !intent.hasExtra("TARGET_SESSION");
        event.putString("event", "fanout/" + intent.getComponent().getClassName() + "/" + valid);
        observer.send(0, event);
        return true;
    }

    public static final class MetadataTarget extends android.app.Activity {}

    private static boolean lookupMode(String mode) {
        return "nullManager".equals(mode) || "throwManager".equals(mode) || "foreignInfo".equals(mode);
    }

    private static boolean receiverMetadata(Context context, BroadcastReceiver.PendingResult pending, String mode) {
        try {
            java.lang.reflect.Field field = pending.getClass().getDeclaredField("info");
            field.setAccessible(true);
            android.content.pm.ActivityInfo info = (android.content.pm.ActivityInfo) field.get(pending);
            android.content.pm.ApplicationInfo live = context.getApplicationInfo();
            android.content.pm.ApplicationInfo delivery = info.applicationInfo;
            Log.i("XrServiceProbe", "receiver metadata " + info.name + " flags=" + info.flags
                    + " process=" + info.processName + " appFlags=" + Integer.toHexString(delivery.flags)
                    + " liveFlags=" + Integer.toHexString(live.flags) + " shared=" + (live == delivery));
            int expectedChanges = android.content.pm.ActivityInfo.CONFIG_KEYBOARD_HIDDEN
                    | android.content.pm.ActivityInfo.CONFIG_ORIENTATION;
            boolean first = mode == null;
            boolean attributes = first
                    ? MetadataTarget.class.getName().equals(info.targetActivity)
                        && info.theme == android.R.style.Theme_Light
                        && info.screenOrientation == android.content.pm.ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
                        && (info.configChanges & expectedChanges) == expectedChanges
                    : info.targetActivity == null && Bootstrap.checkedLookup()
                        && delivery.descriptionRes == ("foreignInfo".equals(mode) ? live.descriptionRes : 12345);
            Log.i("XrServiceProbe", "metadata attributes " + mode + " target=" + info.targetActivity
                    + " theme=" + info.theme + " orientation=" + info.screenOrientation
                    + " changes=" + info.configChanges + " description=" + delivery.descriptionRes
                    + " valid=" + attributes);
            return attributes && (first ? FirstMail.class : Mail.class).getName().equals(info.name) && info.flags == 0x200
                    && live.packageName.equals(info.packageName) && live.packageName.equals(info.processName)
                    && (live.flags & android.content.pm.ApplicationInfo.FLAG_HARDWARE_ACCELERATED) == 0
                    && delivery != live && delivery.flags == (live.flags | 0x20000000)
                    && live.packageName.equals(delivery.packageName) && live.sourceDir.equals(delivery.sourceDir)
                    && live.processName.equals(delivery.processName) && live.uid == delivery.uid;
        } catch (ReflectiveOperationException failure) {
            throw new AssertionError(failure);
        }
    }

    public static final class OtherMail extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {
            boolean valid = isOrderedBroadcast() && getResultCode() == 43 && "first".equals(getResultData())
                    && originalPayload(intent)
                    && payload(getResultExtras(false), 43) && getResultExtras(true).getInt("seed") == 9
                    && intent.getIntExtra("origin", 0) != android.os.Process.myPid()
                    && !intent.hasExtra("firstOnly") && !intent.hasExtra("TARGET_SESSION");
            Bundle result = new Bundle();
            result.putInt("reply", 8);
            result.putParcelable("payload", new Payload(42));
            setResult(valid ? 42 : 99, "delivered", result);
        }
    }

    private static boolean originalPayload(Intent intent) {
        String mode = intent.getStringExtra("mode");
        if (!"crossPass".equals(mode) && !"chain".equals(mode)) return true;
        Bundle nested = intent.getBundleExtra("nested");
        return nested != null && nested.getInt("sequence") == 1;
    }

    // Fail between publication and scheduleReceiver. Keep the new key alive
    // so a WeakHashMap collection cannot masquerade as rollback.
    private static void rejectSchedule(Context context, BroadcastReceiver.PendingResult pending) {
        try {
            java.lang.reflect.Field token = BroadcastReceiver.PendingResult.class.getDeclaredField("mToken");
            token.setAccessible(true);
            ClassLoader loader = token.get(pending).getClass().getClassLoader();
            Class<?> runtime = loader.loadClass("com.xrdroid.venture.XrStubRuntime");
            java.lang.reflect.Field registry = runtime.getDeclaredField("deliveries");
            registry.setAccessible(true);
            java.util.Map<?, ?> rows = (java.util.Map<?, ?>) registry.get(null);
            java.lang.reflect.Method schedule = runtime.getDeclaredMethod("scheduleNextReceiver",
                    BroadcastReceiver.PendingResult.class, android.app.Application.class,
                    android.content.pm.ApplicationInfo.class, String.class, Intent.class,
                    String[].class, String.class);
            schedule.setAccessible(true);
            Object[] published = new Object[1];
            IllegalStateException rejected = new IllegalStateException("fixture enqueue failure");
            Intent failing = new Intent("com.xrdroid.fixture.CHAIN") {
                @Override public Intent setComponent(ComponentName component) {
                    synchronized (rows) {
                        for (Object key : rows.keySet())
                            if (Mail.class.getName().equals(((android.content.pm.ActivityInfo) key).name))
                                published[0] = key;
                    }
                    throw rejected;
                }
            };
            try {
                schedule.invoke(null, pending, context.getApplicationContext(), context.getApplicationInfo(),
                        Mail.class.getName(), failing, new String[]{FirstMail.class.getName()}, null);
                throw new AssertionError("enqueue failure lost");
            } catch (java.lang.reflect.InvocationTargetException expected) {
                if (expected.getCause() != rejected) throw expected;
            }
            synchronized (rows) {
                if (published[0] == null || rows.containsKey(published[0]))
                    throw new AssertionError("failed receiver delivery was not rolled back");
            }
            Log.i("XrServiceProbe", "rejected receiver row removed");
        } catch (ReflectiveOperationException error) {
            throw new AssertionError(error);
        }
    }

    // Declared after Mail, but with higher priority and two matching filters.
    public static final class FirstMail extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {
            if (intent.getBooleanExtra("lookup", false)) {
                setResultCode(new ComponentName(context, FirstMail.class).equals(intent.getComponent()) ? 62 : 99);
                return;
            }
            if (fanout(context, intent, isOrderedBroadcast())) return;
            if (intent.getBooleanExtra("fromContext", false)) {
                setResult(47, "context", null);
                abortBroadcast();
                return;
            }
            boolean valid = Bootstrap.dispatchingFirst && Looper.myLooper() == Looper.getMainLooper()
                    && originalPayload(intent)
                    && !intent.hasExtra("XR_ORDERED_ABORT")
                    && isOrderedBroadcast() && getResultCode() == 41
                    && new ComponentName(context, FirstMail.class).equals(intent.getComponent())
                    && payload(intent.getExtras(), 40) && payload(getResultExtras(false), 41)
                    && "initial".equals(getResultData()) && getResultExtras(true).getInt("seed") == 7
                    && intent.getIntExtra("origin", 0) == android.os.Process.myPid()
                    && !intent.hasExtra("TARGET_SESSION") && Bootstrap.owns(context.getApplicationContext());
            // Mutations belong to this receiver only.
            if (intent.hasExtra("nested")) intent.getBundleExtra("nested").putInt("sequence", 3);
            intent.setComponent(null).putExtra("firstOnly", true);
            PendingResult pending = goAsync();
            boolean metadata = receiverMetadata(context, pending, null);
            if ("chain".equals(intent.getStringExtra("mode"))) rejectSchedule(context, pending);
            new Handler(Looper.getMainLooper()).post(() -> {
                Bundle extras = new Bundle();
                extras.putInt("seed", 9);
                extras.putParcelable("payload", new Payload(43));
                String mode = intent.getStringExtra("mode");
                String data = "crossNull".equals(mode) ? null : "crossEmpty".equals(mode) ? "" : "first";
                pending.setResult(valid && metadata ? 43 : 99, data, extras);
                if ("crossNull".equals(mode) || "crossEmpty".equals(mode) ||
                        "abort".equals(mode) || "noAbort".equals(mode) || "crossAbort".equals(mode)
                        || "crossNoAbort".equals(mode)) pending.abortBroadcast();
                if (lookupMode(mode) || "bothMissing".equals(mode)) {
                    Bootstrap.finishWithLookup(mode, pending);
                    return;
                }
                if (!"staleOwner".equals(mode)) {
                    pending.finish();
                    return;
                }
                // Only detach the fixture for the synchronous finish callback.
                Context app = context.getApplicationContext();
                try {
                    java.lang.reflect.Field field = android.app.Application.class.getDeclaredField("mLoadedApk");
                    field.setAccessible(true);
                    Object loaded = field.get(app);
                    if (loaded == null) throw new AssertionError("missing fixture owner");
                    field.set(app, null);
                    try {
                        pending.finish();
                    } finally {
                        field.set(app, loaded);
                    }
                } catch (ReflectiveOperationException failure) {
                    throw new AssertionError(failure);
                }
            });
        }
    }

    public static final class Mail extends BroadcastReceiver {
        private void dynamic(Context app, ResultReceiver observer) {
            HandlerThread thread = new HandlerThread("dynamic-mail");
            thread.start();
            Handler handler = new Handler(thread.getLooper());
            String action = "com.xrdroid.fixture.DYNAMIC";
            String chainAction = action + "_CHAIN";
            Intent message = new Intent(action).setPackage(app.getPackageName()).addCategory("fixture")
                    .addFlags(Intent.FLAG_RECEIVER_FOREGROUND).putExtra("seed", 7)
                    .putExtra("payload", new Payload(51));
            BroadcastReceiver listener = new BroadcastReceiver() {
                private int deliveries;
                @Override public void onReceive(Context owner, Intent received) {
                    boolean valid = owner == app && Bootstrap.owns(app) && Thread.currentThread() == thread
                            && isOrderedBroadcast() && message.filterEquals(received)
                            && ((received.getFlags() ^ message.getFlags())
                                & Intent.FLAG_RECEIVER_REGISTERED_ONLY) == 0
                            && payload(received.getExtras(), 51)
                            && received.getIntExtra("seed", 0) == 7 && !received.hasExtra("TARGET_SESSION")
                            && !received.hasExtra("afterUnregister") && getResultCode() == 41;
                    PendingResult result = goAsync();
                    // Unregister before the second asynchronous finish. The
                    // outstanding ordered result still belongs to this send.
                    if (++deliveries == 2) app.unregisterReceiver(this);
                    handler.post(() -> {
                        result.getResultExtras(true).putParcelable("payload", new Payload(52));
                        result.setResultCode(valid ? 52 : 99);
                        if (chainAction.equals(received.getAction())) {
                            result.setResultData("dynamic:result");
                            result.abortBroadcast();
                        }
                        result.finish();
                    });
                }
            };
            IntentFilter filter = new IntentFilter(action);
            filter.addAction(chainAction);
            filter.addCategory("fixture");
            if (Build.VERSION.SDK_INT >= 33)
                app.registerReceiver(listener, filter, null, handler, Context.RECEIVER_NOT_EXPORTED);
            else app.registerReceiver(listener, filter, null, handler);
            if (filter.countCategories() != 1) throw new AssertionError("mutated caller filter");
            BroadcastReceiver completion = new BroadcastReceiver() {
                int phase;
                String codes = "";
                @Override public void onReceive(Context owner, Intent received) {
                    boolean valid = payload(received.getExtras(), 51)
                            && (getResultCode() != 52 || payload(getResultExtras(false), 52));
                    if (chainAction.equals(received.getAction()))
                        valid &= "dynamic:result".equals(getResultData()) && payload(getResultExtras(false), 52);
                    codes += "/" + (valid ? getResultCode() : 98);
                    if (++phase == 1) message.addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
                    else if (phase == 2) {
                        // Send again while unregistered, then reuse the same listener.
                        message.putExtra("afterUnregister", true);
                    } else if (phase == 3) {
                        message.removeExtra("afterUnregister");
                        if (Build.VERSION.SDK_INT >= 33)
                            app.registerReceiver(listener, filter, null, handler, Context.RECEIVER_NOT_EXPORTED);
                        else app.registerReceiver(listener, filter, null, handler);
                    } else if (phase == 4) {
                        message.setAction(chainAction);
                        message.removeFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
                    } else if (phase == 5) {
                        message.addFlags(Intent.FLAG_RECEIVER_NO_ABORT);
                    } else if (phase == 6) {
                        app.unregisterReceiver(listener);
                        message.setAction(action).addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
                    } else {
                        Bundle state = new Bundle();
                        state.putString("event", "dynamic/" + (app == boundApplication) + codes);
                        observer.send(0, state);
                        thread.quitSafely();
                        return;
                    }
                    app.sendOrderedBroadcast(message, null, this, handler, 41, null, null);
                }
            };
            app.sendOrderedBroadcast(message, null, completion, handler, 41, null, null);
        }

        @Override public void onReceive(Context context, Intent intent) {
            if ("com.xrdroid.fixture.DYNAMIC_CHAIN".equals(intent.getAction())) {
                setResultCode(getResultCode() == 52 && "dynamic:result".equals(getResultData()) ? 53 : 99);
                return;
            }
            if (intent.getBooleanExtra("lookup", false)) {
                setResultCode(new ComponentName(context, Mail.class).equals(intent.getComponent()) ? 61 : 99);
                return;
            }
            ResultReceiver observer = intent.getParcelableExtra("observer");
            Bundle state = new Bundle();
            if (intent.getBooleanExtra("registered", false)) {
                Context app = context.getApplicationContext();
                boolean valid = Bootstrap.owns(app) && isOrderedBroadcast() && getResultCode() == 41
                        && new ComponentName(context, Mail.class).equals(intent.getComponent())
                        && "com.xrdroid.fixture.MAIL".equals(intent.getAction())
                        && !intent.hasExtra("TARGET_SESSION") && !intent.hasExtra("TARGET_APK")
                        && "android.app.ReceiverRestrictedContext".equals(context.getClass().getName());
                state.putString("event", "system-mail/" + (app == boundApplication) + "/" + valid);
                observer.send(0, state);
                PendingResult pending = goAsync();
                new Handler(Looper.getMainLooper()).post(() -> {
                    pending.setResultCode(53);
                    pending.finish();
                });
                return;
            }
            if ("com.xrdroid.fixture.DYNAMIC_PROBE".equals(intent.getAction())) {
                dynamic(context.getApplicationContext(), observer);
                return;
            }
            boolean chain = "com.xrdroid.fixture.CHAIN".equals(intent.getAction());
            if (chain && fanout(context, intent, isOrderedBroadcast())) return;
            if ("com.xrdroid.fixture.ORDERED_RELAY".equals(intent.getAction()) || chain) {
                Context app = context.getApplicationContext();
                if (intent.hasExtra("origin")) {
                    boolean component = new ComponentName(context, Mail.class).equals(intent.getComponent());
                    if (!component) Log.e("XrServiceProbe", "Mail received " + intent.getComponent());
                    boolean valid = Looper.myLooper() == Looper.getMainLooper()
                            && component && !intent.hasExtra("firstOnly") && originalPayload(intent)
                            && isOrderedBroadcast() && getResultCode() == (chain ? 43 : 41)
                            && payload(intent.getExtras(), 40) && payload(getResultExtras(false), chain ? 43 : 41)
                            && (chain ? "first" : "initial").equals(getResultData())
                            && getResultExtras(true).getInt("seed") == (chain ? 9 : 7)
                            && intent.getIntExtra("origin", 0) == android.os.Process.myPid()
                            && !intent.hasExtra("TARGET_SESSION") && Bootstrap.owns(app);
                    PendingResult pending = goAsync();
                    String mode = intent.getStringExtra("mode");
                    boolean metadata = !lookupMode(mode) || receiverMetadata(context, pending, mode);
                    new Handler(Looper.getMainLooper()).post(() -> {
                        Bundle extras = new Bundle();
                        extras.putInt("reply", 8);
                        extras.putParcelable("payload", new Payload(42));
                        pending.setResult(valid && metadata ? 42 : 99, "delivered", extras);
                        pending.finish();
                    });
                    return;
                }
                if (intent.getBooleanExtra("fanout", false)) {
                    app.sendBroadcast(new Intent(intent).setComponent(null).setPackage(app.getPackageName())
                            .setAction("com.xrdroid.fixture.CHAIN").putExtra("origin", android.os.Process.myPid()));
                    return;
                }
                HandlerThread thread = new HandlerThread("private-result");
                thread.start();
                Intent original = new Intent(intent).putExtra("origin", android.os.Process.myPid());
                String mode = intent.getStringExtra("mode");
                boolean cross = mode != null && mode.startsWith("cross");
                boolean stopAfterFirst = "crossNull".equals(mode) || "crossEmpty".equals(mode)
                        || "crossAbort".equals(mode) || "abort".equals(mode) || "staleOwner".equals(mode)
                        || "bothMissing".equals(mode);
                boolean miss = !cross && !"explicit".equals(mode) && !"chain".equals(mode)
                        && !stopAfterFirst && !lookupMode(mode) && !"noAbort".equals(mode);
                if ("noAbort".equals(mode) || "crossNoAbort".equals(mode)) original.addFlags(Intent.FLAG_RECEIVER_NO_ABORT);
                if ("missing".equals(mode)) {
                    original.setClassName("com.xrdroid.fixture", "com.xrdroid.fixture.Absent");
                } else if (!"explicit".equals(mode)) {
                    original.setComponent(null).setPackage(app.getPackageName())
                            .setAction("unmatched".equals(mode) ? "com.xrdroid.fixture.NO_MATCH"
                                    : cross ? "com.xrdroid.fixture.CROSS" : "com.xrdroid.fixture.CHAIN");
                    if ("registered".equals(mode)) original.addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
                }
                Bundle seed = new Bundle();
                seed.putInt("seed", 7);
                seed.putParcelable("payload", new Payload(41));
                original.putExtra("payload", new Payload(40));
                Bundle nested = new Bundle();
                nested.putInt("sequence", 1);
                if ("crossPass".equals(mode) || "chain".equals(mode)) original.putExtra("nested", nested);
                Intent expected = new Intent(original);
                app.sendOrderedBroadcast(original, null, new BroadcastReceiver() {
                    @Override public void onReceive(Context owner, Intent result) {
                        boolean valid = payload(result.getExtras(), 40) && payload(getResultExtras(false), miss ? 41 : stopAfterFirst ? 43 : 42)
                                && originalPayload(result)
                                && expected.filterEquals(result) && !result.hasExtra("firstOnly")
                                && !result.hasExtra("XR_ORDERED_ABORT")
                                && (!"crossNull".equals(mode) || getResultData() == null)
                                && (!"crossEmpty".equals(mode) || "".equals(getResultData()))
                                && !result.hasExtra("TARGET_SESSION")
                                && result.getIntExtra("origin", 0) == android.os.Process.myPid();
                        state.putString("event", "ordered-relay/" + (app == boundApplication)
                                + "/" + getResultCode() + "/" + getResultData() + "/"
                                + getResultExtras(true).getInt(miss || stopAfterFirst ? "seed" : "reply") + "/" + valid
                                + "/" + (owner == app) + "/" + (Thread.currentThread() == thread));
                        if (miss) {
                            observer.send(0, state);
                            thread.quitSafely();
                        } else {
                            PendingResult resultToken = goAsync();
                            new Handler(thread.getLooper()).post(() -> {
                                resultToken.finish();
                                observer.send(0, state);
                                thread.quitSafely();
                            });
                        }
                    }
                }, new Handler(thread.getLooper()), 41, "initial", seed);
                original.putExtra("origin", -1);
                nested.putInt("sequence", 2);
                return;
            }
            if ("com.xrdroid.fixture.RELAY".equals(intent.getAction())) {
                Context app = context.getApplicationContext();
                boolean service = app == boundApplication;
                int origin = intent.getIntExtra("origin", 0);
                boolean valid = !isOrderedBroadcast() && Bootstrap.owns(app)
                        && Mail.class.getName().equals(intent.getComponent().getClassName())
                        && (intent.getFlags() & Intent.FLAG_RECEIVER_FOREGROUND) != 0
                        && !intent.hasExtra("TARGET_SESSION") && !intent.hasExtra("TARGET_RECEIVER_CLASS")
                        && !intent.hasExtra("VDSK_ORIG_INTENT") && !intent.hasExtra("XR_RECEIVER_WORKER")
                        && Looper.myLooper() == Looper.getMainLooper();
                if (origin == 0) {
                    state.putString("event", "send/" + service + "/" + valid);
                    observer.send(0, state);
                    Intent next = new Intent(intent).putExtra("origin", android.os.Process.myPid());
                    app.sendBroadcast(next);
                } else {
                    state.putString("event", "receive/" + service + "/" + valid
                            + "/" + (origin == android.os.Process.myPid()));
                    observer.send(0, state);
                }
                return;
            }
            boolean ordered = isOrderedBroadcast();
            boolean async = intent.getBooleanExtra("async", false);
            boolean handler = false, framework = false, nested = false;
            for (StackTraceElement frame : Thread.currentThread().getStackTrace()) {
                if (frame.getClassName().equals("android.app.ActivityThread$H")
                        && frame.getMethodName().equals("handleMessage")) handler = true;
                if (frame.getClassName().equals("android.app.ActivityThread")
                        && frame.getMethodName().equals("handleReceiver")) framework = true;
                if (frame.getClassName().startsWith("com.sanbuff.stub.StubReceiverBase")
                        && frame.getMethodName().equals("onReceive")) nested = true;
            }
            Log.i("XrServiceProbe", "mail handler=" + handler + " framework=" + framework + " nested=" + nested);
            boolean valid = handler && framework && !nested
                    && (Build.VERSION.SDK_INT != 36 || !Bootstrap.receiverAttachNested)
                    && "android.app.ReceiverRestrictedContext".equals(context.getClass().getName())
                    && intent.getClass() == Intent.class
                    && new ComponentName(context, Mail.class).equals(intent.getComponent())
                    && !intent.hasExtra("TARGET_SESSION") && !intent.hasExtra("TARGET_APK")
                    && !intent.hasExtra("XR_RECEIVER_WORKER")
                    && !intent.hasExtra("com.xrdroid.venture.PROVIDERS")
                    && ordered && getResultCode() == 32 && "initial".equals(getResultData())
                    && getResultExtras(false) != null && getResultExtras(false).getInt("seed") == 7
                    && Looper.myLooper() == Looper.getMainLooper()
                    && "com.xrdroid.fixture".equals(context.getPackageName());
            // The same registration must be rejected here and allowed in Application.onCreate.
            try {
                context.registerReceiver(this, new IntentFilter(Intent.ACTION_TIME_TICK));
                context.unregisterReceiver(this);
                valid = false;
            } catch (ReceiverCallNotAllowedException expected) {
                Log.i("XrServiceProbe", "receiver registration restricted");
            }
            Context app = context.getApplicationContext();
            String process = context.getApplicationInfo().processName;
            Context[] seen = new Context[1];
            Thread reader = new Thread(() -> seen[0] = ((ContextWrapper) app).getBaseContext());
            reader.start();
            try {
                reader.join(1000);
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
                throw new IllegalStateException(interrupted);
            }
            boolean stable = !reader.isAlive() && seen[0] == Bootstrap.base
                    && ((ContextWrapper) app).getBaseContext() == Bootstrap.base;
            Log.i("XrServiceProbe", "receiver stable base=" + stable);
            Context inflaterOwner = android.view.LayoutInflater.from(context).getContext();
            Log.i("XrServiceProbe", "receiver inflater owner=" + inflaterOwner.getClass().getName()
                    + " application=" + (inflaterOwner == app));
            boolean owner = inflaterOwner == app && Bootstrap.owns(app)
                    && stable && "android.app.ContextImpl".equals(Bootstrap.base.getClass().getName()) && context.getApplicationInfo() == app.getApplicationInfo()
                    && (!intent.getBooleanExtra("requireService",false) || app == boundApplication)
                    && context.getClassLoader() == app.getClassLoader()
                    && context.getClassLoader() == Mail.class.getClassLoader()
                    && "com.xrdroid.fixture:worker".equals(process)
                    && process.equals(app.getApplicationInfo().processName);
            state.putString("event", "mail/" + ordered + "/" + valid + "/" + async
                    + "/" + owner + "/" + process + "/" + (app == null ? null : app.getApplicationInfo().processName));
            observer.send(0, state);
            if (!valid) return;
            Bundle extras = new Bundle();
            extras.putInt("reply", 8);
            String failure = intent.getStringExtra("failure");
            if (failure != null) {
                setResult(36, failure, extras);
                if (!failure.equals("sync")) {
                    PendingResult pending = goAsync();
                    if (failure.equals("finished")) pending.finish();
                }
                throw new IllegalStateException("fixture receiver " + failure);
            }
            if (async) {
                PendingResult result = goAsync();
                new Handler(Looper.getMainLooper()).postDelayed(() -> {
                    boolean restored = ((ContextWrapper) app).getBaseContext() == Bootstrap.base;
                    result.setResult(restored ? 34 : 99, restored ? "async" : "stale-base", extras);
                    result.finish();
                }, 90);
            } else {
                setResult(33, "sync", extras);
            }
        }
    }
    private final IBinder binder = new Binder();
    private final String id = java.util.UUID.randomUUID().toString();
    private ResultReceiver receiver;
    private int creates;
    private IBinder creationToken;

    private IBinder attachedToken() {
        try {
            java.lang.reflect.Field token = Service.class.getDeclaredField("mToken");
            token.setAccessible(true);
            return (IBinder) token.get(this);
        } catch (ReflectiveOperationException e) {
            throw new AssertionError(e);
        }
    }
    private boolean registered;
    private boolean createdByFramework;
    private boolean queuedCreate;
    private final BroadcastReceiver local = new BroadcastReceiver() {
        public void onReceive(Context c, Intent i) {}
    };
    private void signal(String event, Intent intent, int startId) {
        if (creationToken == null || creationToken != attachedToken())
            throw new AssertionError("service token changed during " + event);
        if (intent != null) receiver = intent.getParcelableExtra("receiver");
        String handler = "";
        boolean queued = false;
        for (StackTraceElement frame : Thread.currentThread().getStackTrace()) {
            if (handler.isEmpty() && "android.app.ActivityThread".equals(frame.getClassName())
                    && frame.getMethodName().startsWith("handle")) handler = frame.getMethodName();
            if ("android.app.ActivityThread$H".equals(frame.getClassName())
                    && "handleMessage".equals(frame.getMethodName())) queued = true;
        }
        String value = event + "/" + id + "/" + creates + "/" + handler + "/" + startId
                + "/" + (Looper.myLooper() == Looper.getMainLooper()) + "/" + registered + "/" + createdByFramework + "/" + android.os.Process.myPid() + "/" + queuedCreate + "/" + queued + "/" + Bootstrap.owns(getApplication());
        Log.i("XrServiceProbe", value);
        if (receiver != null) {
            Bundle data = new Bundle();
            data.putString("event", value);
            receiver.send(0, data);
        }
    }
    @Override public void onCreate() {
        super.onCreate();
        // The service reservation still contains the two raw manifest rows.
        Bootstrap.restorePool("xr-service-1", 256 + 2 * 2560);
        if (Bootstrap.networkHost != null) retained = Entry.checkServiceNetwork(this, null);
        creates++;
        android.content.pm.ApplicationInfo info = getApplicationInfo();
        String suffix = "/virtual/default/com.xrdroid.fixture";
        if (info != getApplication().getApplicationInfo()
                || info.dataDir == null || !info.dataDir.endsWith(suffix)
                || info.deviceProtectedDataDir == null || !info.deviceProtectedDataDir.endsWith(suffix)
                || info.dataDir.equals(info.deviceProtectedDataDir))
            throw new AssertionError("Service ApplicationInfo owner or storage mismatch "
                    + info.dataDir + " / " + info.deviceProtectedDataDir);
        creationToken = attachedToken();
        if (creationToken == null) throw new AssertionError("CREATE missing token");
        for (StackTraceElement frame : Thread.currentThread().getStackTrace()) {
            if ("android.app.ActivityThread".equals(frame.getClassName())
                    && "handleCreateService".equals(frame.getMethodName())) createdByFramework = true;
            if ("android.app.ActivityThread$H".equals(frame.getClassName())
                    && "handleMessage".equals(frame.getMethodName())) queuedCreate = true;
        }
        IntentFilter filter = new IntentFilter("com.xrdroid.fixture.LOCAL");
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(local, filter, Context.RECEIVER_NOT_EXPORTED);
        else registerReceiver(local, filter);
        registered = true;
        signal("create", null, 0);
    }
    private void sendGate(ResultReceiver resume) {
        Bundle data = new Bundle();
        // The runner cannot load the guest's anonymous receiver class.
        Parcel parcel = Parcel.obtain();
        try {
            resume.writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            data.putParcelable("resume", ResultReceiver.CREATOR.createFromParcel(parcel));
        } finally { parcel.recycle(); }
        receiver.send(1, data);
    }
    private boolean awaitRunner() {
        ConditionVariable released = new ConditionVariable();
        sendGate(new ResultReceiver(null) {
            protected void onReceiveResult(int code, Bundle ignored) { released.open(); }
        });
        return released.block(2000);
    }
    @Override public IBinder onBind(Intent i) {
        Bootstrap.checkRegistration(2);
        if (i.hasExtra("expectedNetwork")) {
            long expected = i.getLongExtra("expectedNetwork", 0);
            if (retained == null || Entry.checkServiceNetwork(this, retained).getActiveNetwork()
                    .getNetworkHandle() != expected)
                throw new AssertionError("wrong network in bound worker");
            StreamProbe.start(getApplication());
        }
        if ("com.xrdroid.fixture.BROADCAST".equals(i.getAction())) boundApplication = getApplication();
        if ("com.xrdroid.fixture.ACTION".equals(i.getAction())) {
            Bundle snapshot = i.getBundleExtra("snapshot");
            IBinder peer = snapshot == null ? null : snapshot.getBinder("peer");
            boolean preserved = peer != null && peer.isBinderAlive() && snapshot.getInt("seed") == 91;
            Log.i("XrServiceProbe", "bind snapshot preserved=" + preserved);
            signal(preserved ? "bind" : "bad-snapshot", i, 0);
        } else signal("bind", i, 0);
        if (i.getBooleanExtra("cancelDuringBind", false)) {
            if (!awaitRunner()) signal("cancel-timeout", null, 0);
            else signal("resumed", null, 0);
        }
        if (i.getBooleanExtra("stopInsideBind", false)) {
            boolean first = stopSelfResult(37);
            boolean repeated = stopSelfResult(37);
            signal(repeated ? "early-duplicate" : first ? "early-stop" : "early-rejected", null, 0);
        }
        if (i.getBooleanExtra("stopAfterBind", false)) {
            sendGate(new ResultReceiver(new Handler(Looper.getMainLooper())) {
                @Override protected void onReceiveResult(int code, Bundle ignored) {
                    if (code == 0) {
                        stopSelf();
                        signal("bound-stop", null, 0);
                    } else {
                        boolean first = stopSelfResult(37);
                        boolean repeated = stopSelfResult(37);
                        signal(repeated ? "bound-duplicate" : first ? "bound-stop" : "bound-rejected", null, 0);
                    }
                }
            });
        }
        if (i.getBooleanExtra("nullBinding", false)) return null;
        if (i.hasExtra("round")) {
            // Simulate a guest normalizing the received Intent in place.
            i.setAction("local.change");
            i.removeExtra("round");
            return new Binder();
        }
        return binder;
    }
    @Override public void onRebind(Intent i) {
        signal(i.getIntExtra("round", 0) == 2 ? "rebind" : "wrong-extra", i, 0);
        i.setAction("local.rebind");
        i.removeExtra("round");
    }
    // Exercise the actual worker registry between reservation and the main
    // looper's delivery. A copied envelope has the same class and token.
    private void checkReservation(Intent source) {
        try {
            // The worker base now belongs to Framework. Locate the test
            // bridge through the installed application, independent of mBase.
            Class<?> thread = Class.forName("android.app.ActivityThread");
            Object current = thread.getMethod("currentActivityThread").invoke(null);
            java.lang.reflect.Field all = thread.getDeclaredField("mAllApplications");
            all.setAccessible(true);
            ClassLoader loader = null;
            for (Object candidate : (java.util.List<?>) all.get(current)) {
                Context context = (Context) candidate;
                if ("com.xrdroid.venture".equals(context.getPackageName()))
                    loader = context.getClassLoader();
            }
            Class<?> bridge = Class.forName("com.xrdroid.venture.XrServiceConnection", false, loader);
            java.lang.reflect.Method reserve = bridge.getDeclaredMethod("reserveLocal", Intent.class, boolean.class);
            java.lang.reflect.Method dispatch = bridge.getDeclaredMethod("dispatchLocal", Intent.class,
                    IBinder.class, boolean.class, java.util.function.Consumer.class);
            reserve.setAccessible(true);
            dispatch.setAccessible(true);
            Intent request = new Intent().putExtra("TARGET_SERVICE_CLASS", getClass().getName())
                    .putExtra("TARGET_PACKAGE", getPackageName())
                    .putExtra("TARGET_APK", getApplicationInfo().sourceDir)
                    .putExtra("VDSK_ORIG_INTENT", new Intent(source));
            IBinder token = (IBinder) reserve.invoke(null, request, false);
            if (token != creationToken) throw new IllegalStateException("wrong reservation token");
            java.util.function.Consumer<IBinder> reply = value ->
                    signal(value == binder ? "reservation-connected" : "reservation-wrong", null, 0);
            if (Boolean.TRUE.equals(dispatch.invoke(null, new Intent(request), token, true, reply))
                    || !Boolean.TRUE.equals(dispatch.invoke(null, request, token, true, reply))
                    || Boolean.TRUE.equals(dispatch.invoke(null, request, token, true, reply))
                    || !Boolean.TRUE.equals(dispatch.invoke(null, request, token, false, null)))
                throw new IllegalStateException("reservation identity or replay");
            signal("reservation-checked", null, 0);
            // A local BIND envelope has no system registration. Passing one
            // to operation 22 must never create an unowned sibling service.
            Intent sibling = new Intent(source).setClassName(getPackageName(), Sibling.class.getName());
            sibling.removeExtra("checkReservation");
            Intent orphan = new Intent(request)
                    .putExtra("TARGET_SERVICE_CLASS", Sibling.class.getName())
                    .putExtra("VDSK_ORIG_INTENT", sibling);
            Class<?> app = Class.forName("com.sanbuff.virtual.VApp", false, loader);
            Object policy = app.getMethod("nativeExc", int.class, Object.class, Object.class, Object.class)
                    .invoke(null, 22, this, orphan, 991);
            if (!Integer.valueOf(START_NOT_STICKY).equals(policy))
                throw new IllegalStateException("stub restart policy changed");
            new Handler(Looper.getMainLooper()).post(() -> signal("orphan-barrier", null, 0));
        } catch (ReflectiveOperationException | RuntimeException error) {
            Log.e("XrServiceProbe", "reservation test", error);
            signal("reservation-failed", null, 0);
        }
    }
    private final ServiceConnection localClient = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName name, IBinder service) {
            if (name.getClassName().equals(Sibling.class.getName()))
                signal(service instanceof Binder && service != binder ? "sibling-connected" : "wrong-sibling", null, 0);
            else signal(service == binder ? "local-connected" : "different-binder", null, 0);
        }
        @Override public void onServiceDisconnected(ComponentName name) {
            signal("unexpected-disconnect", null, 0);
        }
    };
    private android.database.ContentObserver subscription;
    private void observePanel(boolean available) {
        android.net.Uri primary = android.net.Uri.parse("content://com.xrdroid.fixture.primary");
        if (subscription == null) {
            subscription = new android.database.ContentObserver(new Handler(Looper.getMainLooper())) {
                int count;
                @Override public void onChange(boolean self, java.util.Collection<android.net.Uri> uris, int flags) {
                    java.util.Iterator<android.net.Uri> it = uris.iterator();
                    android.net.Uri b = it.next();
                    String pid = b.getPathSegments().get(1);
                    boolean ok = !self && flags == android.content.ContentResolver.NOTIFY_UPDATE
                            && uris.size() == 2 && "b".equals(b.getLastPathSegment())
                            && "a".equals(it.next().getLastPathSegment());
                    sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                            .setPackage("com.xrdroid.fixturehost")
                            .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                            .putExtra("observed", (ok ? pid : "bad") + "/" + android.os.Process.myPid()
                                    + "/" + ++count));
                    if (count == 2) {
                        getContentResolver().unregisterContentObserver(this);
                        getContentResolver().call(primary, "change", null, null);
                    }
                }
            };
            getContentResolver().registerContentObserver(android.net.Uri.withAppendedPath(primary, "watch"),
                    true, subscription);
        }
        if (available) {
            getContentResolver().call(primary, "change", null, null);
            getContentResolver().notifyChange(primary.buildUpon().appendPath("reverse")
                    .appendPath(String.valueOf(android.os.Process.myPid())).build(), null,
                    android.content.ContentResolver.NOTIFY_INSERT);
        }
    }

    @Override public int onStartCommand(Intent i, int flags, int id) {
        if (i.hasExtra("providerOwner")) {
            int owner = i.getIntExtra("providerOwner", 0);
            boolean panel = i.getBooleanExtra("panelProvider", false);
            Bundle reply = null;
            try {
                reply = getContentResolver().call(android.net.Uri.parse(
                        "content://com.xrdroid.fixture.primary"), "owner", null, null);
            } catch (RuntimeException error) {
                if (!panel) throw error;
                android.util.Log.w("XrServiceProbe", "panel provider unavailable", error);
            }
            boolean valid = !i.hasExtra("com.xrdroid.venture.PROVIDERS")
                    && reply != null && owner > 0 && owner != android.os.Process.myPid()
                    && reply.getInt("pid") == owner && reply.getBoolean("application");
            if (panel) {
                boolean initial = owner == 0 && reply == null && (i.getBooleanExtra("emptyWorker", false)
                        ? Bootstrap.startedWithoutProviders(getApplication()) : Bootstrap.owns(getApplication()));
                String result = initial ? "absent" : String.valueOf(valid ? owner : -1);
                if (initial || valid) observePanel(valid);
                if (valid && Bootstrap.owns(getApplication())) {
                    if (i.getBooleanExtra("returnViaService", false))
                        startService(new Intent(this, Entry.PanelWorker.class).putExtra("queryWorker", true));
                    else
                        sendBroadcast(new Intent(this, Entry.PanelMail.class).putExtra("queryWorker", true));
                }
                sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                        .setPackage("com.xrdroid.fixturehost")
                        .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                        .putExtra("provider", result + "/" + android.os.Process.myPid() + "/" + this.id));
            } else signal(valid ? "provider-owner" : "wrong-provider", i, id);
            return START_NOT_STICKY;
        }
        if (i.hasExtra("foreground")) {
            if (i.getBooleanExtra("foreground", false)) {
                String channel = i.getStringExtra("probeChannel");
                android.app.Notification n = new android.app.Notification.Builder(this, channel)
                        .setSmallIcon(android.R.drawable.ic_dialog_info)
                        .setContentTitle("Foreground service probe").build();
                startForeground(channel.hashCode() | 1, n,
                        android.content.pm.ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
            } else {
                stopForeground(STOP_FOREGROUND_REMOVE);
            }
            int expected = i.getBooleanExtra("foreground", false)
                    ? android.content.pm.ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC : 0;
            int actual = getForegroundServiceType();
            signal(actual == expected ? "start" : "bad-foreground-type-" + actual, i, id);
            return START_NOT_STICKY;
        }
        if (i.getBooleanExtra("checkReservation", false)) {
            // An SDK wrapper can report the guest package without going through
            // the container's Context. The system still owns the creator UID.
            Context sdk = new ContextWrapper(this) {
                @Override public String getPackageName() { return "com.xrdroid.fixture"; }
            };
            Intent payload = new Intent("com.xrdroid.fixture.CREATOR").setPackage(sdk.getPackageName());
            PendingIntent sender = PendingIntent.getBroadcast(sdk, id, payload, PendingIntent.FLAG_IMMUTABLE);
            try {
                if (!i.getStringExtra("expectedCreator").equals(sender.getCreatorPackage())
                        || sender.getCreatorUid() != android.os.Process.myUid()
                        || !sdk.getPackageName().equals(payload.getPackage())) {
                    signal("wrong-creator", i, id);
                    return START_NOT_STICKY;
                }
                AlarmManager alarms = getApplication().getSystemService(AlarmManager.class);
                alarms.set(AlarmManager.ELAPSED_REALTIME, SystemClock.elapsedRealtime() + 3600000L, sender);
                alarms.cancel(sender);
            } finally {
                sender.cancel();
            }
            signal("start", i, id);
            checkReservation(i);
            return START_NOT_STICKY;
        }
        if (i.hasExtra("localBind")) {
            signal("start", i, id);
            if (i.getBooleanExtra("localBind", false)) {
                Intent target = new Intent(i);
                if (i.getBooleanExtra("sibling",false)) {
                    target.setClassName(getPackageName(),Sibling.class.getName());
                    if (getApplication().bindService(target, localClient, 0)) {
                        signal("created-without-auto", null, 0);
                        return START_NOT_STICKY;
                    }
                    signal("cold-skipped", null, 0);
                }
                if (!getApplication().bindService(target, localClient, Context.BIND_AUTO_CREATE))
                    signal("local-rejected", null, 0);
            } else {
                getApplication().unbindService(localClient);
            }
            return START_NOT_STICKY;
        }
        if (i.getBooleanExtra("stopAfterSibling", false)) {
            signal("start", i, id);
            sendGate(new ResultReceiver(new Handler(Looper.getMainLooper())) {
                @Override protected void onReceiveResult(int code, Bundle data) {
                    signal(stopSelfResult(id) ? "last-stop" : "last-rejected", null, id);
                }
            });
            return START_NOT_STICKY;
        }
        if (i.getBooleanExtra("holdSibling", false)) {
            signal("start", i, id);
            if (!awaitRunner()) signal("sibling-timeout", null, id);
            return START_NOT_STICKY;
        }
        if (i.getBooleanExtra("stopDuringRestart", false)) {
            signal("start", i, id);
            if (!awaitRunner()) signal("gate-timeout", null, id);
            else signal(stopSelfResult(id) ? "stale-accepted" : "stale-rejected", null, id);
            return START_NOT_STICKY;
        }
        if (i.getBooleanExtra("pauseOnce", false)) SystemClock.sleep(120);
        if (i.getBooleanExtra("self", false)) {
            boolean stale = stopSelfResult(id + 1);
            boolean accepted = stopSelfResult(id);
            boolean repeated = stopSelfResult(id);
            signal(repeated ? "duplicate-stop" : !stale && accepted ? "self" : "bad-self", i, id);
        } else signal("start", i, id);
        return START_NOT_STICKY;
    }
    @Override public boolean onUnbind(Intent i) {
        int round = i.getIntExtra("round", 0);
        signal(round > 0 ? "release" + round : "unbind", null, 0);
        return round > 0;
    }
    @Override public void onDestroy() {
        signal("destroy", null, 0);
        if (registered) unregisterReceiver(local);
        super.onDestroy();
    }
}
