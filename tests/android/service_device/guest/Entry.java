// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.fixture;

import android.content.Intent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.IntentFilter;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkInfo;

public final class Entry extends android.app.Activity {
    private static final String KEY = "com.xrdroid.fixture.resumed";
    private static final String CROSS = "com.xrdroid.fixture.cross";

    // The connectivity suite observes the device network without making a request.
    private static Network panelNetwork;
    static ConnectivityManager checkServiceNetwork(android.app.Service service, ConnectivityManager retained) {
        checkServiceNotifications(service);
        ConnectivityManager actual = service.getSystemService(ConnectivityManager.class);
        if (Bootstrap.networkHost == null || Bootstrap.hostManager == null
                || Bootstrap.networkHost.getSystemService(ConnectivityManager.class) != Bootstrap.hostManager
                || actual == Bootstrap.hostManager || (retained != null && retained != actual)
                || !checkNetwork(service).equals(checkNetwork(service.getApplication())))
            throw new AssertionError("service network owner mismatch");
        android.util.Log.i("XrServiceProbe", "service network " + (retained == null ? "created" : "retained"));
        return actual;
    }

    private static void checkServiceNotifications(android.app.Service service) {
        android.app.NotificationManager owner =
                service.getApplication().getSystemService(android.app.NotificationManager.class);
        android.app.NotificationManager manager = service.getSystemService(android.app.NotificationManager.class);
        String id = "service." + android.os.Process.myPid();
        owner.createNotificationChannel(new android.app.NotificationChannel(
                id, "Service fixture", android.app.NotificationManager.IMPORTANCE_LOW));
        if (manager.getNotificationChannel(id) == null)
            throw new AssertionError("service cannot see application channel");
        if (manager != owner || service.getSystemService(android.app.AlarmManager.class)
                != service.getApplication().getSystemService(android.app.AlarmManager.class))
            throw new AssertionError("service retained uninstalled manager owner");
        android.util.Log.i("XrServiceProbe", "service manager owner " + service.getClass().getName());
    }

    @SuppressWarnings("deprecation")
    static Network checkNetwork(Context context) {
        ConnectivityManager manager = context.getSystemService(ConnectivityManager.class);
        Network active = manager.getActiveNetwork();
        NetworkInfo legacy = manager.getActiveNetworkInfo();
        NetworkCapabilities caps = manager.getNetworkCapabilities(active);
        if (active == null || legacy == null || !legacy.isConnected() || !legacy.isAvailable()
                || caps == null || !caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                || (panelNetwork != null && !panelNetwork.equals(active)))
            throw new AssertionError("network mismatch for " + context.getClass());
        for (NetworkInfo info : manager.getAllNetworkInfo())
            if (info.getType() == legacy.getType() && info.isConnected()) return active;
        throw new AssertionError("active network absent from legacy list");
    }

    private static int workerOwner(Context context, String authority) {
        try {
            android.os.Bundle result = context.getContentResolver().call(android.net.Uri.parse(
                    "content://com.xrdroid.fixture." + authority), "owner", null, null);
            if (result != null) return result.getInt("pid", -1);
        } catch (RuntimeException error) {
            android.util.Log.w("XrServiceProbe", "worker provider unavailable", error);
        }
        return -1;
    }

    private static void reportWorker(Context context) {
        int worker = workerOwner(context, "first");
        if (worker > 0 && (workerOwner(context, "last") != worker || workerOwner(context, "alias") != worker))
            throw new AssertionError("exported worker authority and alias must share First's PID");
        context.sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                .setPackage("com.xrdroid.fixturehost")
                .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                .putExtra("reverse", android.os.Process.myPid() + "/" + worker));
    }

    public static final class PanelMail extends android.content.BroadcastReceiver {
        @Override public void onReceive(android.content.Context context, Intent intent) {
            if (intent.getBooleanExtra("localMail", false)
                    && (!"com.xrdroid.fixture.LOCAL_MAIL".equals(intent.getAction())
                    || !intent.hasCategory("com.xrdroid.fixture.LOCAL_CATEGORY")
                    || (intent.getFlags() & Intent.FLAG_RECEIVER_REGISTERED_ONLY) != 0
                    || intent.hasExtra("TARGET_SESSION") || intent.hasExtra("TARGET_IMAGE_ID")))
                throw new AssertionError("local broadcast envelope leaked into guest");
            if (Inbox.current == null || context.getApplicationContext() != Inbox.owner)
                throw new AssertionError("receiver used another main Application");
            if (panelNetwork != null) checkNetwork(context);
            if (intent.getBooleanExtra("queryWorker", false)) {
                reportWorker(context);
                return;
            }
            context.sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                    .setPackage("com.xrdroid.fixturehost")
                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                    .putExtra("pid", android.os.Process.myPid()).putExtra("panelMail", true));
        }
    }

    public static final class PanelChild extends android.app.Activity {
        @Override protected void onResume() {
            super.onResume();
            if (getApplication() != Inbox.owner || getIntent().hasExtra("TARGET_SESSION"))
                throw new AssertionError("wrong child owner or leaked session");
            // The later panel service must not mask a failed Activity retry.
            Bootstrap.checkRegistration(1);
            sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                    .setPackage("com.xrdroid.fixturehost")
                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                    .putExtra("child", android.os.Process.myPid()));
            finish();
        }
    }

    public static final class PanelWorker extends android.app.Service {
        private ConnectivityManager retained;
        @Override public void onCreate() {
            super.onCreate();
            if (panelNetwork != null) retained = checkServiceNetwork(this, null);
        }
        @Override public android.os.IBinder onBind(Intent intent) { return null; }
        @Override public int onStartCommand(Intent intent, int flags, int id) {
            if (getApplication() != Inbox.owner || Inbox.current == null ||
                    getClassLoader() != Inbox.current.getClassLoader())
                throw new AssertionError("second main Application or loader");
            if (panelNetwork != null) checkServiceNetwork(this, retained);
            if (intent.getBooleanExtra("openChild", false))
                Inbox.current.startActivity(new Intent(Inbox.current, PanelChild.class));
            if (intent.getBooleanExtra("queryWorker", false)) {
                reportWorker(this);
                stopSelf(id);
                return START_NOT_STICKY;
            }
            sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                    .setPackage("com.xrdroid.fixturehost")
                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                    .putExtra("pid", android.os.Process.myPid()).putExtra("panelService", true));
            stopSelf(id);
            return START_NOT_STICKY;
        }
    }

    public static final class Inbox extends android.app.Activity {
        private static android.app.Application owner;
        private static Inbox current;
        private android.webkit.WebView browser;
        private boolean releaseProcess;
        private boolean retryRegistration;
        private int previousPid;

        private void checkRemoteProvider() {
            android.net.Uri root = android.net.Uri.parse("content://com.xrdroid.fixture.primary/reverse");
            getContentResolver().registerContentObserver(root, true,
                    new android.database.ContentObserver(null) {
                        @Override public void onChange(boolean self, android.net.Uri uri, int flags) {
                            getContentResolver().unregisterContentObserver(this);
                            String worker = !self && flags == android.content.ContentResolver.NOTIFY_INSERT
                                    ? uri.getLastPathSegment() : "bad";
                            sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                                    .setPackage("com.xrdroid.fixturehost")
                                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                                    .putExtra("workerChange", android.os.Process.myPid() + "/" + worker));
                        }
                    });
            startService(new Intent(this, Probe.class)
                    .putExtra("providerOwner", android.os.Process.myPid())
                    .putExtra("returnViaService", previousPid != 0)
                    .putExtra("panelProvider", true));
        }

        @Override protected void onActivityResult(int request, int code, Intent data) {
            super.onActivityResult(request, code, data);
            sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                    .setPackage("com.xrdroid.fixturehost")
                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                    .putExtra("returned", request + "/" + code + "/" + (data == null ? null : data.getAction())
                            + "/" + previousPid + "/" + android.os.Process.myPid()));
        }

        @Override protected void onCreate(android.os.Bundle state) {
            super.onCreate(state);
            if (state != null) previousPid = state.getInt("previousPid");
            retryRegistration = Bootstrap.restorePool("xr-activity-1", 256);
            if (checkSelfPermission(android.Manifest.permission.ACCESS_NETWORK_STATE)
                    == android.content.pm.PackageManager.PERMISSION_GRANTED) observeNetwork();
        }

        private void observeNetwork() {
            StreamProbe.start(getApplication());
            panelNetwork = checkNetwork(getApplication());
            checkNetwork(this);
            ConnectivityManager app = getApplication().getSystemService(ConnectivityManager.class);
            app.registerDefaultNetworkCallback(new ConnectivityManager.NetworkCallback() {
                private boolean reported;
                @Override public void onCapabilitiesChanged(Network network, NetworkCapabilities capabilities) {
                    if (reported || !network.equals(panelNetwork)
                            || !capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)) return;
                    reported = true;
                    app.unregisterNetworkCallback(this);
                    sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                            .setPackage("com.xrdroid.fixturehost")
                            .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                            .putExtra("network", network.getNetworkHandle()));
                }
            }, new android.os.Handler(getMainLooper()));
        }

        @Override protected void onSaveInstanceState(android.os.Bundle state) {
            super.onSaveInstanceState(state);
            if (!releaseProcess) return;
            releaseProcess = false;
            state.putInt("previousPid", android.os.Process.myPid());
            // Detach the stopped instance before exiting. PICO otherwise
            // removes a recently launched task on process death.
            android.os.Handler handler = new android.os.Handler(getMainLooper());
            handler.postDelayed(() -> {
                try {
                    java.lang.reflect.Method release = android.app.Activity.class.getDeclaredMethod("releaseInstance");
                    release.setAccessible(true);
                    if (!isDestroyed() && !Boolean.TRUE.equals(release.invoke(this)))
                        throw new AssertionError("cannot release stopped panel");
                } catch (ReflectiveOperationException e) {
                    throw new AssertionError(e);
                }
                handler.postDelayed(() -> {
                    if (isDestroyed() && !isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());
                }, 500);
            }, 500);
        }

        private void loadLocalPage() {
            browser = new android.webkit.WebView(this);
            setContentView(browser);
            browser.setWebViewClient(new android.webkit.WebViewClient() {
                private boolean requested;
                @Override public void onPageFinished(android.webkit.WebView view, String url) {
                    android.util.Log.i("XrWebProbe", "finished title=" + view.getTitle()
                            + " height=" + view.getContentHeight() + " attached=" + view.isAttachedToWindow());
                    requestVisual(view, android.os.SystemClock.elapsedRealtime() + 8000);
                }
                private void requestVisual(android.webkit.WebView view, long deadline) {
                    if (view != browser || requested || android.os.SystemClock.elapsedRealtime() >= deadline) return;
                    if (!"fixture-ready".equals(view.getTitle()) || !view.isAttachedToWindow()
                            || view.getContentHeight() <= 0) {
                        view.postDelayed(() -> requestVisual(view, deadline), 30);
                        return;
                    }
                    requested = true;
                    android.util.Log.i("XrWebProbe", "requesting visual state height=" + view.getContentHeight());
                    view.postVisualStateCallback(17, new android.webkit.WebView.VisualStateCallback() {
                        @Override public void onComplete(long id) {
                            if (id != 17 || !view.isAttachedToWindow() ||
                                    view.getContentHeight() <= 0 || view != browser ||
                                    !"fixture-ready".equals(view.getTitle())) return;
                            android.util.Log.i("XrWebProbe", "visual state complete");
                            sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                                    .setPackage("com.xrdroid.fixturehost")
                                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                                    .putExtra("pid", android.os.Process.myPid()).putExtra("visual", true));
                        }
                    });
                }
            });
            browser.loadData("<title>fixture-ready</title><p>Guest WebView</p>", "text/html", "utf-8");
        }

        @Override protected void onDestroy() {
            if (current == this) current = null;
            if (browser != null) {
                if (browser.getParent() instanceof android.view.ViewGroup)
                    ((android.view.ViewGroup) browser.getParent()).removeView(browser);
                browser.destroy();
                browser = null;
            }
            super.onDestroy();
        }
        @Override protected void onResume() {
            super.onResume();
            android.util.Log.i("XrServiceProbe", "Inbox process=" + android.app.Application.getProcessName()
                    + " expected=" + getApplicationInfo().processName);
            if (!getPackageName().equals(Bootstrap.initialProcess)
                    || !Bootstrap.initialProcess.equals(android.app.Application.getProcessName()))
                throw new AssertionError("process name changed between Application and Activity");
            current = this;
            owner = getApplication();
            if (retryRegistration) {
                retryRegistration = false;
                startActivity(new Intent(this, PanelChild.class));
                return;
            }
            android.app.NotificationManager notifications =
                    owner.getSystemService(android.app.NotificationManager.class);
            String channel = "fixture." + android.os.Process.myPid();
            notifications.createNotificationChannel(new android.app.NotificationChannel(
                    channel, "Fixture", android.app.NotificationManager.IMPORTANCE_LOW));
            if (notifications.getNotificationChannel(channel) == null
                    || getSystemService(android.app.NotificationManager.class)
                            .getNotificationChannel(channel) == null)
                throw new IllegalStateException("notification channel unavailable");
            android.app.LocaleManager locales = owner.getSystemService(android.app.LocaleManager.class);
            android.os.LocaleList saved = locales.getApplicationLocales();
            android.os.LocaleList choice = android.os.LocaleList.forLanguageTags("fr-CA");
            locales.setApplicationLocales(choice);
            if (!choice.equals(getSystemService(android.app.LocaleManager.class).getApplicationLocales())
                    || !choice.equals(owner.getResources().getConfiguration().getLocales()))
                throw new IllegalStateException("guest locale not applied");
            locales.setApplicationLocales(saved);
            if (!saved.equals(locales.getApplicationLocales()))
                throw new IllegalStateException("guest locale not restored");
            int id = getResources().getIdentifier("fixture_identity", "string", getPackageName());
            if (id == 0 || !"guest".equals(getString(id)))
                throw new IllegalStateException("missing guest sentinel");
            getSharedPreferences("inbox", 0).edit().putInt("pid", android.os.Process.myPid()).apply();
            startService(new Intent(this, PanelWorker.class));
            sendBroadcast(new Intent(this, PanelMail.class).setAction("com.xrdroid.fixture.LOCAL_MAIL")
                    .addCategory("com.xrdroid.fixture.LOCAL_CATEGORY").putExtra("localMail", true));
            checkPanelBroadcasts();
            if (previousPid != 0) checkRemoteProvider();
            sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                    .setPackage("com.xrdroid.fixturehost")
                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                    .putExtra("previousPid", previousPid)
                    .putExtra("pid", android.os.Process.myPid()));
        }

        private String checkObserverBatch() {
            android.content.ContentResolver resolver = getContentResolver();
            android.net.Uri root = android.net.Uri.parse("content://com.xrdroid.fixture.primary");
            android.net.Uri a = root.buildUpon().appendPath("a").build();
            android.net.Uri b = root.buildUpon().appendPath("b").build();
            java.util.List<String> calls = new java.util.ArrayList<>();
            java.util.List<String> independent = new java.util.ArrayList<>();
            android.database.ContentObserver second = new android.database.ContentObserver(null) {
                @Override public boolean deliverSelfNotifications() { return true; }
                @Override public void onChange(boolean self, java.util.Collection<android.net.Uri> uris, int flags) {
                    independent.add((self ? "self" : "other") + "/" + uris.size());
                }
            };
            android.database.ContentObserver observer = new android.database.ContentObserver(null) {
                @Override public void onChange(boolean self, java.util.Collection<android.net.Uri> uris, int flags) {
                    StringBuilder paths = new StringBuilder();
                    for (android.net.Uri uri : uris) paths.append(uri.getLastPathSegment());
                    calls.add((self ? "self" : "other") + flags + "/" + paths);
                }
            };
            try {
                resolver.registerContentObserver(a, false, observer);
                resolver.registerContentObserver(b, false, observer);
                resolver.notifyChange(java.util.Arrays.asList(b, a), null, android.content.ContentResolver.NOTIFY_UPDATE);
                resolver.notifyChange(a, observer, 0);
                resolver.registerContentObserver(root, true, observer);
                resolver.notifyChange(b, null, 0);
                resolver.registerContentObserver(a, false, second);
                resolver.notifyChange(a, second, android.content.ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS);
            } finally {
                resolver.unregisterContentObserver(observer);
                resolver.unregisterContentObserver(second);
            }
            resolver.notifyChange(a, null, 0);
            android.util.Log.i("XrServiceProbe", "observer batches " + calls + " independent=" + independent);
            return calls.equals(java.util.Arrays.asList("other" + android.content.ContentResolver.NOTIFY_UPDATE
                    + "/ba", "other0/bb", "other2/aa")) && independent.equals(java.util.Arrays.asList("self/1"))
                    ? "" : "/observer=" + calls + independent;
        }

        private void checkPanelBroadcasts() {
            String observerFailure = checkObserverBatch();
            String action = "com.xrdroid.fixture.PRIMARY_MAIL";
            BroadcastReceiver listener = new BroadcastReceiver() {
                @Override public void onReceive(Context context, Intent intent) {
                    setResultCode(getResultCode() == 41 && getPackageName().equals(context.getPackageName())
                            && context.getApplicationContext() == owner && getPackageName().equals(intent.getPackage())
                            && intent.getComponent() == null ? 42 : 98);
                    if (intent.getIntExtra("step", -1) == 2) abortBroadcast();
                }
            };
            class Series extends BroadcastReceiver {
                int step;
                String results = "";
                Context registration = owner;
                void start() {
                    registration.registerReceiver(listener, new IntentFilter(action), Context.RECEIVER_NOT_EXPORTED);
                    send();
                }
                void send() {
                    Intent request = new Intent(action).setPackage(getPackageName())
                            .putExtra("pid", android.os.Process.myPid()).putExtra("step", step)
                            .addFlags(Intent.FLAG_RECEIVER_FOREGROUND);
                    if (step == 0) request.addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
                    sendOrderedBroadcast(request, null, this, null, 41, null, null);
                }
                @Override public void onReceive(Context context, Intent intent) {
                    boolean original = getPackageName().equals(context.getPackageName())
                            && getPackageName().equals(intent.getPackage()) && intent.getComponent() == null
                            && intent.getIntExtra("step", -1) == step
                            && ((intent.getFlags() & Intent.FLAG_RECEIVER_REGISTERED_ONLY) != 0) == (step == 0);
                    results += "/" + (original ? getResultCode() : 97);
                    if (++step < 3) {
                        send();
                        return;
                    }
                    registration.unregisterReceiver(listener);
                    if (registration == owner) {
                        registration = Inbox.this;
                        step = 0;
                        start();
                        return;
                    }
                    sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                            .setPackage("com.xrdroid.fixturehost")
                            .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                            .putExtra("series", results + observerFailure));
                }
            }
            new Series().start();
        }

        public static final class Mail extends android.content.BroadcastReceiver {
            @Override public void onReceive(android.content.Context context, Intent intent) {
                boolean local = false;
                try {
                    android.content.pm.PackageInfo pkg = context.getPackageManager()
                            .getPackageInfo("com.xrdroid.fixture", android.content.pm.PackageManager.GET_RECEIVERS);
                    local = pkg.receivers != null && pkg.receivers.length >= 3;
                } catch (android.content.pm.PackageManager.NameNotFoundException missing) {}
                android.util.Log.i("XrServiceProbe", "panel receiver archive=" + local
                        + " prefs=" + owner.getSharedPreferences("inbox", 0).getInt("pid", -1)
                        + " sameApp=" + (owner == context.getApplicationContext())
                        + " manager=" + (owner.getPackageManager() == context.getPackageManager()));
                boolean valid = local && owner != null && owner == context.getApplicationContext()
                        && owner.getSharedPreferences("inbox", 0).getInt("pid", -1) == android.os.Process.myPid()
                        && Bootstrap.owns(owner) && owner.getBaseContext() == Bootstrap.base
                        && "com.xrdroid.fixture".equals(owner.getPackageName())
                        && "com.xrdroid.fixturehost".equals(owner.getOpPackageName())
                        && "android.app.ContextImpl".equals(Bootstrap.base.getClass().getName())
                        && "android.app.ReceiverRestrictedContext".equals(context.getClass().getName())
                        && context.getClassLoader() == Inbox.class.getClassLoader()
                        && intent.getIntExtra("pid", -1) == android.os.Process.myPid()
                        && new android.content.ComponentName(context, Mail.class).equals(intent.getComponent())
                        && !intent.hasExtra("TARGET_SESSION") && isOrderedBroadcast() && getResultCode() == 42;
                PendingResult pending = goAsync();
                new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                    if (valid && intent.getBooleanExtra("loadPage", false)) current.loadLocalPage();
                    if (valid && intent.getBooleanExtra("probeProvider", false)) current.checkRemoteProvider();
                    if (valid && intent.getBooleanExtra("queryWorker", false)) reportWorker(current);
                    if (valid && intent.getBooleanExtra("releaseProcess", false)) {
                        current.releaseProcess = true;
                        current.startActivityForResult(new Intent()
                                .setClassName("com.xrdroid.fixturehost", "android.app.Activity"), 98);
                    }
                    pending.setResultCode(valid && owner.getBaseContext() == Bootstrap.base ? 54 : 99);
                    pending.finish();
                });
            }
        }
    }

    private boolean launched;
    private LifecycleFragment fragment;
    private static final String SAVED = KEY + ".saved";
    private static final class Marker implements java.io.Serializable {
        final int value;
        Marker(int value) { this.value = value; }
    }
    private android.os.Bundle createdWith;

    @Override protected void onSaveInstanceState(android.os.Bundle out) {
        super.onSaveInstanceState(out);
        if (System.getProperty(KEY + ".release") != null) {
            out.putSerializable(SAVED, new Marker(242));
            System.setProperty(SAVED, "saved");
        }
    }

    @Override protected void onRestoreInstanceState(android.os.Bundle state) {
        super.onRestoreInstanceState(state);
        android.widget.TextView label = findViewById(android.R.id.text1);
        if (createdWith != null && createdWith == state && starts == 1 && resumes == 0
                && "XRDroid activity fixture".contentEquals(label.getText()))
            System.setProperty(SAVED, System.getProperty(SAVED) + "/restore");
    }

    @Override protected void onPostCreate(android.os.Bundle state) {
        super.onPostCreate(state);
        if (createdWith != null && createdWith == state)
            System.setProperty(SAVED, System.getProperty(SAVED) + "/post");
        createdWith = null;
    }
    private int starts, restarts, resumes, postResumes, pauses, stops;

    public static final class LifecycleFragment extends android.app.Fragment {
        int starts, resumes, pauses, stops;
        @Override public void onStart() { super.onStart(); starts++; }
        @Override public void onResume() { super.onResume(); resumes++; }
        @Override public void onPause() { pauses++; super.onPause(); }
        @Override public void onStop() { stops++; super.onStop(); }
    }

    @Override protected void onStart() { super.onStart(); starts++; }
    @Override protected void onRestart() { super.onRestart(); restarts++; }
    private int pauseTransactions;

    private void traceTransition(String transition) {
        boolean executor = false, scheduled = false, lifecycle = false;
        for (StackTraceElement frame : Thread.currentThread().getStackTrace()) {
            String owner = frame.getClassName();
            String method = frame.getMethodName();
            executor |= "android.app.servertransaction.TransactionExecutor".equals(owner)
                    && "execute".equals(method);
            scheduled |= "android.app.ActivityThread$H".equals(owner) && "handleMessage".equals(method);
            lifecycle |= ("android.app.servertransaction." + transition + "ActivityItem").equals(owner)
                    && "execute".equals(method);
        }
        boolean registered = registeredActivity() == this;
        android.util.Log.i("XrServiceProbe", transition + " executor=" + executor
                + " scheduled=" + scheduled + " item=" + lifecycle + " registered=" + registered);
        String key = "com.xrdroid.fixture.lifecycleOwner";
        if (System.getProperty(key) != null)
            System.setProperty(key, System.getProperty(key) + "/" +
                    (executor && scheduled && lifecycle && registered ? transition : "invalid"));
        if ("Pause".equals(transition) && executor && scheduled && lifecycle && registered)
            pauseTransactions++;
        if ("Resume".equals(transition) && resumes == 0 &&
                (!executor || !scheduled || !lifecycle || !registered))
            System.setProperty(KEY, "missing-first-resume-transaction");
    }

    @Override protected void onPause() {
        traceTransition("Pause");
        pauses++;
        super.onPause();
    }
    @Override protected void onStop() {
        stops++;
        super.onStop();
        try {
            checkWidgets(this);
            checkWidgets(getApplication());
        } catch (RuntimeException failure) {
            System.setProperty(KEY, "widget-stop-" + failure.getClass().getSimpleName());
            throw failure;
        }
    }

    private static void checkWidgets(android.content.Context context) {
        android.appwidget.AppWidgetManager widgets =
                android.appwidget.AppWidgetManager.getInstance(context);
        android.content.ComponentName provider = new android.content.ComponentName(
                context.getPackageName(), "com.xrdroid.fixture.Widget");
        if (widgets == null || widgets.getAppWidgetIds(provider).length != 0
                || !"com.xrdroid.fixture".equals(context.getPackageName()))
            throw new IllegalStateException("unexpected widget identity");
        android.util.Log.i("XrServiceProbe", "Widget stop " + context.getClass().getSimpleName());
    }
    @Override protected void onPostResume() {
        super.onPostResume();
        postResumes++;
        if (!fragment.isResumed()) System.setProperty(KEY, "fragment-not-resumed");
    }

    private boolean checkLifecycle() {
        String counts = starts + "/" + restarts + "/" + resumes + "/" + postResumes
                + "/" + pauses + "/" + stops + " fragment=" + fragment.starts + "/"
                + fragment.resumes + "/" + fragment.pauses + "/" + fragment.stops;
        android.util.Log.i("XrServiceProbe", "Entry lifecycle " + counts);
        if (pauseTransactions == pauses && starts == stops + 1 && restarts == stops && resumes == pauses + 1
                && resumes == postResumes && starts == fragment.starts && resumes == fragment.resumes
                && pauses == fragment.pauses && stops == fragment.stops && fragment.isResumed())
            return true;
        System.setProperty(KEY, "incomplete-lifecycle-" + counts);
        return false;
    }

    private int results;
    private static boolean repeated;
    private static int destroyed;
    private static final StringBuilder callbacks = new StringBuilder();
    private int nextRequest = 43;

    @Override protected void onCreate(android.os.Bundle state) {
        super.onCreate(state);
        android.widget.TextView label = new android.widget.TextView(this);
        label.setId(android.R.id.text1);
        label.setFreezesText(true);
        label.setText(state == null ? "XRDroid activity fixture" : "not restored");
        setContentView(label);
        fragment = (LifecycleFragment) getFragmentManager().findFragmentByTag("probe");
        if (fragment == null) {
            fragment = new LifecycleFragment();
            getFragmentManager().beginTransaction().add(fragment, "probe").commitNow();
        } else if (state != null && state.getClassLoader() == getClassLoader()
                && state.getSerializable(SAVED) instanceof Marker
                && ((Marker) state.getSerializable(SAVED)).value == 242) {
            createdWith = state;
            System.setProperty(SAVED, System.getProperty(SAVED) + "/create");
        }
    }

    @Override protected void onResume() {
        super.onResume();
        traceTransition("Resume");
        if (throwingResults > 0) recoveryResumes++;
        resumes++;
        if (System.getProperty(KEY + ".release") != null) return;
        if (!Bootstrap.owns(getApplication())) {
            System.setProperty(KEY, "bad-owner");
        } else if (!launched) {
            launched = true;
            repeated = false;
            destroyed = 0;
            callbacks.setLength(0);
            getWindow().getDecorView().post(() -> {
                if (!checkLifecycle()) return;
                initialStub = registeredActivity();
                if (initialStub == null || initialStub == this) {
                    System.setProperty(KEY, "missing-initial-stub");
                    return;
                }
                hostLoader = initialStub.getClass().getClassLoader();
                android.widget.Toast toast = new android.widget.Toast(this);
                android.widget.TextView view = new android.widget.TextView(this) {
                    @Override protected void onAttachedToWindow() {
                        super.onAttachedToWindow();
                        android.view.WindowManager.LayoutParams params =
                                (android.view.WindowManager.LayoutParams) getLayoutParams();
                        String pkg = params.packageName;
                        android.util.Log.i("XrServiceProbe", "Toast owner " + pkg);
                        if (!"com.xrdroid.fixturehost".equals(pkg)
                                || !"com.xrdroid.fixture".equals(Entry.this.getPackageName())) {
                            System.setProperty(KEY, "bad-toast-owner-" + pkg);
                            return;
                        }
                        post(() -> {
                            toast.cancel();
                            startActivityForResult(new Intent().setClassName(
                                    "com.xrdroid.fixture", Detail.class.getName()), 42);
                        });
                    }
                };
                view.setText("XRDroid");
                toast.setView(view);
                toast.show();
            });
        } else {
            // Android may resume the caller before destroying the callee.
            getWindow().getDecorView().post(this::checkReturn);
        }
    }

    private void checkReturn() {
        if (System.getProperty(KEY) != null || !checkLifecycle()) return;
        if (registeredActivity() != initialStub) {
            System.setProperty(KEY, "stub-not-restored");
            return;
        }
        if (resumes != starts) {
            System.setProperty(KEY, "unexpected-result-resume-" + resumes + "-" + starts);
            return;
        }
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
        if (request == 90 || request == 95) {
            boolean covered = request == 95;
            String status = (covered ? coveredFailures : throwingResults) + "/" + recoveryResumes
                    + "/" + (registeredActivity() == initialStub) + "/" + fragment.isResumed()
                    + "/" + (resumes == pauses + 1);
            System.setProperty("com.xrdroid.fixture.recovery", status);
            android.util.Log.i("XrServiceProbe", "result recovery " + status);
            return;
        }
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

    private int coveredFailures;
    private int throwingResults;
    private int recoveryResumes;
    private android.app.Activity initialStub;

    private android.app.Activity registeredActivity() {
        return registeredActivity(this);
    }

    private static android.app.Activity registeredActivity(android.app.Activity recipient) {
        try {
            Class<?> thread = Class.forName("android.app.ActivityThread");
            Object current = thread.getMethod("currentActivityThread").invoke(null);
            java.lang.reflect.Field token = android.app.Activity.class.getDeclaredField("mToken");
            token.setAccessible(true);
            java.lang.reflect.Method lookup = thread.getDeclaredMethod("getActivityClient", android.os.IBinder.class);
            lookup.setAccessible(true);
            Object record = lookup.invoke(current, token.get(recipient));
            if (record == null) return null;
            java.lang.reflect.Field activity = record.getClass().getDeclaredField("activity");
            activity.setAccessible(true);
            return (android.app.Activity) activity.get(record);
        } catch (ReflectiveOperationException | RuntimeException failure) {
            android.util.Log.e("XrServiceProbe", "Cannot check registered recipient", failure);
            return null;
        }
    }

    @Override protected void onActivityResult(int request, int code, Intent data) {
        super.onActivityResult(request, code, data);
        if (request == 97) {
            String key = KEY + ".release";
            System.setProperty(key, System.getProperty(key) + "/" + code + "/" + data.getAction());
            return;
        }
        if (request == 89 || request == 94) {
            if (request == 94) coveredFailures++;
            else throwingResults++;
            throw new IllegalStateException("fixture result callback failure");
        }
        if (request >= 91 && request <= 93) {
            boolean dispatched = false, framework = false, stub = false;
            boolean item = false, send = false, background = false;
            for (StackTraceElement frame : Thread.currentThread().getStackTrace()) {
                String type = frame.getClassName();
                String method = frame.getMethodName();
                stub |= "com.sanbuff.stub.StubActivity".equals(type) && "onActivityResult".equals(method);
                dispatched |= "android.app.Activity".equals(type) && "dispatchActivityResult".equals(method);
                framework |= "android.app.ActivityThread".equals(type) && "deliverResults".equals(method);
                send |= "android.app.ActivityThread".equals(type) && "handleSendResult".equals(method);
                background |= "android.app.servertransaction.TransactionExecutor".equals(type)
                        && "executeNonLifecycleItem".equals(method);
                item |= "android.app.servertransaction.ActivityResultItem".equals(type) && "execute".equals(method);
            }
            boolean registered = registeredActivity() == this;
            dispatched &= framework && send && !stub && registered;
            if (android.os.Build.VERSION.SDK_INT >= 36) dispatched &= item && background;
            android.util.Log.i("XrServiceProbe", "result item=" + item + " send=" + send
                    + " deliver=" + framework + " stub=" + stub + " registered=" + registered
                    + " background=" + background);
            if (data != null && data.hasExtra("request")) {
                dispatched &= data.getIntExtra("request", -1) == request
                        && data.getExtras().getClassLoader() == getClassLoader();
            }
            android.util.Log.i("XrServiceProbe", "guest dispatchActivityResult " + request + "=" + dispatched);
            if (!dispatched) {
                System.setProperty(CROSS, "missing-guest-dispatch");
                return;
            }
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
        boolean executor = false, scheduled = false;
        for (StackTraceElement frame : Thread.currentThread().getStackTrace()) {
            executor |= "android.app.servertransaction.TransactionExecutor".equals(frame.getClassName())
                    && "execute".equals(frame.getMethodName());
            scheduled |= "android.app.ActivityThread$H".equals(frame.getClassName())
                    && "handleMessage".equals(frame.getMethodName());
        }
        boolean registered = registeredActivity() == this;
        android.util.Log.i("XrServiceProbe", "return " + request + " executor=" + executor
                + " scheduled=" + scheduled + " registered=" + registered);
        if (resumes != pauses || fragment.isResumed()) {
            System.setProperty(KEY, "premature-resume-" + request);
            return;
        }
        if (!executor || !scheduled || !registered) {
            System.setProperty(KEY, "missing-framework-transaction-" + request);
            return;
        }
        String expected = request == 42 ? "detail" : request == 43 ? "create" : "start";
        if (code == RESULT_OK && data != null && request == 42 + results
                && expected.equals(data.getAction()))
            results++;
        else
            results = -100;
    }

    private static ClassLoader hostLoader;
    private static android.os.IBinder previousToken;

    private static void checkTokenSlot(android.app.Activity activity) {
        android.content.pm.ApplicationInfo info = activity.getApplicationInfo();
        android.content.pm.ApplicationInfo owner = activity.getApplication().getApplicationInfo();
        String key = "com.xrdroid.fixture.activityOwner";
        String state = info != owner ? "copy" :
                !activity.getDataDir().getPath().equals(owner.dataDir) ? "credential" :
                !activity.createDeviceProtectedStorageContext().getDataDir().getPath()
                        .equals(owner.deviceProtectedDataDir) ? "device" : "shared";
        if (!"shared".equals(state) || System.getProperty(key) == null)
            System.setProperty(key, state + "/" + activity.getClass().getSimpleName());
        try {
            Class<?> launch = hostLoader.loadClass("com.xrdroid.venture.XrActivityLaunch");
            java.lang.reflect.Method lookup = launch.getDeclaredMethod("slotForToken", android.os.IBinder.class);
            lookup.setAccessible(true);
            java.lang.reflect.Field token = android.app.Activity.class.getDeclaredField("mToken");
            token.setAccessible(true);
            android.os.IBinder current = (android.os.IBinder) token.get(activity);
            if (previousToken != null && (Integer) lookup.invoke(null, previousToken) != 0)
                throw new AssertionError("retired token still resolves");
            previousToken = current;
            int slot = (Integer) lookup.invoke(null, current);
            android.util.Log.i("XrServiceProbe", "token slot " + activity.getIntent().getAction() + "=" + slot);
            if (slot != 2) System.setProperty(KEY, "freed-token-slot-not-reused-" + slot);
        } catch (ReflectiveOperationException failure) {
            throw new AssertionError(failure);
        }
    }

    public static final class Instant extends android.app.Activity {
        @Override protected void onCreate(android.os.Bundle state) {
            super.onCreate(state);
            checkTokenSlot(this);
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
            if ("cover".equals(getIntent().getAction())) {
                setResult(RESULT_OK, new Intent("restored"));
            }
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
        private boolean sent, received;

        @Override protected void onNewIntent(Intent intent) {
            super.onNewIntent(intent);
            boolean frameworkItem = false;
            for (StackTraceElement frame : Thread.currentThread().getStackTrace())
                frameworkItem |= "android.app.servertransaction.NewIntentItem".equals(frame.getClassName())
                        && "execute".equals(frame.getMethodName());
            if (!frameworkItem || registeredActivity(this) != this
                    || !sent || received || !"reuse".equals(intent.getAction())
                    || !Detail.class.getName().equals(intent.getComponent().getClassName())
                    || intent.getIntExtra("sequence", 0) != 73 || intent.hasExtra("TARGET_APK")
                    || (intent.getFlags() & Intent.FLAG_ACTIVITY_SINGLE_TOP) == 0
                    || getIntent().getAction() != null) {
                System.setProperty(KEY, "invalid-new-intent");
                return;
            }
            received = true;
            getWindow().getDecorView().post(() -> System.setProperty(CROSS, "detail"));
        }

        @Override protected void onResume() {
            super.onResume();
            if ("reuse".equals(getIntent().getAction())) {
                System.setProperty(KEY, "duplicate-detail");
                return;
            }
            if (sent) return;
            sent = true;
            checkTokenSlot(this);
            android.util.Log.i("XrServiceProbe", "Detail task=" + getTaskId()
                    + " root=" + isTaskRoot() + " caller=" + getCallingActivity());
            if (isTaskRoot() || getCallingActivity() == null || getIntent().getAction() != null)
                System.setProperty(KEY, "missing-system-caller");
            setResult(RESULT_OK, new Intent("detail"));
            getWindow().getDecorView().post(() -> startActivity(new Intent("reuse")
                    .setClassName("com.xrdroid.fixture", Detail.class.getName())
                    .addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP).putExtra("sequence", 73)));
        }

        @Override public boolean dispatchTouchEvent(android.view.MotionEvent event) {
            if (event.getAction() != android.view.MotionEvent.ACTION_DOWN)
                return super.dispatchTouchEvent(event);
            System.setProperty(CROSS, System.getProperty(CROSS) + "/touch");
            return true;
        }

        @Override public boolean dispatchKeyEvent(android.view.KeyEvent event) {
            if (event.getKeyCode() != android.view.KeyEvent.KEYCODE_F1)
                return super.dispatchKeyEvent(event);
            System.setProperty(CROSS, System.getProperty(CROSS) + "/key");
            return true;
        }

        @Override public void onBackPressed() {
            System.setProperty(CROSS, System.getProperty(CROSS) + "/back");
            finish();
        }

        @Override protected void onActivityResult(int request, int code, Intent data) {
            super.onActivityResult(request, code, data);
            System.setProperty(CROSS, "wrong-recipient-" + request);
        }

        @Override protected void onPause() {
            super.onPause();
            if (!received) return;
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
