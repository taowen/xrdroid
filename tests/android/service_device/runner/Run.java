package com.xrdroid.serviceprobe;

import android.app.Instrumentation;
import android.content.*;
import android.content.pm.PackageManager;
import android.os.*;
import java.io.*;
import java.lang.reflect.Method;
import java.util.concurrent.*;

public final class Run extends Instrumentation {
    private static final String PKG = "com.xrdroid.fixture";
    private Context host;
    private Class<?> routes;
    private final BlockingQueue<String> events = new LinkedBlockingQueue<>();
    private final BlockingQueue<ResultReceiver> gates = new LinkedBlockingQueue<>();
    private final ResultReceiver receiver = new ResultReceiver(null) {
        protected void onReceiveResult(int code, Bundle data) {
            if (code == 1) gates.offer(data.getParcelable("resume"));
            else events.offer(data.getString("event"));
        }
    };
    private final StringBuilder trace = new StringBuilder();
    private boolean bindingProbe, leaseSeed, lease, panelReleased, retryRegistration, connectivity;
    private boolean diagnostics, dexHelper, renderer, paths, selection;
    private boolean panelProbe, webProbe, routeProbe, questProbe, immersiveProbe, activityProbe, orderedProbe, fallbackProbe, rollbackProbe, displaced, providerProbe;
    private boolean lateProvider, emptyWorker, panelRollback, constructorRollback;
    @Override public void onCreate(Bundle args) {
        super.onCreate(args);
        bindingProbe = args != null && "binding".equals(args.getString("suite"));
        leaseSeed = args != null && "leaseSeed".equals(args.getString("suite"));
        panelReleased = args != null && "panelReleased".equals(args.getString("suite"));
        lease = args != null && "lease".equals(args.getString("suite"));
        selection = args != null && "selection".equals(args.getString("suite"));
        paths = args != null && "paths".equals(args.getString("suite"));
        renderer = args != null && "renderer".equals(args.getString("suite"));
        diagnostics = args != null && "diagnostics".equals(args.getString("suite"));
        dexHelper = args != null && "dex".equals(args.getString("suite"));
        displaced = args != null && "displaced".equals(args.getString("suite"));
        panelRollback = args != null && "panelrollback".equals(args.getString("suite"));
        constructorRollback = args != null && "constructor".equals(args.getString("suite"));
        rollbackProbe = displaced || panelRollback || constructorRollback
                || (args != null && "rollback".equals(args.getString("suite")));
        providerProbe = args != null && "provider".equals(args.getString("suite"));
        fallbackProbe = providerProbe || rollbackProbe || (args != null && "fallback".equals(args.getString("suite")));
        questProbe = args != null && "quest".equals(args.getString("suite"));
        immersiveProbe = questProbe || (args != null && "immersive".equals(args.getString("suite")));
        routeProbe = args != null && "webroute".equals(args.getString("suite"));
        webProbe = routeProbe || (args != null && "webview".equals(args.getString("suite")));
        panelProbe = args != null && "panel".equals(args.getString("suite"));
        emptyWorker = args != null && "lateempty".equals(args.getString("suite"));
        lateProvider = emptyWorker || (args != null && "lateprovider".equals(args.getString("suite")));
        retryRegistration = args != null && "retryregistration".equals(args.getString("suite"));
        connectivity = args != null && "connectivity".equals(args.getString("suite"));
        activityProbe = connectivity || retryRegistration || lateProvider || panelProbe || webProbe
                || (args != null && "activity".equals(args.getString("suite")));
        lateOrdered = args != null && "lateordered".equals(args.getString("suite"));
        retryService = args != null && "retryservice".equals(args.getString("suite"));
        orderedProbe = retryService || lateOrdered || (args != null && "ordered".equals(args.getString("suite")));
        start();
    }

    private Object call(Class<?> type, String name, Class<?>[] params, Object... args) throws Exception {
        Method m = type.getDeclaredMethod(name, params);
        m.setAccessible(true);
        return m.invoke(null, args);
    }
    private static void require(boolean ok, String msg) {
        if (!ok) throw new AssertionError(msg);
    }
    // Read the wire offsets directly, independently of the native Record.
    private int serviceSlot;
    private void expectReceipt(int worker, int startId) throws Exception {
        File pool = new File(host.getNoBackupFilesDir(), "pool.ipc");
        try (RandomAccessFile f = new RandomAccessFile(pool, "r")) {
            for (int i = 0; i < 10; i++) {
                long row = 0x50L + (10 + i) * 0xdc0L;
                f.seek(row + 12);
                if (Integer.reverseBytes(f.readInt()) != worker) continue;
                f.seek(row + 0xcb4);
                int stored = Integer.reverseBytes(f.readInt());
                require(stored == startId, "slot startId " + stored + " expected " + startId);
                serviceSlot = i + 1;
                trace.append("slot").append(i + 1).append("=").append(stored).append(" ");
                return;
            }
        }
        throw new AssertionError("no slot for fixture process " + worker);
    }
    private int lastStart, lastBindWorker;
    private String expect(String name, String id) throws Exception {
        return expect(name, id, true);
    }
    private String expect(String name, String id, boolean checkSlot) throws Exception {
        String event = events.poll(12, TimeUnit.SECONDS);
        trace.append(event).append(' ');
        require(event != null, "timeout " + name);
        String[] f = event.split("/");
        require(f[0].equals(name) && (id == null || f[1].equals(id)) && f[2].equals("1")
                && f[5].equals("true") && f[6].equals("true") && f[7].equals("true"), "wrong event " + event);
        require(f.length >= 12 && f[11].equals("true"), "incorrect Application or Provider order " + event);
        require(f.length >= 10 && f[9].equals("true"), "CREATE bypassed ActivityThread$H " + event);
        if (name.equals("bind") || name.equals("rebind") || name.equals("unbind") || name.startsWith("release"))
            require(f.length >= 11 && f[10].equals("true"), "binding bypassed ActivityThread$H " + event);
        if (name.equals("bind") || name.equals("rebind"))
            require(f[3].equals("handleBindService"), "missing Framework BIND " + event);
        if (name.equals("unbind") || name.startsWith("release"))
            require(f[3].equals("handleUnbindService"), "missing Framework UNBIND " + event);
        if (name.equals("start") || name.equals("self")) require(f[3].equals("handleServiceArgs") &&
                Integer.parseInt(f[4]) > 0, "not framework ARGS");
        if (name.equals("start") || name.equals("self")) {
            lastStart = Integer.parseInt(f[4]);
            if (checkSlot) expectReceipt(Integer.parseInt(f[8]), lastStart);
        }
        if (name.equals("bind")) lastBindWorker = Integer.parseInt(f[8]);
        if (name.equals("destroy")) require(f[3].equals("handleStopService"), "not framework STOP");
        return f[1];
    }
    private void expectForeground(boolean expected) {
        android.app.ActivityManager am = host.getSystemService(android.app.ActivityManager.class);
        ComponentName stub = new ComponentName(host.getPackageName(),
                "com.sanbuff.stub.StubServiceSvc" + serviceSlot);
        long deadline = SystemClock.elapsedRealtime() + 2500;
        do {
            for (android.app.ActivityManager.RunningServiceInfo r : am.getRunningServices(256)) {
                if (stub.equals(r.service) && r.pid == lastBindWorker && r.started && r.foreground == expected) {
                    trace.append("foreground/").append(expected).append(' ');
                    return;
                }
            }
            SystemClock.sleep(40);
        } while (SystemClock.elapsedRealtime() < deadline);
        throw new AssertionError("expected foreground=" + expected + " for " + stub);
    }
    private void expectStub(boolean started) {
        android.app.ActivityManager am = host.getSystemService(android.app.ActivityManager.class);
        ComponentName stub = new ComponentName(host.getPackageName(),
                "com.sanbuff.stub.StubServiceSvc" + serviceSlot);
        long deadline = SystemClock.elapsedRealtime() + 2500;
        do {
            boolean present = false;
            for (android.app.ActivityManager.RunningServiceInfo r : am.getRunningServices(256)) {
                if (!stub.equals(r.service)) continue;
                present = true;
                if (started && r.started) {
                    trace.append("stub-started ");
                    return;
                }
            }
            if (!started && !present) {
                trace.append("stub-gone ");
                return;
            }
            SystemClock.sleep(40);
        } while (SystemClock.elapsedRealtime() < deadline);
        throw new AssertionError("expected stub " + stub + (started ? " started" : " gone"));
    }
    private void launch(Intent i) throws Exception {
        require(call(routes,"startService",new Class[]{Context.class,Intent.class,boolean.class},
                host,i,false) != null, "start rejected");
    }
    private ResultReceiver endpoint() { return endpoint(receiver); }
    private static ResultReceiver endpoint(ResultReceiver receiver) {
        Parcel p = Parcel.obtain();
        try {
            receiver.writeToParcel(p, 0);
            p.setDataPosition(0);
            return ResultReceiver.CREATOR.createFromParcel(p);
        } finally { p.recycle(); }
    }
    private static final String IMAGE_ID =
            "44136fa355b3678a1146ad16f7e8649e94fb4fc21fe77e8310c060f61caaff8a"; // SHA256({})

    private static boolean canLock(File file, String mode) throws Exception {
        java.lang.Process probe = new ProcessBuilder("/system/bin/toybox", "flock", "-n", mode, "0")
                .redirectInput(file).start();
        require(probe.waitFor(3, TimeUnit.SECONDS), "lock probe timeout");
        return probe.exitValue() == 0;
    }

    private String publishFixture() throws Exception {
        require("com.xrdroid.fixturehost".equals(host.getPackageName()),
                "refusing to change a real library selection");
        // Ask Android to create this fresh UID's scoped external directory
        // before native guest layout initialization in the child process.
        File external = host.getExternalFilesDir(null);
        require(external != null && external.isDirectory(), "no fixture external directory");
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Class<?> s = String.class, list = String[].class;
        Object selected = call(runtime, "select", new Class[]{s,s,s,s,s,s,s,boolean.class,
                int.class,s,list,list,list,s,s,s}, host.getFilesDir().getPath(), PKG,
                activityProbe ? PKG+".Entry$Inbox" : PKG+".Entry",
                activityProbe ? PKG+".Entry$Inbox" : PKG+".Entry", PKG+".Bootstrap", Intent.CATEGORY_LAUNCHER,
                IMAGE_ID, true, 0, PKG, new String[0], new String[]{PKG+":worker"},
                new String[0], "", "default", activityProbe || panelRollback ? "com.sanbuff.stub.StubActivityAct1" : "");
        java.lang.reflect.Field field = selected.getClass().getDeclaredField("id");
        field.setAccessible(true);
        String id = (String) field.get(selected);
        require(id != null && !id.isEmpty(), "empty published fixture session");
        trace.append("fixture-session ");
        return id;
    }
    private Thread receiverWorker() {
        Thread found = null;
        for (Thread thread : Thread.getAllStackTraces().keySet()) {
            if (!"XRReceiver".equals(thread.getName()) || !thread.isAlive()) continue;
            require(found == null && thread != Thread.currentThread(), "receiver worker duplicated");
            found = thread;
        }
        require(found != null, "no attached receiver worker");
        return found;
    }

    private void checkReceiverClaim() throws Exception {
        ClassLoader loader = host.getClassLoader();
        Class<?> base = loader.loadClass("com.sanbuff.stub.StubReceiverBase");
        Method claim = loader.loadClass("com.xrdroid.venture.XrStubRuntime")
                .getMethod("claimReceiver", BroadcastReceiver.class);
        java.lang.reflect.Field stub = base.getField("sLastStub");
        java.lang.reflect.Field pending = base.getField("sLastIntent");
        Object owner = base.getConstructor().newInstance();
        Object other = base.getConstructor().newInstance();
        Intent intent = new Intent(PKG + ".CLAIM");
        synchronized (base) {
            require(stub.get(null) == null && pending.get(null) == null, "dirty receiver fields");
            try {
                stub.set(null, owner);
                pending.set(null, intent);
                require(claim.invoke(null, other) == null && stub.get(null) == owner
                        && pending.get(null) == intent, "wrong receiver consumed pending fields");
                intent.putExtra("sequence", 1);
                Intent first = (Intent) claim.invoke(null, owner);
                require(first != null && first != intent && first.filterEquals(intent)
                        && stub.get(null) == null && pending.get(null) == null,
                        "receiver claim did not snapshot the published Intent");
                intent.putExtra("sequence", 2);
                first.putExtra("private", true);
                require(first.getIntExtra("sequence", 0) == 1 && !intent.hasExtra("private"),
                        "receiver claim shared mutable extras");
                require(claim.invoke(null, owner) == null, "receiver claim replayed");
                stub.set(null, other);
                require(claim.invoke(null, other) == null && stub.get(null) == other,
                        "empty receiver consumed owner");
                ((BroadcastReceiver) owner).onReceive(host, null);
                require(stub.get(null) == other && pending.get(null) == null,
                        "null callback replaced partial publication");
                pending.set(null, intent);
                Intent late = (Intent) claim.invoke(null, other);
                require(late != null && late != intent && late.getIntExtra("sequence", 0) == 2
                        && stub.get(null) == null && pending.get(null) == null, "late Intent was lost");
                Thread worker = receiverWorker();
                for (int i = 3; i < 67; i++) {
                    Object next = (i & 1) == 0 ? owner : other;
                    stub.set(null, next);
                    pending.set(null, intent.putExtra("sequence", i));
                    Intent copy = (Intent) claim.invoke(null, next);
                    require(copy != null && copy != intent && copy.getIntExtra("sequence", 0) == i
                            && stub.get(null) == null && pending.get(null) == null,
                            "stale receiver snapshot " + i);
                }
                require(receiverWorker() == worker, "receiver worker replaced during claims");
            } finally {
                pending.set(null, null);
                stub.set(null, null);
            }
        }
        trace.append("receiver-claim receiver-snapshots-64 worker-reused ");
    }

    private String reservePartialRegistration() throws Exception {
        String process = PKG + ":worker";
        String[][] rows = ((String[][]) call(routes, "processReceivers",
                new Class[]{Context.class, String.class}, host, process)).clone();
        rows[0] = rows[0].clone();
        // One of the first sixteen actions is only present on the live
        // dedicated worker. Keep MAIL and CHAIN on both registrations.
        String action = rows[0][6];
        require(action.startsWith(PKG + ".SLOT"), "missing partial action " + action);
        // Swap with the eighteenth action instead of removing an entry.
        // The independent sixteenth/seventeenth boundary must stay fixed.
        rows[0][6] = rows[0][19];
        rows[0][19] = action;
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Class<?> s = String.class;
        String session = (String) call(routes, "sessionId", new Class[]{});
        int slot = (Integer) call(runtime, "serviceSlot",
                new Class[]{s,s,s,s,s,s,int.class,boolean.class,String[][].class},
                host.getNoBackupFilesDir().getPath(), session, PKG, "default", process, PKG+".Probe",
                10, true, rows);
        require(slot > 0, "cannot reserve partial service worker");
        return action;
    }
    private void registeredOnlyLookup(String action) throws Exception {
        Intent request = new Intent(action).setPackage(host.getPackageName())
                .addFlags(Intent.FLAG_RECEIVER_FOREGROUND | Intent.FLAG_RECEIVER_REGISTERED_ONLY)
                .putExtra("lookup", true);
        host.sendOrderedBroadcast(request, null, new BroadcastReceiver() {
            @Override public void onReceive(Context owner, Intent received) {
                events.offer("partial/" + getResultCode());
            }
        }, new Handler(Looper.getMainLooper()), 41, null, null);
        String result = events.poll(7, TimeUnit.SECONDS);
        require("partial/61".equals(result), "registered action lost " + action + " " + result);
        trace.append("partial/61 ");
    }
    private boolean lateOrdered, retryService;
    private File retryMarker() {
        return new File(host.getNoBackupFilesDir(), "retry-registration");
    }
    private int receiverPid() {
        String name = host.getPackageName() + ":rcvstub1";
        for (android.app.ActivityManager.RunningAppProcessInfo process :
                host.getSystemService(android.app.ActivityManager.class).getRunningAppProcesses())
            if (name.equals(process.processName)) return process.pid;
        return 0;
    }

    private int startUnassignedReceiver() throws Exception {
        Intent empty = new Intent(PKG + ".UNASSIGNED").setClassName(host.getPackageName(),
                "com.sanbuff.stub.StubReceiverRcv1").addFlags(Intent.FLAG_RECEIVER_FOREGROUND);
        host.sendOrderedBroadcast(empty, null, new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent intent) {
                events.offer("unassigned/" + getResultCode());
            }
        }, new Handler(Looper.getMainLooper()), 47, null, null);
        require("unassigned/47".equals(events.poll(7, TimeUnit.SECONDS)), "unassigned receiver result");
        int pid = receiverPid();
        require(pid > 0, "missing unassigned receiver");
        trace.append("early-receiver/").append(pid).append(' ');
        return pid;
    }

    private void orderedWorker() throws Exception {
        checkReceiverClaim();
        int earlyPid = lateOrdered ? startUnassignedReceiver() : 0;
        trace.append("dedicated-receiver ");
        orderedMail(true, false, true);
        if (lateOrdered) require(earlyPid == receiverPid(), "early receiver replaced");
        registeredMail(false);
        orderedMail(false, false, false);
        orderedMail(true, false, false);
        failedMail(false);
        relayMail(false);
        trace.append("ordered-worker ");
        // In a fresh fixture the first reservation will use slot 1. Start
        // that process before any service reservation is visible to NC1.
        Client early = new Client();
        Intent empty = new Intent().setClassName(host.getPackageName(),
                "com.sanbuff.stub.StubServiceSvc1").setIdentifier("unassigned");
        if (lateOrdered) require(host.bindService(empty, early, Context.BIND_AUTO_CREATE), "early bind");
        String dedicatedAction;
        int coldWorker;
        try {
            if (lateOrdered) require(early.ready.await(6, TimeUnit.SECONDS) && early.binder == null,
                    "unassigned worker published a binder");
            dedicatedAction = reservePartialRegistration();
            registeredOnlyLookup(dedicatedAction);
            coldWorker = rejectedPublication(true);
            if (lateOrdered) {
                boolean same = false;
                for (android.app.ActivityManager.RunningServiceInfo r :
                        host.getSystemService(android.app.ActivityManager.class).getRunningServices(256))
                    if (empty.getComponent().equals(r.service) && r.pid == coldWorker) same = true;
                require(same, "early worker replaced");
                trace.append("late-claim ");
            }
        } finally {
            if (lateOrdered) host.unbindService(early);
        }
        if (retryService) require(retryMarker().createNewFile(), "service retry marker");
        Intent keepRunning = new Intent(PKG + ".KEEP_RUNNING").setClassName(PKG, PKG + ".Probe")
                .putExtra("receiver", endpoint());
        Client client = new Client();
        client.bind(new Intent("com.xrdroid.fixture.BROADCAST").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver", endpoint()));
        String id;
        try {
            id = expect("bind", null);
            require(lastBindWorker == coldWorker, "rejected worker replaced before valid bind");
            if (retryService) {
                require(!retryMarker().exists(), "service did not restore pool");
                trace.append("retry-service/").append(coldWorker).append(' ');
            }
            trace.append("service-receiver ");
            checkReceiverDestinations(coldWorker);
            registeredMail(true);
            registeredOnlyLookup(dedicatedAction);
            orderedMail(true, true, true);
            orderedMail(false, true, false);
            orderedMail(true, true, false);
            failedMail(true);
            relayMail(true);
            launch(keepRunning);
            expect("start", id);
        } finally {
            client.release();
        }
        expect("unbind", id);
        expectStub(true);
        checkStartedMail(coldWorker);
        require(Boolean.TRUE.equals(call(routes, "stopService", new Class[]{Context.class,Intent.class},
                host, keepRunning)), "stop rejected");
        expect("destroy", id);
        expectStub(false);
    }

    private void checkReceiverDestinations(int worker) throws Exception {
        // Lose the process query after the first lookup. A single broadcast
        // must not split its two :worker receivers across Applications.
        class ChangingContext extends ContextWrapper {
            int queries;
            ChangingContext() { super(host); }
            @Override public Object getSystemService(String name) {
                if (ACTIVITY_SERVICE.equals(name) && ++queries > 1) return null;
                return super.getSystemService(name);
            }
        }
        for (boolean ordered : new boolean[]{true, false}) {
            ChangingContext context = new ChangingContext();
            for (int send = 1; send <= 2; send++) {
                java.util.List<?> targets = (java.util.List<?>) call(routes, "broadcastTargets",
                        new Class[]{Context.class, Intent.class, boolean.class}, context,
                        new Intent(PKG + ".CHAIN").setPackage(PKG), ordered);
                require(context.queries == send && targets.size() == (ordered ? 1 : 2),
                        "split receiver route queries=" + context.queries + " targets=" + targets.size());
                Intent first = (Intent) targets.get(0);
                long key = first.getLongExtra("XR_RECEIVER_WORKER", 0);
                require(send == 1 ? (key >>> 32) == worker : key == 0, "stale broadcast destination");
                require((PKG + ".Probe$FirstMail").equals(first.getStringExtra("TARGET_RECEIVER_CLASS")),
                        "receiver priority lost");
                if (ordered) {
                    require(java.util.Arrays.equals(first.getStringArrayExtra("XR_ORDERED_RECEIVERS"),
                            new String[]{PKG + ".Probe$Mail"}), "wrong ordered tail");
                } else {
                    Intent last = (Intent) targets.get(1);
                    require(first.getComponent().equals(last.getComponent())
                            && key == last.getLongExtra("XR_RECEIVER_WORKER", 0)
                            && (PKG + ".Probe$Mail").equals(last.getStringExtra("TARGET_RECEIVER_CLASS")),
                            "unordered receiver mismatch");
                }
            }
        }
        trace.append("one-route-per-process ");
    }

    private void checkStartedMail(int worker) throws Exception {
        android.app.ActivityManager manager = host.getSystemService(android.app.ActivityManager.class);
        long until = SystemClock.elapsedRealtime() + 3000;
        int importance;
        do {
            importance = -1;
            for (android.app.ActivityManager.RunningAppProcessInfo info : manager.getRunningAppProcesses())
                if (info.pid == worker) importance = info.importance;
            if (importance == android.app.ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE) break;
            SystemClock.sleep(50);
        } while (SystemClock.elapsedRealtime() < until);
        trace.append("started-mail/").append(importance).append(' ');
        require(importance == android.app.ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE,
                "started worker did not reach service importance");
        orderedMail(false, true, false);
    }
    private void relayMail(boolean service) throws Exception {
        Context guest = (Context) host.getClassLoader().loadClass("com.xrdroid.venture.XrStubContext")
                .getConstructor(Context.class).newInstance(host);
        guest.sendBroadcast(new Intent(PKG + ".RELAY").setClassName(PKG, PKG + ".Probe$Mail")
                .addFlags(Intent.FLAG_RECEIVER_FOREGROUND).putExtra("observer", endpoint()));
        String sent = events.poll(6, TimeUnit.SECONDS);
        require(("send/" + service + "/true").equals(sent), "relay source " + sent);
        String reply = events.poll(6, TimeUnit.SECONDS);
        require(("receive/" + service + "/true/true").equals(reply), "worker relay " + reply);
        require(events.poll(200, TimeUnit.MILLISECONDS) == null, "duplicate worker relay");
        trace.append("relay-").append(service ? "service " : "dedicated ");
        guest.sendBroadcast(new Intent(PKG + ".ORDERED_RELAY").setClassName(PKG, PKG + ".Probe$Mail")
                .addFlags(Intent.FLAG_RECEIVER_FOREGROUND).putExtra("observer", endpoint())
                .putExtra("fanout", true));
        java.util.List<String> fanout = java.util.Arrays.asList(events.poll(6, TimeUnit.SECONDS),
                events.poll(6, TimeUnit.SECONDS));
        require(fanout.contains("fanout/" + PKG + ".Probe$Mail/true")
                && fanout.contains("fanout/" + PKG + ".Probe$FirstMail/true"), "worker fanout " + fanout);
        require(events.poll(200, TimeUnit.MILLISECONDS) == null, "duplicate worker fanout");
        trace.append("worker-fanout ");
        Intent direct = new Intent(PKG + ".CROSS").setPackage(PKG)
                .addFlags(Intent.FLAG_RECEIVER_FOREGROUND).putExtra("fromContext", true);
        Bundle nested = new Bundle();
        nested.putInt("sequence", 1);
        direct.putExtra("nested", nested);
        CompletableFuture<Boolean> halted = new CompletableFuture<>();
        guest.sendOrderedBroadcast(direct, null, new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent received) {
                halted.complete(getResultCode() == 47 && "context".equals(getResultData())
                        && received.getBundleExtra("nested").getInt("sequence") == 1
                        && getResultExtras(false) == null && direct.filterEquals(received)
                        && !received.hasExtra("XR_ORDERED_ABORT"));
            }
        }, null, 41, "initial", null);
        nested.putInt("sequence", 2);
        require(halted.get(7, TimeUnit.SECONDS), "context abort lost");
        trace.append("context-abort ");
        for (String mode : new String[]{"explicit", "missing", "staleOwner", "throwManager",
                "nullManager", "foreignInfo", "bothMissing", "chain", "noAbort", "abort", "unmatched", "registered",
                "crossPass", "crossNoAbort", "crossAbort", "crossNull", "crossEmpty"}) {
            boolean missing = mode.equals("missing") || mode.equals("unmatched") || mode.equals("registered");
            guest.sendBroadcast(new Intent(PKG + ".ORDERED_RELAY").setClassName(PKG, PKG + ".Probe$Mail")
                    .addFlags(Intent.FLAG_RECEIVER_FOREGROUND).putExtra("observer", endpoint())
                    .putExtra("mode", mode));
            String result = events.poll(7, TimeUnit.SECONDS);
            boolean stop = mode.equals("crossAbort") || mode.equals("abort") || mode.equals("staleOwner") || mode.equals("bothMissing");
            String expected = mode.equals("crossNull") ? "43/null/9" : mode.equals("crossEmpty") ? "43//9"
                    : missing ? "41/initial/7" : stop ? "43/first/9" : "42/delivered/8";
            require(("ordered-relay/" + service + "/" + expected + "/true/true/true").equals(result),
                    "ordered worker relay " + mode + " " + result);
            require(events.poll(200, TimeUnit.MILLISECONDS) == null, "duplicate ordered relay");
            trace.append(mode).append('/').append(result).append(' ');
        }
        BroadcastReceiver unrelated = new BroadcastReceiver() {
            @Override public void onReceive(Context owner, Intent received) {
                events.offer("leaked-to-host");
            }
        };
        IntentFilter filter = new IntentFilter(PKG + ".DYNAMIC");
        filter.addCategory("fixture");
        if (Build.VERSION.SDK_INT >= 33)
            host.registerReceiver(unrelated, filter, Context.RECEIVER_NOT_EXPORTED);
        else host.registerReceiver(unrelated, filter);
        try {
            guest.sendBroadcast(new Intent(PKG + ".DYNAMIC_PROBE").setClassName(PKG, PKG + ".Probe$Mail")
                    .addFlags(Intent.FLAG_RECEIVER_FOREGROUND).putExtra("observer", endpoint()));
            String dynamic = events.poll(7, TimeUnit.SECONDS);
            require(("dynamic/" + service + "/52/52/41/52/52/53/41").equals(dynamic), "dynamic receiver " + dynamic);
            trace.append(dynamic).append(' ');
            require(events.poll(200, TimeUnit.MILLISECONDS) == null, "unexpected dynamic delivery");
        } finally {
            host.unregisterReceiver(unrelated);
        }
    }

    // Direct system send. No manifest component, guest wrapper or XR extras.
    private void registeredMail(boolean service) throws Exception {
        Intent request = new Intent(PKG + ".MAIL").setPackage(host.getPackageName())
                .addFlags(Intent.FLAG_RECEIVER_FOREGROUND | Intent.FLAG_RECEIVER_REGISTERED_ONLY)
                .putExtra("registered", true).putExtra("observer", endpoint());
        host.sendOrderedBroadcast(request, null, new BroadcastReceiver() {
            @Override public void onReceive(Context owner, Intent received) {
                events.offer("system-result/" + getResultCode());
            }
        }, new Handler(Looper.getMainLooper()), 41, null, null);
        String first = events.poll(7, TimeUnit.SECONDS);
        require(!"system-result/41".equals(first), "no NC1 registration " + service);
        String second = events.poll(7, TimeUnit.SECONDS);
        java.util.List<String> pair = java.util.Arrays.asList(first, second);
        require(pair.contains("system-mail/" + service + "/true") && pair.contains("system-result/53"),
                "registered delivery " + pair);
        require(events.poll(250, TimeUnit.MILLISECONDS) == null, "duplicate system mail");
        // The NC1 filter contains the action, but the full guest manifest
        // also requires a data scheme. No receiver may consume this send.
        host.sendOrderedBroadcast(new Intent(request).setAction(PKG + ".DATA_ONLY"), null,
                new BroadcastReceiver() {
                    @Override public void onReceive(Context owner, Intent received) {
                        events.offer("data-miss/" + getResultCode());
                    }
                }, new Handler(Looper.getMainLooper()), 42, null, null);
        require("data-miss/42".equals(events.poll(7, TimeUnit.SECONDS)), "receiver data mismatch");
        request.removeExtra("registered");
        host.sendBroadcast(new Intent(request).setAction(PKG + ".CHAIN")
                .putExtra("fanout", true).putExtra("systemFanout", true)
                .putExtra("requireService", service));
        java.util.List<String> fanout = java.util.Arrays.asList(events.poll(7, TimeUnit.SECONDS),
                events.poll(7, TimeUnit.SECONDS));
        require(fanout.contains("fanout/" + PKG + ".Probe$Mail/true")
                && fanout.contains("fanout/" + PKG + ".Probe$FirstMail/true"), "NC1 fanout " + fanout);
        require(events.poll(250, TimeUnit.MILLISECONDS) == null, "duplicate NC1 fanout");
        trace.append("nc1-").append(service ? "service " : "dedicated ").append("data-miss fanout ");

    }

    private void failedMail(boolean worker) throws Exception {
        for (String failure : new String[]{"sync", "finished", "abandoned"}) {
            trace.append("throw-").append(failure).append(' ');
            orderedMail(false, worker, false, failure);
        }
        // The same process must accept another delivery after the failure.
        orderedMail(true, worker, false);
    }
    private void orderedMail(boolean async, boolean serviceWorker, boolean actionOnly) throws Exception {
        orderedMail(async, serviceWorker, actionOnly, null);
    }
    private void orderedMail(boolean async, boolean serviceWorker, boolean actionOnly,
                             String failure) throws Exception {
        Context guest = (Context) host.getClassLoader().loadClass("com.xrdroid.venture.XrStubContext")
                .getConstructor(Context.class).newInstance(host);
        Intent request = new Intent("com.xrdroid.fixture.MAIL").addFlags(Intent.FLAG_RECEIVER_FOREGROUND)
                .setClassName(PKG, PKG+".Probe$Mail").putExtra("async", async)
                .putExtra("observer", endpoint());
        if (failure != null) request.putExtra("failure", failure);
        if (async) request.setComponent(null).setPackage(PKG);
        Bundle seed = new Bundle();
        seed.putInt("seed", 7);
        request.putExtra("requireService",serviceWorker);
        Intent sent;
        if (actionOnly) {
            java.util.List<?> targets = (java.util.List<?>) call(routes, "broadcastTargets",
                    new Class[]{Context.class, Intent.class, boolean.class}, host, request, true);
            require(targets.size() == 1, "unexpected receiver match count");
            sent = (Intent) targets.get(0);
            sent.removeExtra("TARGET_RECEIVER_CLASS");
            sent.removeExtra("VDSK_ORIG_INTENT");
            sent.putExtras(request);
            trace.append("action-only ");
        } else {
            sent = request;
        }
        Intent expected = new Intent(sent);
        BroadcastReceiver result = new BroadcastReceiver() {
            public void onReceive(Context context, Intent intent) {
                Bundle extras = getResultExtras(false);
                events.offer("final/" + getResultCode() + "/" + getResultData() + "/"
                        + (extras == null ? -1 : extras.getInt("reply")) + "/"
                        + expected.filterEquals(intent) + "/" + (Looper.myLooper() == Looper.getMainLooper()));
            }
        };
        (actionOnly ? host : guest).sendOrderedBroadcast(sent, null, result,
                new Handler(Looper.getMainLooper()),32,"initial",seed);
        String event = events.poll(10, TimeUnit.SECONDS);
        trace.append(event).append(' ');
        if (event != null && event.startsWith("final/32/")) {
            android.util.Log.w("XrServiceProbe","early result, waiting for late receiver");
            trace.append("late=").append(events.poll(8,TimeUnit.SECONDS));
        }
        // The observer uses a one-way Binder call. AMS completion can reach
        // the main looper before the independent observer Binder is serviced.
        String second = events.poll(failure == null ? 10 : 3, TimeUnit.SECONDS);
        trace.append(second).append(' ');
        boolean finalFirst = event != null && event.startsWith("final/");
        String mail = finalFirst ? second : event;
        String reply = finalFirst ? event : second;
        require(("mail/true/true/" + async + "/true/" + PKG + ":worker/" + PKG + ":worker").equals(mail),
                "incorrect receiver state or process " + mail);
        String expectedReply = failure != null ? "final/36/" + failure + "/8/true/true"
                : async ? "final/34/async/8/true/true" : "final/33/sync/8/true/true";
        require(expectedReply.equals(reply),
                "lost ordered result " + reply);
        if (actionOnly) {
            // A miss after a hit must not reuse either receiver or result.
            Intent miss = new Intent(sent).setAction(PKG + ".NO_SUCH_RECEIVER");
            host.sendOrderedBroadcast(miss, null, new BroadcastReceiver() {
                @Override public void onReceive(Context context, Intent intent) {
                    events.offer("miss/" + getResultCode() + "/" + getResultData());
                }
            }, new Handler(Looper.getMainLooper()), 35, "untouched", null);
            String untouched = events.poll(8, TimeUnit.SECONDS);
            require("miss/35/untouched".equals(untouched), "stale receiver " + untouched);
            trace.append(untouched).append(' ');
            String[][] rows = (String[][]) call(routes, "processReceivers",
                    new Class[]{Context.class, String.class}, host, PKG + ":worker");
            // Android can enumerate a filter's actions in ArraySet order.
            // Slots 0 and 1 contain class and permission, then 18 actions.
            require(rows.length == 2 && rows[0].length == 20 && rows[0][0].equals(PKG + ".Probe$Mail")
                    && rows[1][0].equals(PKG + ".Probe$FirstMail"), "unexpected NC1 rows");
            String last = rows[0][17], overflow = rows[0][18];
            require(last.startsWith(PKG + ".SLOT") && overflow.startsWith(PKG + ".SLOT")
                    && !last.equals(overflow), "invalid action boundary");
            trace.append("actions-16-17/").append(last).append('/').append(overflow).append(' ');
            receiverLookup(sent, PKG + ".CHAIN", null, 61);
            receiverLookup(sent, PKG + ".CHAIN", "FirstMail", 62);
            receiverLookup(sent, last, null, 61);
            receiverLookup(sent, overflow, null, 35);
            receiverLookup(sent, overflow, "Mail", 61);
        }
        require(events.poll(200,TimeUnit.MILLISECONDS) == null, "duplicate broadcast callback");
    }
    private void receiverLookup(Intent template, String action, String target, int expected) throws Exception {
        Intent request = new Intent(template).setAction(action).putExtra("lookup", true);
        if (target != null) request.putExtra("TARGET_RECEIVER_CLASS", PKG + ".Probe$" + target);
        String key = action + "/" + target + "/";
        host.sendOrderedBroadcast(request, null, new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent intent) {
                events.offer(key + getResultCode());
            }
        }, new Handler(Looper.getMainLooper()), 35, "untouched", null);
        String reply = events.poll(8, TimeUnit.SECONDS);
        require((key + expected).equals(reply), "receiver lookup " + reply + " expected " + key + expected);
        trace.append(reply).append(' ');
    }

    // Reject a cold publication before preparing any target application.
    // The next valid request must still be able to bootstrap this worker.
    private int rejectedPublication(boolean checkReceivers) throws Exception {
        String target = PKG + ".Probe";
        Intent source = new Intent(PKG + ".MISSING_SESSION").setClassName(PKG, target)
                .putExtra("receiver", endpoint());
        require(target.equals(call(routes, "resolveServiceClass",
                new Class[]{Context.class, Intent.class}, host, source)), "missing fixture service");
        String stub = (String) call(routes, "serviceStub",
                new Class[]{Context.class, String.class}, host, target);
        require(stub != null, "cold slot unavailable");
        Class<?> s = String.class;
        Intent bad = (Intent) call(routes, "buildStubIntent", new Class[]{s, Intent.class, s, s, s},
                stub, source, "TARGET_SERVICE_CLASS", target, PKG + ":worker");
        bad.setIdentifier("missing-session");
        bad.removeExtra("TARGET_SESSION");
        int worker = 0;
        Client cold = new Client();
        require(host.bindService(bad, cold, Context.BIND_AUTO_CREATE), "cold stub rejected");
        try {
            require(cold.ready.await(6, TimeUnit.SECONDS) && cold.binder == null,
                    "missing session received a target or no null publication");
            require(events.poll(150, TimeUnit.MILLISECONDS) == null, "invalid request entered guest");
            android.app.ActivityManager am = host.getSystemService(android.app.ActivityManager.class);
            for (android.app.ActivityManager.RunningServiceInfo r : am.getRunningServices(256))
                if (bad.getComponent().equals(r.service)) worker = r.pid;
            require(worker > 0, "missing cold worker");
            trace.append("cold-null/").append(worker).append(' ');
            if (checkReceivers) {
                registeredMail(false);
                orderedMail(true, false, false);
                trace.append("cold-receiver-fallback ");
            }
        } finally {
            host.unbindService(cold);
        }
        return worker;
    }
    private String coldPublication() throws Exception {
        int worker = rejectedPublication(false);
        String id = scenario(true);
        require(lastBindWorker == worker, "valid publication did not reuse rejected worker");
        return id;
    }
    private String scenario(boolean bindFirst) throws Exception {
        trace.append(bindFirst ? "bind-first " : "start-first ");
        Intent i = new Intent("com.xrdroid.fixture.ACTION").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint());
        CountDownLatch connected = new CountDownLatch(1);
        ServiceConnection client = new ServiceConnection() {
            public void onServiceConnected(ComponentName n, IBinder b) {
                if (b != null && b.isBinderAlive()) connected.countDown();
            }
            public void onServiceDisconnected(ComponentName n) {}
        };
        String id = null;
        if (!bindFirst) { launch(i); id = expect("start", null); }
        Bundle nested = new Bundle();
        nested.putInt("seed", 91);
        nested.putBinder("peer", new Binder());
        i.putExtra("snapshot", nested);
        require(Boolean.TRUE.equals(call(routes,"bindService",
                new Class[]{Context.class, Intent.class,ServiceConnection.class,int.class,Executor.class},
                host,i,client,Context.BIND_AUTO_CREATE,null)), "bind rejected");
        nested.putInt("seed", 92);
        nested.remove("peer");
        try {
            id = expect("bind",id);
            require(connected.await(8,TimeUnit.SECONDS), "no binder");
            android.app.NotificationManager notifications = host.getSystemService(android.app.NotificationManager.class);
            String channel = "com.xrdroid.fixture.foreground." + id;
            notifications.createNotificationChannel(new android.app.NotificationChannel(
                    channel, "Fixture", android.app.NotificationManager.IMPORTANCE_LOW));
            try {
                for (boolean promote : new boolean[]{true, false}) {
                    launch(new Intent(i).putExtra("foreground", promote)
                            .putExtra("probeChannel", channel));
                    expect("start",id);
                    expectForeground(promote);
                }
            } finally {
                notifications.deleteNotificationChannel(channel);
            }
            expectStub(true);
            require(Boolean.TRUE.equals(call(routes,"stopService",new Class[]{Context.class,Intent.class},
                    host,i)), "stop rejected");
            require(events.poll(600,TimeUnit.MILLISECONDS) == null, "destroy while bound");
        } finally {
            Class<?> c = host.getClassLoader().loadClass("com.xrdroid.venture.XrServiceConnection");
            call(c,"release",new Class[]{Context.class,ServiceConnection.class},host,client);
        }
        expect("unbind",id);
        expect("destroy",id);
        expectStub(false);
        return id;
    }
    private final class Client implements ServiceConnection {
        final CountDownLatch ready = new CountDownLatch(1);
        IBinder binder;
        ComponentName connectedName;
        public void onServiceConnected(ComponentName n, IBinder b) {
            connectedName = n;
            binder = b;
            ready.countDown();
        }
        public void onNullBinding(ComponentName n) { ready.countDown(); }
        public void onServiceDisconnected(ComponentName n) {}
        void bind(Intent i) throws Exception {
            request(i);
            awaitBinder();
        }
        void request(Intent i) throws Exception {
            require(Boolean.TRUE.equals(call(routes,"bindService",
                    new Class[]{Context.class,Intent.class,ServiceConnection.class,int.class,Executor.class},
                    host,i,this,Context.BIND_AUTO_CREATE,null)), "second bind rejected");
        }
        void awaitBinder() throws Exception {
            require(ready.await(8,TimeUnit.SECONDS) && binder != null && binder.isBinderAlive(),
                    "client has no live binder");
        }
        void release() throws Exception {
            Class<?> c = host.getClassLoader().loadClass("com.xrdroid.venture.XrServiceConnection");
            require(Boolean.TRUE.equals(call(c,"release",new Class[]{Context.class,ServiceConnection.class},
                    host,this)), "release not found");
        }
    }
    private void cancelDuringBind() throws Exception {
        trace.append("cancel-during-bind ");
        Intent i = new Intent("com.xrdroid.fixture.CANCEL").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver", endpoint()).putExtra("cancelDuringBind", true);
        Client client = new Client();
        client.request(i);
        String id = expect("bind", null);
        ResultReceiver gate = gates.poll(2, TimeUnit.SECONDS);
        require(gate != null, "no release gate");
        try { client.release(); }
        finally { gate.send(0, null); }
        expect("resumed", id);
        expect("unbind", id);
        expect("destroy", id);
        expectStub(false);
        require(!client.ready.await(200,TimeUnit.MILLISECONDS), "late connection after release");
    }
    private void overlappingClients() throws Exception {
        trace.append("overlapping-clients ");
        Intent i = new Intent("com.xrdroid.fixture.OVERLAP").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver", endpoint());
        Client a = new Client(), cancelled = new Client(), b = new Client();
        a.request(i);
        cancelled.request(i);
        b.request(i);
        cancelled.release();
        String id = expect("bind", null);
        a.awaitBinder();
        b.awaitBinder();
        require(a.binder == b.binder, "overlapping clients received different binders");
        a.release();
        require(events.poll(250, TimeUnit.MILLISECONDS) == null, "survivor lost binding");
        b.release();
        expect("unbind", id);
        expect("destroy", id);
        expectStub(false);
    }
    private void twoClients() throws Exception {
        trace.append("two-clients ");
        Intent i = new Intent("com.xrdroid.fixture.TWO").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver", endpoint());
        Client a = new Client(), b = new Client();
        a.bind(i);
        String id = expect("bind",null);
        b.bind(i);
        require(a.binder == b.binder,"different binder for same filter");
        a.release();
        require(events.poll(400, TimeUnit.MILLISECONDS) == null,"premature unbind");
        b.release();
        expect("unbind",id);
        expect("destroy",id);
    }
    private void nullBinding() throws Exception {
        trace.append("null-binding ");
        Intent i = new Intent("com.xrdroid.fixture.NULL").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint()).putExtra("nullBinding",true);
        BlockingQueue<String> replies = new LinkedBlockingQueue<>();
        ServiceConnection client = new ServiceConnection() {
            public void onServiceConnected(ComponentName n, IBinder b) { replies.offer("binder"); }
            public void onServiceDisconnected(ComponentName n) { replies.offer("disconnected"); }
            public void onNullBinding(ComponentName n) {
                replies.offer(i.getComponent().equals(n) ? "null" : "wrong component");
            }
        };
        require(Boolean.TRUE.equals(call(routes,"bindService",
                new Class[]{Context.class,Intent.class,ServiceConnection.class,int.class,Executor.class},
                host,i,client,Context.BIND_AUTO_CREATE,null)), "null bind rejected");
        String id;
        try {
            id = expect("bind",null);
            String reply = replies.poll(8,TimeUnit.SECONDS);
            require("null".equals(reply), "expected null binding, got " + reply);
        } finally {
            Class<?> c = host.getClassLoader().loadClass("com.xrdroid.venture.XrServiceConnection");
            call(c,"release",new Class[]{Context.class,ServiceConnection.class},host,client);
        }
        expect("unbind",id);
        expect("destroy",id);
        expectStub(false);
    }
    private void rebindFilters() throws Exception {
        trace.append("rebind-filters ");
        Intent a = new Intent("com.xrdroid.fixture.FIRST").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint()).putExtra("round",1);
        Intent b = new Intent(a).setAction("com.xrdroid.fixture.SECOND").putExtra("round",3);
        launch(a);
        String id = expect("start",null);
        Client first = new Client(), other = new Client(), again = new Client();
        first.bind(a);
        expect("bind",id);
        other.bind(b);
        expect("bind",id);
        require(first.binder != other.binder, "different filters shared a binder");
        first.release();
        expect("release1",id);
        again.bind(new Intent(a).putExtra("round",2));
        expect("rebind",id);
        require(again.binder == first.binder,"rebind lost original binder");
        again.release();
        expect("release2",id);
        require(Boolean.TRUE.equals(call(routes,"stopService",new Class[]{Context.class,Intent.class},
                host,a)), "rebind stop rejected");
        require(events.poll(300,TimeUnit.MILLISECONDS) == null,"other filter lost binding");
        other.release();
        expect("release3",id);
        expect("destroy",id);
        expectStub(false);
    }
    private void stopInsideBind(boolean direct) throws Exception {
        trace.append(direct ? "early-direct " : "early-remote ");
        Intent i = new Intent("com.xrdroid.fixture.EARLY_STOP")
                .setClassName(PKG, PKG + (direct ? ".Probe$Direct1" : ".Probe"))
                .putExtra("receiver", endpoint()).putExtra("stopInsideBind", true);
        Client client = new Client();
        client.bind(i);
        try {
            String id = expect("bind", null);
            expect(direct ? "early-stop" : "early-rejected", id);
            if (direct) expect("destroy", id);
            client.release();
            client = null;
            if (!direct) {
                expect("unbind", id);
                expect("destroy", id);
            }
            expectStub(false);
        } finally {
            if (client != null) client.release();
        }
    }
    private void boundOnlyStop(int mode) throws Exception {
        trace.append("bound-only-stop ");
        Intent i = new Intent("com.xrdroid.fixture.BOUND_ONLY").setClassName(PKG, PKG+".Probe")
                .putExtra("receiver",endpoint());
        Client previous = new Client(), next = new Client();
        previous.bind(new Intent(i).putExtra("stopAfterBind",true));
        String old = expect("bind",null);
        ResultReceiver stop = gates.poll(2,TimeUnit.SECONDS);
        require(stop != null,"no bound stop gate");
        stop.send(mode,null);
        expect("bound-stop",old);
        expect("destroy",old);
        next.bind(i);
        String current = expect("bind",null);
        require(!old.equals(current) && previous.binder != next.binder, "old bound instance survived");
        previous.release();
        require(events.poll(250,TimeUnit.MILLISECONDS) == null, "old release affected replacement");
        next.release();
        expect("unbind",current);
        expect("destroy",current);
        expectStub(false);
    }
    private void directCapacity() throws Exception {
        trace.append("direct-capacity ");
        Client[] clients = new Client[9];
        Intent[] intents = new Intent[9];
        String[] ids = new String[9];
        for (int i = 0; i < clients.length; ++i) {
            intents[i] = new Intent("com.xrdroid.fixture.DIRECT"+i)
                    .setClassName(PKG,PKG+".Probe$Direct"+(i+1)).putExtra("receiver",endpoint());
            clients[i] = new Client();
            if (i == 8) intents[i].putExtra("stopAfterBind",true);
            clients[i].bind(intents[i]);
            ids[i] = expect("bind",null);
            for (int j = 0; j < i; ++j)
                require(!ids[i].equals(ids[j]), "direct services shared an instance");
        }
        ResultReceiver ninth = gates.poll(2,TimeUnit.SECONDS);
        require(ninth != null,"missing ninth stop gate");
        ninth.send(1,null);
        expect("bound-rejected",ids[8]);
        clients[0].release();
        expect("unbind",ids[0]);
        expect("destroy",ids[0]);
        Client replacement = new Client();
        replacement.bind(new Intent(intents[0]).putExtra("stopAfterBind",true));
        String id = expect("bind",null);
        require(!id.equals(ids[0]), "direct service survived destroy");
        ResultReceiver stop = gates.poll(2,TimeUnit.SECONDS);
        require(stop != null,"no direct stop gate");
        stop.send(1,null);
        expect("bound-stop",id);
        expect("destroy",id);
        replacement.release();
        Client extra = new Client();
        extra.bind(intents[8]);
        require(extra.binder == clients[8].binder, "ninth binder changed");
        extra.release();
        for (int i = 1; i < clients.length; ++i) {
            clients[i].release();
            expect("unbind",ids[i]);
            expect("destroy",ids[i]);
        }
        expectStub(false);
    }
    private void primaryProcess() throws Exception {
        trace.append("primary-process ");
        Intent i = new Intent("com.xrdroid.fixture.PRIMARY").setClassName(PKG,PKG+".Probe$Primary")
                .putExtra("receiver",endpoint());
        launch(i);
        String id = expect("start",null);
        Client client = new Client();
        client.bind(i);
        expect("bind",id);
        client.release();
        expect("unbind",id);
        require(Boolean.TRUE.equals(call(routes,"stopService",new Class[]{Context.class,Intent.class},
                host,i)), "primary stop rejected");
        expect("destroy",id);
        expectStub(false);
    }
    private void coldSiblingBinding() throws Exception {
        trace.append("cold-sibling ");
        Intent i = new Intent("com.xrdroid.fixture.COLD").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint()).putExtra("sibling",true);
        launch(new Intent(i).putExtra("localBind",true));
        String parent = expect("start",null);
        expect("cold-skipped",parent);
        String sibling = expect("bind",null);
        require(!parent.equals(sibling), "cold sibling reused caller");
        expect("sibling-connected",parent);
        launch(new Intent(i).putExtra("localBind",false));
        expect("start",parent);
        expect("unbind",sibling);
        expect("destroy",sibling);
        expectStub(true);
        require(Boolean.TRUE.equals(call(routes,"stopService",new Class[]{Context.class,Intent.class},
                host,i)), "cold sibling parent stop rejected");
        expect("destroy",parent);
        expectStub(false);
    }
    private void mixedBinding() throws Exception {
        trace.append("mixed-binding ");
        Intent i = new Intent("com.xrdroid.fixture.MIXED").setClassName(PKG, PKG+".Probe")
                .putExtra("receiver",endpoint());
        launch(new Intent(i).putExtra("localBind",true));
        String id = expect("start",null);
        expect("bind",id);
        expect("local-connected",id);
        launch(new Intent(i).putExtra("checkReservation",true)
                .putExtra("expectedCreator", host.getPackageName()));
        expect("start",id);
        expect("reservation-connected",id);
        expect("reservation-checked",id);
        expect("orphan-barrier",id);
        Client remote = new Client();
        remote.bind(i);
        remote.release();
        require(events.poll(250,TimeUnit.MILLISECONDS) == null,"remote release broke local binding");
        launch(new Intent(i).putExtra("localBind",false));
        expect("start",id);
        expect("unbind",id);
        require(Boolean.TRUE.equals(call(routes,"stopService",new Class[]{Context.class,Intent.class},
                host,i)), "mixed stop rejected");
        expect("destroy",id);
        expectStub(false);
    }
    private void stopAfterSibling() throws Exception {
        trace.append("stop-after-sibling ");
        Intent a = new Intent("com.xrdroid.fixture.A").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint()).putExtra("stopAfterSibling",true);
        Intent b = new Intent("com.xrdroid.fixture.B").setClassName(PKG,PKG+".Probe$Sibling")
                .putExtra("receiver",endpoint()).putExtra("self",true);
        launch(a);
        String first = expect("start",null);
        int earlier = lastStart;
        ResultReceiver stop = gates.poll(2,TimeUnit.SECONDS);
        require(stop != null, "missing last-service gate");
        launch(b);
        String second = expect("self",null);
        require(lastStart > earlier && !first.equals(second), "missing sibling start");
        expect("destroy",second);
        expectStub(true);
        stop.send(0,null);
        expect("last-stop",first);
        expect("destroy",first);
        expectStub(false);
    }
    private void stopDuringRestart() throws Exception {
        trace.append("stop-during-restart ");
        Intent i = new Intent("com.xrdroid.fixture.RESTART").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint());
        launch(new Intent(i).putExtra("stopDuringRestart",true));
        String id = expect("start",null);
        int previous = lastStart;
        ResultReceiver gate = gates.poll(2,TimeUnit.SECONDS);
        require(gate != null, "no restart gate");
        try { launch(i); }
        finally { gate.send(0,null); }
        expect("stale-rejected",id);
        expect("start",id);
        require(lastStart > previous, "restart did not advance startId");
        require(events.poll(250,TimeUnit.MILLISECONDS) == null, "old stop retired newer start");
        expectStub(true);
        require(Boolean.TRUE.equals(call(routes,"stopService",new Class[]{Context.class,Intent.class},
                host,i)), "restart stop rejected");
        expect("destroy",id);
        expectStub(false);
    }
    private void stopWhileBound() throws Exception {
        trace.append("stop-while-bound ");
        Intent i = new Intent("com.xrdroid.fixture.BOUND_STOP").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint());
        Client first = new Client(), last = new Client();
        first.bind(i);
        String id = expect("bind",null);
        last.bind(i);
        require(first.binder == last.binder, "bound stop did not share a binder");
        launch(new Intent(i).putExtra("self",true));
        expect("self",id);
        first.release();
        require(events.poll(250,TimeUnit.MILLISECONDS) == null, "stop retired a bound client");
        require(last.binder.isBinderAlive(), "surviving client lost its binder");
        int previous = lastStart;
        launch(new Intent(i).putExtra("self",true));
        expect("self",id);
        require(lastStart > previous, "bound restart did not rearm stopSelfResult");
        last.release();
        expect("unbind",id);
        expect("destroy",id);
        expectStub(false);
    }
    private void earlyStop() throws Exception {
        trace.append("early-stop ");
        Intent i = new Intent("com.xrdroid.fixture.EARLY").setClassName(PKG, PKG+".Probe$EarlyStop")
                .putExtra("receiver", endpoint());
        launch(i);
        expect("destroy", expect("start", null));
        expectStub(false);
    }
    private void selfStop() throws Exception {
        trace.append("self-stop ");
        Intent i = new Intent("com.xrdroid.fixture.SELF").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver", endpoint()).putExtra("self", true);
        launch(i);
        expect("destroy",expect("self",null));
        expectStub(false);
    }
    private void delayedConnection() throws Exception {
        trace.append("delayed-connection ");
        Intent i = new Intent("com.xrdroid.fixture.DELAY").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint());
        Client client = new Client();
        BlockingQueue<Runnable> tasks = new LinkedBlockingQueue<>();
        Executor held = tasks::add;
        require(Boolean.TRUE.equals(call(routes,"bindService",
                new Class[]{Context.class,Intent.class,ServiceConnection.class,int.class,Executor.class},
                host,i,client,Context.BIND_AUTO_CREATE,held)), "delayed bind rejected");
        String id;
        try {
            Runnable connect = tasks.poll(5,TimeUnit.SECONDS);
            require(connect != null, "missing connection task");
            // Android already holds the guest Binder. Delaying the client's
            // executor must not delay Framework BIND or create a second instance.
            id = expect("bind",null);
            launch(i);
            expect("start",id);
            connect.run();
            while (client.ready.getCount() != 0) {
                Runnable task = tasks.poll(4,TimeUnit.SECONDS);
                require(task != null, "no delayed reply");
                task.run();
            }
            require(client.binder != null && client.binder.isBinderAlive(), "dead delayed Binder");
            require(Boolean.TRUE.equals(call(routes,"stopService",new Class[]{Context.class,Intent.class},
                    host,i)), "delayed stop rejected");
        } finally {
            client.release();
        }
        expect("unbind",id);
        expect("destroy",id);
    }
    private void burst() throws Exception {
        trace.append("burst ");
        Intent i = new Intent("com.xrdroid.fixture.BURST").setClassName(PKG,PKG+".Probe")
                .putExtra("receiver",endpoint());
        for (int n=0; n<6; n++) launch(new Intent(i).putExtra("pauseOnce", n==0));
        String id = null;
        int previous = 0;
        for (int n=0; n<6; n++) {
            // The shared record contains the latest host receipt. During a
            // burst this can be newer than the ARGS currently being handled.
            id = expect("start",id,n==5);
            require(lastStart > previous,"out-of-order start");
            previous = lastStart;
        }
        require(Boolean.TRUE.equals(call(routes,"stopService",new Class[]{Context.class,Intent.class},
                host,i)), "burst stop rejected");
        expect("destroy",id);
    }
    private int serviceVersion() throws IOException {
        try (RandomAccessFile pool = new RandomAccessFile(
                new File(host.getNoBackupFilesDir(), "pool.ipc"), "r")) {
            pool.seek(0x50L + (9 + serviceSlot) * 0xdc0L + 4);
            return Integer.reverseBytes(pool.readInt());
        }
    }

    private void siblings() throws Exception {
        trace.append("siblings ");
        Intent a = new Intent("com.xrdroid.fixture.A").setClassName(PKG, PKG+".Probe")
                .putExtra("receiver", endpoint());
        Intent b = new Intent("com.xrdroid.fixture.B").setClassName(PKG, PKG+".Probe$Sibling")
                .putExtra("receiver", endpoint());
        launch(a);
        String first = expect("start", null);
        int slot = serviceSlot;
        int before = serviceVersion(), prior = lastStart;
        launch(a);
        expect("start", first);
        int after = serviceVersion();
        require(lastStart > prior && serviceSlot == slot, "repeat did not advance same service");
        trace.append("receipt-version/").append(before).append('/').append(after).append(' ');
        launch(new Intent(b).putExtra("holdSibling", true));
        String second = expect("start", null);
        require(slot == serviceSlot && !first.equals(second), "missing sibling");
        ResultReceiver gate = gates.poll(2, TimeUnit.SECONDS);
        require(gate != null, "missing sibling gate");
        boolean consumed = false;
        try (RandomAccessFile pool = new RandomAccessFile(
                new File(host.getNoBackupFilesDir(), "pool.ipc"), "r")) {
            long row = 0x50L + (9 + slot) * 0xdc0L;
            pool.seek(row + 0xcb8);
            int previous = pool.readInt();
            require(Boolean.TRUE.equals(call(routes, "stopService", new Class[]{Context.class,Intent.class},
                    host,a)), "target stop rejected");
            long until = SystemClock.elapsedRealtime() + 1000;
            do {
                pool.seek(row + 4);
                int version = Integer.reverseBytes(pool.readInt());
                pool.seek(row + 0xcb8);
                boolean cleared = pool.readInt() != previous && pool.readByte() == 0;
                pool.seek(row + 4);
                consumed = cleared && (version & 1) == 0 && version == Integer.reverseBytes(pool.readInt());
                if (!consumed) SystemClock.sleep(15);
            } while (!consumed && SystemClock.elapsedRealtime() < until);
            trace.append("stop-before-release/").append(consumed).append(' ');
            require(events.isEmpty(), "lifecycle callback bypassed blocked main looper");
        } finally {
            gate.send(0, null);
        }
        expect("destroy",first);
        expectStub(true);
        launch(b);
        expect("start",second);
        launch(a);
        String replacement = expect("start",null);
        require(!replacement.equals(first) && serviceSlot == slot, "replacement mismatch");
        // Stop only the stub belonging to this fixture. Both classes
        // have an accepted START and share this Android registration.
        Intent stub = new Intent().setClassName(host.getPackageName(),
                "com.sanbuff.stub.StubServiceSvc" + slot);
        require(host.stopService(stub), "registration stop rejected");
        String one = expect("destroy",null);
        String two = expect("destroy",null);
        require((one.equals(second) && two.equals(replacement)) ||
                (two.equals(second) && one.equals(replacement)), "wrong retired pair");
        require(consumed, "shared STOP waited on the blocked main looper");
        require((before & 1) == 0 && after == before + 2, "receipt did not publish a new version");
    }
    public static final class UnexpectedNumber {
        boolean invoked;
        public int intValue() { invoked = true; return 1; }
    }
    private boolean retriedPackages;

    @Override public void callApplicationOnCreate(android.app.Application app) {
        if (!rollbackProbe || !"com.sanbuff.virtual.VApp".equals(app.getClass().getName())) {
            super.callApplicationOnCreate(app);
            return;
        }
        // Keep one endpoint under a competing owner for the very first NC1.
        // Remove that owner before retrying, without rerunning Application.onCreate.
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            Object manager = app.getPackageManager();
            java.lang.reflect.Field member = Class.forName("android.app.ApplicationPackageManager")
                    .getDeclaredField("mPM");
            member.setAccessible(true);
            Object original = member.get(manager);
            Object foreign = java.lang.reflect.Proxy.newProxyInstance(member.getType().getClassLoader(),
                    new Class<?>[]{member.getType()}, (proxy, method, args) -> {
                        try { return method.invoke(original, args); }
                        catch (java.lang.reflect.InvocationTargetException e) { throw e.getCause(); }
                    });
            member.set(manager, foreign);
            try {
                super.callApplicationOnCreate(app);
                require(member.get(manager) == foreign
                        && call(at, "getPackageManager", new Class<?>[0]) == original,
                        "initial NC1 ignored competing owner");
            } finally {
                member.set(manager, original);
            }
            call(app.getClass(), "nativeExc",
                    new Class<?>[]{int.class, Object.class, Object.class, Object.class},
                    1, app, null, null);
            retriedPackages = member.get(manager) != original
                    && member.get(manager) == call(at, "getPackageManager", new Class<?>[0]);
        } catch (Exception failure) {
            throw new IllegalStateException("initial NC1 conflict", failure);
        }
    }

    private void checkPackageRecovery(Class<?> at, Object adapter,
                                      java.lang.reflect.Field member) throws Exception {
        Object manager = host.getPackageManager();
        java.lang.reflect.Field global = at.getDeclaredField("sPackageManager");
        global.setAccessible(true);
        Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
        Class<?>[] signature = {int.class, Object.class, Object.class, Object.class};
        android.os.IBinder binder = ((android.os.IInterface) adapter).asBinder();
        Class<?> packages = host.getClassLoader().loadClass("com.xrdroid.venture.XrArchivePackages");
        Method owner = packages.getDeclaredMethod("owner", android.os.IBinder.class);
        owner.setAccessible(true);
        Object state = owner.invoke(null, binder);
        require(state != null, "NC1 missing native package endpoint");
        java.lang.reflect.Field captured = packages.getDeclaredField("system");
        captured.setAccessible(true);
        Object delegate = captured.get(state);
        require(member.getType().isInstance(delegate) && delegate != adapter, "no package delegate");
        FutureTask<Void> probe = new FutureTask<>(() -> {
            try {
                for (int mask : new int[]{0, 1, 2, 3}) {
                    if ((mask & 1) != 0) member.set(manager, delegate);
                    if ((mask & 2) != 0) global.set(null, delegate);
                    call(app, "nativeExc", signature, 1, host, null, null);
                    require(member.get(manager) == adapter && global.get(null) == adapter,
                            "NC1 failed to restore package endpoints mask=" + mask);
                }
                Object foreign = java.lang.reflect.Proxy.newProxyInstance(
                        member.getType().getClassLoader(), new Class<?>[]{member.getType()},
                        (proxy, method, args) -> method.invoke(delegate, args));
                member.set(manager, foreign);
                call(app, "nativeExc", signature, 1, host, null, null);
                require(member.get(manager) == foreign && global.get(null) == adapter,
                        "NC1 overwrote a competing owner");
                return null;
            } finally {
                member.set(manager, adapter);
                global.set(null, adapter);
            }
        });
        runOnMainSync(probe);
        probe.get();
        trace.append("nc1-recovery ");
    }

    private void checkCommonDispatch(Class<?> app, Class<?>[] signature) throws Exception {
        for (int op : new int[]{Integer.MIN_VALUE, -1, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 24, Integer.MAX_VALUE})
            require(call(app, "nativeExc", signature, op, null, null, null) == null,
                    "reserved command accepted " + op);
        for (int op : new int[]{17, 18, 19, 21, 23})
            require(call(app, "nativeExc", signature, op, 42, null, null) == null,
                    "invalid name accepted " + op);
        Object result = call(app, "nativeExc", signature, 21, "fixture.invalid", null, null);
        require(result instanceof String && ((String) result).startsWith("ERR "),
                "missing shared property guard");
        trace.append("common-dispatch ");
    }

    private void checkFallbackDispatch() throws Exception {
        String process = android.app.Application.getProcessName();
        require("com.xrdroid.fixturehost:stub1".equals(process), "wrong fallback process " + process);
        Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
        Class<?>[] signature = {int.class, Object.class, Object.class, Object.class};
        checkCommonDispatch(app, signature);
        // Null Intent cannot create a service. Only the libnative branch boxes 2.
        Object result = call(app, "nativeExc", signature, 22, null, null, 7);
        require(Integer.valueOf(2).equals(result), "base stub selected host dispatcher");
        require(call(app, "nativeExc", signature, 22, null, new Object(), 7) == null,
                "non-Intent service payload accepted");
        UnexpectedNumber number = new UnexpectedNumber();
        for (int code : new int[]{13, 14, 20, 22}) {
            Object value = call(app, "nativeExc", signature, code, number, null, number);
            require(value == null && !number.invoked, "wrong type executed in " + code);
        }
        trace.append("fallback-dispatch ");
    }
    // Use the device's real interface and live caller token. The final
    // delegate returns a controlled status instead of opening a permission UI.
    private void launch(Class<?> adapter, int owner, int code, Runnable during) throws Exception {
        taskStart(adapter, owner, code, during, 0, false);
    }

    private void taskStart(Class<?> adapter, int owner, int code, Runnable during,
                           int status, boolean asUser) throws Exception {
        android.app.Activity caller = (android.app.Activity) call(adapter, "resolveHost",
                new Class[]{int.class}, owner);
        // resultTo is the Activity record token, distinct from the decor's window token.
        java.lang.reflect.Field field = android.app.Activity.class.getDeclaredField("mToken");
        field.setAccessible(true);
        IBinder token = caller == null ? new Binder() : (IBinder) field.get(caller);
        require(Integer.valueOf(owner).equals(call(adapter, "slotForToken",
                new Class[]{IBinder.class}, token)), "wrong caller token " + owner);
        Class<?> api = Class.forName("android.app.IActivityTaskManager");
        String name = asUser ? "startActivityAsUser" : "startActivity";
        Method method = null;
        for (Method candidate : api.getMethods()) {
            if (candidate.getName().equals(name) && candidate.getParameterCount() == (asUser ? 12 : 11))
                method = candidate;
        }
        require(method != null, "missing task manager method " + name);
        Intent original = new Intent("fixture").setClassName(PKG, PKG + ".Entry");
        Object[] args = new Object[method.getParameterCount()];
        args[1] = host.getPackageName();
        args[2] = "fixture.feature";
        args[3] = original;
        args[4] = "text/plain";
        args[5] = token;
        args[6] = "fixture.who";
        args[7] = code;
        args[8] = 0;
        args[10] = new Bundle();
        if (asUser) args[11] = 0;
        boolean[] invoked = {false};
        Object delegate = java.lang.reflect.Proxy.newProxyInstance(api.getClassLoader(),
                new Class<?>[]{api}, (proxy, m, values) -> {
                    require(name.equals(m.getName()) && !invoked[0], "unexpected task dispatch");
                    invoked[0] = true;
                    for (int i = 0; i < args.length; ++i)
                        if (i != 3) require(java.util.Objects.equals(values[i], args[i]), "argument " + i);
                    Intent launch = (Intent) values[3];
                    if (caller == null) require(launch == original, "foreign token routed");
                    else require(caller.getComponentName().equals(launch.getComponent())
                            && (PKG + ".Entry").equals(launch.getStringExtra("TARGET_CLASS")),
                            "wrong task route");
                    if (during != null) during.run();
                    return status;
                });
        java.lang.reflect.Constructor<?> ctor = adapter.getDeclaredConstructor(Object.class);
        ctor.setAccessible(true);
        java.lang.reflect.InvocationHandler handler =
                (java.lang.reflect.InvocationHandler) ctor.newInstance(delegate);
        try {
            Object result = handler.invoke(null, method, args);
            require(Integer.valueOf(status).equals(result) && invoked[0] && args[3] == original,
                    "task status or original arguments changed");
        } catch (Throwable error) {
            if (error instanceof Exception) throw (Exception) error;
            throw new AssertionError(error);
        }
    }

    private void rejectLaunch(Class<?> adapter, int owner, int code) throws Exception {
        RuntimeException failure = new IllegalArgumentException("fixture rejection");
        try {
            launch(adapter, owner, code, () -> { throw failure; });
            throw new AssertionError("delegate failure swallowed");
        } catch (RuntimeException caught) {
            require(caught == failure, "delegate failure replaced");
        }
    }

    private void checkWidgetRoutes() throws Exception {
        ClassLoader loader = host.getClassLoader();
        Class<?> ctx = loader.loadClass("com.xrdroid.venture.XrStubContext");
        Object guest = ctx.getConstructor(Context.class).newInstance(host);
        ctx.getField("mPkg").set(guest, PKG);
        Class<?> api = Class.forName("com.android.internal.appwidget.IAppWidgetService");
        android.content.ComponentName other = new ComponentName("com.xrdroid.other", "Widget");
        java.util.List<String> filters = new java.util.ArrayList<>();
        Object service = java.lang.reflect.Proxy.newProxyInstance(api.getClassLoader(),
                new Class<?>[]{api}, (proxy, method, args) -> {
                    if ("getAppWidgetIds".equals(method.getName())) {
                        require(other.equals(args[0]), "guest widget leaked to delegate");
                        return new int[]{41};
                    }
                    if ("getInstalledProvidersForProfile".equals(method.getName())
                            && Integer.valueOf(37).equals(args[0])) {
                        require(Integer.valueOf(12).equals(args[1]), "changed widget profile");
                        filters.add((String) args[2]);
                    }
                    return method.getReturnType() == int.class ? Integer.valueOf(0) : null;
                });
        Class<android.appwidget.AppWidgetManager> type = android.appwidget.AppWidgetManager.class;
        java.lang.reflect.Constructor<?> ctor = type.getDeclaredConstructor(Context.class, api);
        ctor.setAccessible(true);
        Object base = ctor.newInstance(host, service);
        android.appwidget.AppWidgetManager manager = (android.appwidget.AppWidgetManager) call(
                loader.loadClass("com.xrdroid.venture.XrGuestWidgets"), "create",
                new Class[]{Context.class, String.class, type}, guest, PKG, base);
        java.lang.reflect.Field field = type.getDeclaredField("mService");
        field.setAccessible(true);
        require(manager != base && field.get(base) == service, "mutated shared widget manager");
        require(manager.getAppWidgetIds(new ComponentName(PKG, "Widget")).length == 0,
                "guest widget IDs");
        require(java.util.Arrays.equals(manager.getAppWidgetIds(other), new int[]{41}),
                "unrelated widget IDs");
        Method list = api.getMethod("getInstalledProvidersForProfile", int.class, int.class, String.class);
        for (String filter : new String[]{PKG, null, other.getPackageName()})
            list.invoke(field.get(manager), 37, 12, filter);
        require(filters.equals(java.util.Arrays.asList("com.xrdroid.fixturehost", null,
                other.getPackageName())), "widget filters " + filters);
        trace.append("widget-routes ");
    }

    private void checkResultClaims(Class<?> app, Method dispatch) throws Exception {
        ClassLoader loader = host.getClassLoader();
        Class<?> adapter = loader.loadClass("com.xrdroid.venture.XrActivityLaunch");
        Class<?> stub = loader.loadClass("com.sanbuff.stub.StubActivity");
        android.app.Activity current = (android.app.Activity) call(adapter, "resolveHost", new Class[]{int.class}, 1);
        require(current != null && !current.isDestroyed() && !current.isFinishing()
                && PKG.concat(".Entry").equals(current.getIntent().getStringExtra("TARGET_CLASS")),
                "live root registration missing");
        require(stub.getField("sInstance").get(null) != current
                && stub.getField("sLaunchIntent").get(null) != current.getIntent(),
                "resume republished the root launch");
        trace.append("resume-without-republish ");
        String key = "com.xrdroid.fixture.claims";
        System.clearProperty(key);
        // A result for the retired Detail must never reach its successor.
        dispatch.invoke(null, 20, 87, new String[]{"fixture"}, new int[]{-1});
        require(System.getProperty(key) == null, "retired request delivered to root");
        launch(adapter, 1, 80, () -> {
            try {
                dispatch.invoke(null, 20, 80, new String[]{"fixture"}, new int[]{-1});
            } catch (ReflectiveOperationException error) {
                throw new AssertionError(error);
            }
        });
        require("P80 ".equals(System.getProperty(key)), "request missing during launch");
        dispatch.invoke(null, 20, 80, new String[]{"fixture"}, new int[]{-1});
        require("P80 ".equals(System.getProperty(key)), "consumed request restored");
        taskStart(adapter, 0, 81, null, 0, false);
        taskStart(adapter, 1, 82, null, -92, false);
        for (int code : new int[]{81, 82})
            dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
        require("P80 ".equals(System.getProperty(key)), "unowned or rejected launch recorded");
        taskStart(adapter, 1, 81, null, 0, false);
        taskStart(adapter, 1, 82, null, 0, true);
        for (int code : new int[]{81, 82})
            dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
        require("P80 P81 P82 ".equals(System.getProperty(key)), "named result lost");
        trace.append("task-launch ");
        System.clearProperty(key);
        for (int code = 80; code < 88; code++) launch(adapter, 1, code, null);
        rejectLaunch(adapter, 1, 88);
        dispatch.invoke(null, 20, 88, new String[]{"fixture"}, new int[]{-1});
        require(System.getProperty(key) == null, "failed launch retained");
        dispatch.invoke(null, 20, 80, new String[]{"fixture"}, new int[]{-1});
        require("P80 ".equals(System.getProperty(key)), "failed launch lost evicted request");
        System.clearProperty(key);
        for (int code = 81; code < 88; ++code)
            dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
        require("P81 P82 P83 P84 P85 P86 P87 ".equals(System.getProperty(key)),
                "failed launch changed other entries");
        // Only 88 succeeds, so it must evict 80, just as it would without
        // the failed wrapper launch. 81 must still be eligible for NC20.
        Runnable insert = () -> {
            try {
                launch(adapter, 1, 88, null);
            } catch (Exception failure) {
                throw new AssertionError(failure);
            }
        };
        for (int depth : new int[]{1, 2}) {
            System.clearProperty(key);
            for (int code = 80; code < 88; ++code) launch(adapter, 1, code, null);
            taskStart(adapter, 1, 79, () -> {
                try {
                    launch(adapter, 1, 87, null); // in-place replacement has no eviction
                    if (depth == 1) insert.run();
                    else taskStart(adapter, 1, 78, insert, -92, true);
                } catch (Exception failure) {
                    throw new AssertionError(failure);
                }
            }, -92, false);
            for (int code = 80; code <= 88; ++code)
                dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
            require("P81 P82 P83 P84 P85 P86 P87 P88 ".equals(System.getProperty(key)),
                    "nested launch depth " + depth + " changed FIFO eviction " + System.getProperty(key));
        }
        trace.append("nested-fifo ");
        Method snapshot = loader.loadClass("com.sanbuff.stub.StubActivity")
                .getDeclaredMethod("saveRegisteredRequests");
        snapshot.setAccessible(true);
        // A nested update may find its original code temporarily displaced.
        // Once both wrappers fail, 80 and 81 must still head the FIFO.
        for (int middle : new int[]{-92, 0}) for (int update : new int[]{80, 81}) {
            System.clearProperty(key);
            for (int code = 80; code < 88; ++code) launch(adapter, 1, code, null);
            taskStart(adapter, 1, 79, () -> {
                try {
                    taskStart(adapter, 1, 78, () -> {
                        try { launch(adapter, 1, update, null); }
                        catch (Exception failure) { throw new AssertionError(failure); }
                    }, middle, true);
                } catch (Exception failure) { throw new AssertionError(failure); }
            }, -92, false);
            int[] saved = (int[]) snapshot.invoke(current);
            int[] expected = middle < 0 ? new int[]{80, 81, 82, 83, 84, 85, 86, 87}
                    : update == 80 ? new int[]{82, 83, 84, 85, 86, 87, 78, 80}
                    : new int[]{81, 82, 83, 84, 85, 86, 87, 78};
            require(java.util.Arrays.equals(saved, expected),
                    "saved FIFO " + middle + "/" + update + " " + java.util.Arrays.toString(saved));
            if (middle == 0) {
                for (int code : saved)
                    dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
                require(snapshot.invoke(current) == null, "saved requests survived consumption");
                continue;
            }
            launch(adapter, 1, 88, null);
            for (int code = 80; code <= 88; ++code)
                dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
            require("P81 P82 P83 P84 P85 P86 P87 P88 ".equals(System.getProperty(key)),
                    "displaced update " + update + " changed FIFO " + System.getProperty(key));
        }
        trace.append("displaced-update ");
        System.clearProperty(key);
        for (int code = 80; code < 88; code++) launch(adapter, 1, code, null);
        // The rejected launch temporarily evicts 80. During its delegate
        // a newer 80 completes. Rollback must not make the old 80 live.
        taskStart(adapter, 1, 88, () -> {
            try {
                dispatch.invoke(null, 20, 81, new String[]{"fixture"}, new int[]{-1});
                launch(adapter, 1, 80, null);
                dispatch.invoke(null, 20, 80, new String[]{"fixture"}, new int[]{-1});
            } catch (Exception failure) {
                throw new AssertionError(failure);
            }
        }, -92, false);
        for (int code = 80; code <= 88; ++code)
            dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
        String afterRollback = System.getProperty(key);
        require("P81 P80 P82 P83 P84 P85 P86 P87 ".equals(afterRollback),
                "rollback replayed a consumed request " + afterRollback);
        System.clearProperty(key);
        // NC13 consumes synchronously even though its callback is queued.
        // A throwing delegate cannot allow a second NC20 claim in between.
        for (int code = 80; code < 88; code++) launch(adapter, 1, code, null);
        RuntimeException rejection = new IllegalStateException("outer launch failed");
        try {
            launch(adapter, 1, 88, () -> {
                try {
                    dispatch.invoke(null, 20, 81, new String[]{"fixture"}, new int[]{-1});
                    launch(adapter, 1, 80, null);
                    dispatch.invoke(null, 13, 80, -1, new Intent("probe"));
                } catch (Exception failure) {
                    throw new AssertionError(failure);
                }
                throw rejection;
            });
            throw new AssertionError("reentrant delegate failure swallowed");
        } catch (RuntimeException caught) {
            require(caught == rejection, "reentrant failure replaced");
        }
        for (int code = 80; code <= 88; ++code)
            dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
        require("P81 P82 P83 P84 P85 P86 P87 ".equals(System.getProperty(key)),
                "NC20 reclaimed queued NC13 " + System.getProperty(key));
        trace.append("eviction-reentry ");
        System.clearProperty(key);
        for (int code = 80; code < 88; code++) launch(adapter, 1, code, null);
        launch(adapter, 1, 80, null); // update in place, no change to eviction order
        launch(adapter, 1, 88, null);
        for (int code = 80; code <= 88; code++) {
            dispatch.invoke(null, 13, code, -1, "wrong-type");
            dispatch.invoke(null, 20, code, new int[0], new String[0]);
            if ((code & 1) == 0) dispatch.invoke(null, 13, code, -1, new Intent("probe"));
            dispatch.invoke(null, 20, code, new String[]{"fixture"}, new int[]{-1});
            dispatch.invoke(null, 13, code, -1, new Intent("probe"));
        }
        require("P81 P83 P85 P87 ".equals(System.getProperty(key)),
                "incorrect shared result table " + System.getProperty(key));
    }

    private void checkReleasedCaller(Method dispatch) throws Exception {
        Class<?> adapter = host.getClassLoader().loadClass("com.xrdroid.venture.XrActivityLaunch");
        java.lang.reflect.Field target = host.getClassLoader().loadClass("com.sanbuff.stub.StubActivity")
                .getDeclaredField("inputTarget");
        target.setAccessible(true);
        String key = "com.xrdroid.fixture.resumed.release";
        String claims = "com.xrdroid.fixture.claims";
        System.clearProperty(claims);
        System.setProperty(key, "waiting");
        FutureTask<android.app.Activity> open = new FutureTask<>(() -> {
            android.app.Activity root = (android.app.Activity) call(adapter, "resolveHost", new Class[]{int.class}, 1);
            launch(adapter, 1, 87, null);
            launch(adapter, 1, 88, null);
            ((android.app.Activity) target.get(root)).startActivityForResult(
                    new Intent("cover").setClassName(PKG, PKG + ".Entry$Instant"), 97);
            return root;
        });
        runOnMainSync(open);
        android.app.Activity root = open.get();
        java.lang.reflect.Field stopped = android.app.Activity.class.getDeclaredField("mStopped");
        stopped.setAccessible(true);
        Method method = android.app.Activity.class.getDeclaredMethod("releaseInstance");
        method.setAccessible(true);
        long deadline = SystemClock.elapsedRealtime() + 10000;
        while (SystemClock.elapsedRealtime() < deadline) {
            FutureTask<Boolean> release = new FutureTask<>(() -> {
                if (root.isDestroyed()) return true;
                if (!stopped.getBoolean(root)) return false;
                // Consume after Android saved the host. A same-process
                // replacement must not re-import the stale saved code.
                if (System.getProperty(claims) == null) {
                    require("saved".equals(System.getProperty("com.xrdroid.fixture.resumed.saved")),
                            "caller state not yet saved");
                    dispatch.invoke(null, 20, 88, new String[]{"fixture"}, new int[]{-1});
                    require("P88 ".equals(System.getProperty(claims)), "stopped request lost");
                }
                return (Boolean) method.invoke(root);
            });
            runOnMainSync(release);
            if (release.get()) break;
            SystemClock.sleep(100);
        }
        while (!"root-destroyed".equals(System.getProperty("com.xrdroid.fixture.resumed"))
                && SystemClock.elapsedRealtime() < deadline) SystemClock.sleep(50);
        FutureTask<Void> close = new FutureTask<>(() -> {
            require(root.isDestroyed() && !root.isFinishing(), "system did not release stopped caller");
            require(call(adapter, "resolveHost", new Class[]{int.class}, 1) == null, "released host retained");
            Object cover = call(adapter, "resolveHost", new Class[]{int.class}, 2);
            ((android.app.Activity) target.get(cover)).finish();
            return null;
        });
        runOnMainSync(close);
        close.get();
        deadline = SystemClock.elapsedRealtime() + 6000;
        while ("waiting".equals(System.getProperty(key)) && SystemClock.elapsedRealtime() < deadline)
            SystemClock.sleep(50);
        waitForIdleSync();
        FutureTask<Void> replay = new FutureTask<>(() -> {
            dispatch.invoke(null, 13, 97, -1, new Intent("duplicate"));
            dispatch.invoke(null, 20, 88, new String[]{"fixture"}, new int[]{-1});
            for (int i = 0; i < 2; i++)
                dispatch.invoke(null, 20, 87, new String[]{"fixture"}, new int[]{-1});
            return null;
        });
        runOnMainSync(replay);
        replay.get();
        waitForIdleSync();
        require("P88 P87 ".equals(System.getProperty(claims)), "released permission " + System.getProperty(claims));
        require("waiting/-1/restored".equals(System.getProperty(key)), "released result " + System.getProperty(key));
        String saved = System.getProperty("com.xrdroid.fixture.resumed.saved");
        require("saved/create/restore/post".equals(saved), "released state " + saved);
        trace.append("released-result released-state ");
    }

    private void checkRecreatedToken(Method dispatch) throws Exception {
        Class<?> adapter = host.getClassLoader().loadClass("com.xrdroid.venture.XrActivityLaunch");
        String claims = "com.xrdroid.fixture.claims";
        java.lang.reflect.Field token = android.app.Activity.class.getDeclaredField("mToken");
        token.setAccessible(true);
        Object[] original = new Object[2];
        FutureTask<Void> start = new FutureTask<>(() -> {
            android.app.Activity root = (android.app.Activity) call(adapter, "resolveHost", new Class[]{int.class}, 1);
            original[0] = root;
            Parcel parcel = Parcel.obtain();
            try {
                parcel.writeStrongBinder((IBinder) token.get(root));
                parcel.writeStrongBinder(new Binder());
                parcel.writeStrongBinder(root.getWindow().getDecorView().getWindowToken());
                parcel.setDataPosition(0);
                original[1] = parcel.readStrongBinder();
                require(Integer.valueOf(1).equals(call(adapter, "slotForToken", new Class[]{IBinder.class},
                        original[1])), "parcelled Activity token not registered");
                for (int i = 0; i < 2; ++i) {
                    IBinder unrelated = parcel.readStrongBinder();
                    require(unrelated != null && Integer.valueOf(0).equals(call(adapter, "slotForToken",
                            new Class[]{IBinder.class}, unrelated)), "unrelated Binder resolved as Activity");
                }
            } finally {
                parcel.recycle();
            }
            trace.append("parcel-token ");
            System.clearProperty(claims);
            launch(adapter, 1, 86, null);
            root.recreate();
            return null;
        });
        runOnMainSync(start);
        start.get();
        long until = SystemClock.elapsedRealtime() + 8000;
        do {
            waitForIdleSync();
            FutureTask<Boolean> check = new FutureTask<>(() -> {
                android.app.Activity root = (android.app.Activity) call(adapter, "resolveHost", new Class[]{int.class}, 1);
                if (root == null || root == original[0]) return false;
                require(Integer.valueOf(1).equals(call(adapter, "slotForToken", new Class[]{IBinder.class},
                        token.get(root))), "replacement lost Android token");
                require(Integer.valueOf(1).equals(call(adapter, "slotForToken", new Class[]{IBinder.class},
                        original[1])), "recreated token moved");
                for (int i = 0; i < 2; i++)
                    dispatch.invoke(null, 20, 86, new String[]{"fixture"}, new int[]{-1});
                require("P86 ".equals(System.getProperty(claims)), "recreated request " + System.getProperty(claims));
                return true;
            });
            runOnMainSync(check);
            if (check.get()) {
                trace.append("recreated-token ");
                return;
            }
            SystemClock.sleep(50);
        } while (SystemClock.elapsedRealtime() < until);
        throw new AssertionError("root did not rebind its token");
    }

    private void checkRejectedStub(Method dispatch) throws Exception {
        ClassLoader loader = host.getClassLoader();
        Class<?> stub = loader.loadClass("com.sanbuff.stub.StubActivity");
        Class<?> runtime = loader.loadClass("com.xrdroid.venture.XrStubRuntime");
        String key = "com.xrdroid.fixture.lifecycleOwner";
        FutureTask<Void> reject = new FutureTask<>(() -> {
            java.lang.reflect.Field instance = stub.getField("sInstance");
            java.lang.reflect.Field intent = stub.getField("sLaunchIntent");
            Object active = instance.get(null);
            Object launch = intent.get(null);
            require(active == null && launch == null, "destroyed detail retained a launch");
            Object candidate = stub.getConstructor().newInstance();
            java.lang.reflect.Field token = android.app.Activity.class.getDeclaredField("mToken");
            token.setAccessible(true);
            token.set(candidate, new Binder());
            try {
                instance.set(null, candidate);
                intent.set(null, new Intent());
                dispatch.getDeclaringClass().getMethod("nativeStubReentry").invoke(null);
                Method start = runtime.getMethod("dispatchActivity", android.app.Activity.class);
                require(Boolean.FALSE.equals(start.invoke(null, candidate)), "empty launch accepted");
            } finally {
                instance.set(null, active);
                intent.set(null, launch);
            }
            System.setProperty(key, "root");
            dispatch.invoke(null, 14, 2, null, null);
            return null;
        });
        runOnMainSync(reject);
        reject.get();
        waitForIdleSync();
        FutureTask<Void> resume = new FutureTask<>(() -> {
            dispatch.invoke(null, 14, 1, null, null);
            return null;
        });
        runOnMainSync(resume);
        resume.get();
        waitForIdleSync();
        String observed = System.clearProperty(key);
        require("root/Pause/Resume".equals(observed), "lost NC14 owner after rejected stub " + observed);
        trace.append("nc14-rejected-stub ");
    }

    private void checkResultRecovery(Method dispatch, boolean covered) throws Exception {
        int code = covered ? 94 : 89;
        Class<?> adapter = host.getClassLoader().loadClass("com.xrdroid.venture.XrActivityLaunch");
        String key = "com.xrdroid.fixture.recovery";
        System.clearProperty(key);
        FutureTask<Void> fail = new FutureTask<>(() -> {
            launch(adapter, 1, code, null);
            dispatch.invoke(null, 13, code, -1, new Intent("throw"));
            return null;
        });
        runOnMainSync(fail);
        fail.get();
        waitForIdleSync();
        FutureTask<Void> replay = new FutureTask<>(() -> {
            dispatch.invoke(null, 13, code, -1, new Intent("replay"));
            return null;
        });
        runOnMainSync(replay);
        replay.get();
        waitForIdleSync();
        FutureTask<Void> probe = new FutureTask<>(() -> {
            launch(adapter, 1, code + 1, null);
            dispatch.invoke(null, 20, code + 1, new String[]{"fixture"}, new int[]{-1});
            return null;
        });
        runOnMainSync(probe);
        probe.get();
        waitForIdleSync();
        String expected = covered ? "1/0/true/false/false" : "1/1/true/true/true";
        require(expected.equals(System.getProperty(key)), "result recovery " + System.getProperty(key));
        trace.append(covered ? "covered-recovery " : "result-recovery ");
    }

    // Model an application that decorates both process managers after its first page.
    // The remaining Activity launches must leave that outer delegate intact.
    private Object decorateManager(Class<?> manager, String adapter) throws Exception {
        String name = "I" + manager.getSimpleName();
        Class<?> api = Class.forName("android.app." + name);
        java.lang.reflect.Field slot = manager.getDeclaredField(name + "Singleton");
        slot.setAccessible(true);
        Object singleton = slot.get(null);
        java.lang.reflect.Field instance = Class.forName("android.util.Singleton").getDeclaredField("mInstance");
        instance.setAccessible(true);
        synchronized (singleton) {
            Object original = instance.get(singleton);
            require(java.lang.reflect.Proxy.getInvocationHandler(original).getClass().getName()
                    .equals("com.xrdroid.venture." + adapter), "missing process observer " + name);
            Object delegate = java.lang.reflect.Proxy.newProxyInstance(api.getClassLoader(),
                    new Class<?>[]{api}, (proxy, method, args) -> {
                        try {
                            return method.invoke(original, args);
                        } catch (java.lang.reflect.InvocationTargetException failure) {
                            throw failure.getCause();
                        }
                    });
            instance.set(singleton, delegate);
            return delegate;
        }
    }

    private void checkBackgroundResults() throws Exception {
        Class<?> at = Class.forName("android.app.ActivityThread");
        Object thread = call(at, "currentActivityThread", new Class<?>[0]);
        java.lang.reflect.Field h = at.getDeclaredField("mH");
        h.setAccessible(true);
        android.os.Handler handler = (android.os.Handler) h.get(thread);
        java.lang.reflect.Field callbackField = android.os.Handler.class.getDeclaredField("mCallback");
        callbackField.setAccessible(true);
        Object initialCallback = callbackField.get(handler);
        String key = "com.xrdroid.fixture.cross";
        ClassLoader loader = host.getClassLoader();
        Class<?> app = loader.loadClass("com.sanbuff.virtual.VApp");
        Class<?> adapter = loader.loadClass("com.xrdroid.venture.XrActivityLaunch");
        Class<?> stub = loader.loadClass("com.sanbuff.stub.StubActivity");
        Method dispatch = app.getDeclaredMethod("nativeExc", int.class, Object.class, Object.class, Object.class);
        dispatch.setAccessible(true);
        java.lang.reflect.Field hidden = stub.getField("sHideState");
        long hideDeadline = SystemClock.uptimeMillis() + 3000;
        while (hidden.getInt(null) == 0 && SystemClock.uptimeMillis() < hideDeadline) SystemClock.sleep(20);
        require(hidden.getInt(null) == 1, "detail splash completion missing");
        FutureTask<Void> visible = new FutureTask<>(() -> {
            android.app.Activity detail = (android.app.Activity) call(adapter, "resolveHost", new Class[]{int.class}, 2);
            require(detail != null && detail == stub.getField("sInstance").get(null), "detail lost ownership");
            java.lang.reflect.Field splash = stub.getDeclaredField("mSplash");
            splash.setAccessible(true);
            require(splash.get(detail) == null, "splash retained after hide");
            int disabled = android.view.WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                    | android.view.WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE;
            require((detail.getWindow().getAttributes().flags & disabled) == 0, "hide disabled input");
            return null;
        });
        runOnMainSync(visible);
        visible.get();
        trace.append("splash-consumed ");
        checkResultRecovery(dispatch, true);
        require(callbackField.get(handler) == initialCallback, "failed result scope retained");
        String received = "detail";
        for (int code : new int[]{91, 92}) {
            String before = received;
            FutureTask<Void> send = new FutureTask<>(() -> {
                Object foreground = stub.getField("sInstance").get(null);
                Object root = call(adapter, "resolveHost", new Class[]{int.class}, 1);
                require(root != null && root != foreground && foreground != null
                        && foreground == call(adapter, "resolveHost", new Class[]{int.class}, 2),
                        "missing live caller or detail " + code);
                launch(adapter, 1, code, null);
                Class<?>[] signature = {int.class, Object.class, Object.class, Object.class};
                Intent data = new Intent("cross").putExtra("request", code);
                Method callback = stub.getDeclaredMethod("onActivityResult", int.class, int.class, Intent.class);
                callback.setAccessible(true);
                callback.invoke(root, code, -1, data);
                call(app, "nativeExc", signature, 20, code, new String[]{"fixture"}, new int[]{-1});
                call(app, "nativeExc", signature, 13, code, -1, data);
                require(before.equals(System.getProperty(key)),
                        "synchronous result on background caller " + code + " " + System.getProperty(key));
                return null;
            });
            runOnMainSync(send);
            send.get();
            received += "/" + code;
            long deadline = SystemClock.elapsedRealtime() + 2000;
            while (before.equals(System.getProperty(key)) && SystemClock.elapsedRealtime() < deadline)
                SystemClock.sleep(20);
            waitForIdleSync();
            require(received.equals(System.getProperty(key)), "cross result " + System.getProperty(key));
            require(callbackField.get(handler) == initialCallback, "result scope retained for " + code);
        }
        FutureTask<Void> permission = new FutureTask<>(() -> {
            launch(adapter, 1, 93, null);
            rejectLaunch(adapter, 2, 93);
            Class<?>[] signature = {int.class, Object.class, Object.class, Object.class};
            call(app, "nativeExc", signature, 20, 93, new String[]{"fixture"}, new int[]{-1});
            call(app, "nativeExc", signature, 13, 93, -1, new Intent("cross"));
            call(app, "nativeExc", signature, 20, 93, new String[]{"fixture"}, new int[]{-1});
            launch(adapter, 2, 87, null);
            // Re-register while the first delivery is queued, with identical data.
            Intent same = new Intent("cross") {
                @Override public String toUri(int flags) {
                    System.setProperty(key, "serialized-local-result");
                    return super.toUri(flags);
                }
            };
            for (int i = 0; i < 2; ++i) {
                launch(adapter, 1, 91, null);
                call(app, "nativeExc", signature, 13, 91, -1, same);
            }
            launch(adapter, 1, 91, null);
            return null;
        });
        runOnMainSync(permission);
        permission.get();
        waitForIdleSync();
        require(callbackField.get(handler) == initialCallback, "batched result scope retained");
        trace.append("result-scope-restored ");
        FutureTask<Void> reuse = new FutureTask<>(() -> {
            String before = System.getProperty(key);
            android.app.Activity detail = (android.app.Activity) stub.getField("sInstance").get(null);
            detail.onRequestPermissionsResult(91, new String[]{"fixture"}, new int[]{-1});
            require(before.equals(System.getProperty(key)), "inline permission delivery");
            return null;
        });
        runOnMainSync(reuse);
        reuse.get();
        waitForIdleSync();
        require((received + "/P93/91/91/P91").equals(System.getProperty(key)),
                "reused request " + System.getProperty(key));
        FutureTask<Void> input = new FutureTask<>(() -> {
            android.app.Activity detail = (android.app.Activity) stub.getField("sInstance").get(null);
            String before = System.getProperty(key);
            long now = SystemClock.uptimeMillis();
            android.view.MotionEvent touch = android.view.MotionEvent.obtain(now, now,
                    android.view.MotionEvent.ACTION_DOWN, 5, 5, 0);
            try { require(detail.dispatchTouchEvent(touch), "unhandled touch"); }
            finally { touch.recycle(); }
            require(detail.dispatchKeyEvent(new android.view.KeyEvent(
                    android.view.KeyEvent.ACTION_DOWN, android.view.KeyEvent.KEYCODE_F1)), "unhandled key");
            detail.onBackPressed();
            detail.onBackPressed(); // A finishing target cannot handle a second Back.
            require((before + "/touch/key/back").equals(System.getProperty(key)),
                    "incorrect input sequence " + System.getProperty(key));
            System.setProperty(key, "done");
            return null;
        });
        runOnMainSync(input);
        input.get();
        trace.append("background-results stub-input ");
    }

    private void immersiveActivity(File apk) throws Exception {
        require("com.xrdroid.fixturehost".equals(host.getPackageName()), "unexpected host");
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Class<?> s = String.class, list = String[].class;
        int slot = (Integer) call(runtime, "reserveImmersiveSlot", new Class[]{s,s,s},
                host.getNoBackupFilesDir().getPath(), PKG, "default");
        require(slot == 1, "immersive slot " + slot);
        String stub = "com.xrdroid.venture.XrImmersiveActivity", entry = PKG + ".Immersive";
        String category = "org.khronos.openxr.intent.category.IMMERSIVE_HMD";
        Object session = call(runtime, "select", new Class[]{s,s,s,s,s,s,s,boolean.class,
                int.class,s,list,list,list,s,s,s}, host.getFilesDir().getPath(), PKG, entry, entry,
                "android.app.Application", category, IMAGE_ID, false, 0, PKG, new String[0],
                new String[0], new String[0], "", "default", stub);
        require(session != null, "no immersive session");
        File libs = new File(apk.getParentFile(), "lib");
        require(libs.mkdir() && host.getExternalFilesDir(null) != null, "fixture layout");
        String[] libraries = questProbe
                ? new String[]{"libopenxr_loader.so", "libxrprobe.so", "libventure_quest_layer.so"}
                : new String[]{"libopenxr_loader.so", "libxrprobe.so"};
        for (String lib : libraries) {
            File file = new File(libs, lib);
            try (InputStream input = getContext().getAssets().open(lib);
                 FileOutputStream output = new FileOutputStream(file)) {
                require(file.setReadOnly(), "read-only guest library");
                byte[] buffer = new byte[16384];
                for (int n; (n = input.read(buffer)) >= 0;) output.write(buffer, 0, n);
            }
        }
        host.startActivity(new Intent(Intent.ACTION_MAIN).setClassName(host, stub)
                .addCategory(category).addCategory("com.picovr.intent.category.VR")
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra("TARGET_NATIVE_DIR", libs.getPath())
                .putExtra("TARGET_PACKAGE", PKG).putExtra("TARGET_CLASS", entry)
                .putExtra("TARGET_APK", apk.getPath()).putExtra("TARGET_APP_CLASS", "android.app.Application")
                .putExtra("TARGET_PANEL", false).putExtra("TARGET_PROFILE", "default")
                .putExtra("callback", endpoint()));
        for (String expected : new String[]{"created", "resumed", "openxr", "paused", "destroyed"}) {
            String actual = events.poll(12, TimeUnit.SECONDS);
            if ("created".equals(expected))
                require(actual != null && actual.matches("created/[0-9]+"), "owner " + actual);
            else if ("openxr".equals(expected))
                require(actual != null && actual.startsWith("openxr/") && actual.endsWith("/visible=1"),
                        "runtime " + actual);
            else require(expected.equals(actual), "immersive " + expected + " received " + actual);
            trace.append("immersive-").append(actual).append(' ');
        }
    }

    private int panelOwner(String session, String profile, int slot, boolean registered) throws Exception {
        return panelOwner(session, profile, slot, registered ? PKG + ".Entry$Inbox$Mail" : null,
                registered ? PKG + ".PRIMARY_MAIL" : null);
    }
    private int panelOwner(String session, String profile, int slot, String receiver, String action) throws Exception {
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        return (Integer) call(runtime, "panelOwnerPid",
                new Class[]{String.class, String.class, String.class, String.class, int.class, String.class, String.class},
                host.getNoBackupFilesDir().getPath(), session, PKG, profile, slot, receiver, action);
    }
    private int panelSlot(String session, String profile) throws Exception {
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Class<?> s = String.class;
        return (Integer) call(runtime, "panelOwnerSlot", new Class[]{s,s,s,s},
                host.getNoBackupFilesDir().getPath(), session, PKG, profile);
    }
    private void checkReleasedPanel() throws Exception {
        require("com.xrdroid.fixturehost".equals(host.getPackageName()), "unexpected panel host");
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Object selected = call(runtime, "selected", new Class[]{Context.class}, host);
        require(selected != null, "missing panel selection after process death");
        java.lang.reflect.Field id = selected.getClass().getDeclaredField("id");
        id.setAccessible(true);
        String session = host.getSharedPreferences("panel-probe", 0).getString("owner", null);
        require(session != null && !session.equals(id.get(selected)), "selection did not change");
        File lease = new File(host.getNoBackupFilesDir(), "xr-activity-1");
        byte[] bytes = java.nio.file.Files.readAllBytes(lease.toPath());
        require(session != null && !session.isEmpty() && new String(bytes,
                java.nio.charset.StandardCharsets.UTF_8).startsWith(session + "\0"), "missing stale panel lease");
        require(panelOwner(session, "default", 1, false) == 0 && panelSlot(session, "default") == 0,
                "dead panel still owns components");
        trace.append("panel-released ");
    }
    private void activityMail(File apk) throws Exception {
        Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
        int slot = (Integer) call(app, "nativeAllocateActIdx",
                new Class[]{String.class, String.class}, PKG, "default");
        require(slot == 1, "unexpected Activity slot " + slot);
        String session = publishFixture();
        int id = host.getResources().getIdentifier("fixture_identity", "string", host.getPackageName());
        require(id != 0 && "host".equals(host.getString(id)), "missing host sentinel");
        call(routes, "ensureArchive", new Class[]{Context.class, String.class}, host, apk.getPath());
        String[][] rows = (String[][]) call(routes, "receiverRows", new Class[]{String.class}, PKG);
        require(rows != null && rows.length == (panelProbe ? 0 : 1), "primary receiver filters");
        require("host".equals(host.getString(id)), "archive overlaid host resources");
        trace.append("isolated-resources ");
        android.app.LocaleManager localeManager = host.getSystemService(android.app.LocaleManager.class);
        android.os.LocaleList before = localeManager.getApplicationLocales();
        File libs = new File(apk.getParentFile(), "lib");
        require(libs.isDirectory() || libs.mkdirs(), "fixture native directory");
        BlockingQueue<Integer> ready = new LinkedBlockingQueue<>();
        BlockingQueue<Integer> visual = new LinkedBlockingQueue<>();
        BlockingQueue<Integer> panelService = new LinkedBlockingQueue<>();
        BlockingQueue<Integer> child = new LinkedBlockingQueue<>();
        BlockingQueue<Integer> previous = new LinkedBlockingQueue<>();
        BlockingQueue<String> provider = new LinkedBlockingQueue<>();
        BlockingQueue<String> reverse = new LinkedBlockingQueue<>();
        BlockingQueue<String> observedProviders = new LinkedBlockingQueue<>();
        BlockingQueue<String> workerChanges = new LinkedBlockingQueue<>();
        BlockingQueue<String> returned = new LinkedBlockingQueue<>();
        BlockingQueue<Integer> panelMail = new LinkedBlockingQueue<>();
        BlockingQueue<String> panelSeries = new LinkedBlockingQueue<>();
        BlockingQueue<Long> networks = new LinkedBlockingQueue<>();
        BlockingQueue<Integer> streams = new LinkedBlockingQueue<>();
        BroadcastReceiver listener = new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent message) {
                if (message.hasExtra("stream"))
                    streams.offer(message.getIntExtra("stream", -1));
                else if (message.hasExtra("network"))
                    networks.offer(message.getLongExtra("network", 0));
                else if (message.hasExtra("child"))
                    child.offer(message.getIntExtra("child", -1));
                else if (message.hasExtra("observed"))
                    observedProviders.offer(message.getStringExtra("observed"));
                else if (message.hasExtra("workerChange"))
                    workerChanges.offer(message.getStringExtra("workerChange"));
                else if (message.hasExtra("reverse"))
                    reverse.offer(message.getStringExtra("reverse"));
                else if (message.hasExtra("provider"))
                    provider.offer(message.getStringExtra("provider"));
                else if (message.hasExtra("returned"))
                    returned.offer(message.getStringExtra("returned"));
                else if (message.hasExtra("series"))
                    panelSeries.offer(message.getStringExtra("series"));
                else if (message.getBooleanExtra("panelMail", false))
                    panelMail.offer(message.getIntExtra("pid", -1));
                else if (message.getBooleanExtra("panelService", false))
                    panelService.offer(message.getIntExtra("pid", -1));
                else if (message.getBooleanExtra("visual", false))
                    visual.offer(message.getIntExtra("pid", -1));
                else {
                    previous.offer(message.getIntExtra("previousPid", -1));
                    ready.offer(message.getIntExtra("pid", -1));
                }
            }
        };
        host.registerReceiver(listener, new IntentFilter(PKG + ".PRIMARY_READY"), Context.RECEIVER_NOT_EXPORTED);
        try {
            File lock = new File(apk.getParentFile().getParentFile(), ".lock");
            Class<?> factory = host.getClassLoader().loadClass("com.xrdroid.venture.XrComponentFactory");
            try {
                call(factory, "pinGame", new Class[]{String.class, String.class},
                        lock.getParent(), "stale");
                throw new AssertionError("accepted stale image");
            } catch (java.lang.reflect.InvocationTargetException expected) {
                require(expected.getCause() instanceof IllegalStateException
                        && expected.getCause().getMessage().contains("changed"), "unexpected pin failure " + expected);
            }
            require(canLock(lock, "-x"), "fixture unexpectedly pinned before launch");
            String worker = null;
            if (lateProvider || panelProbe || connectivity) {
                Class<?> s = String.class;
                call(routes, "setConfig", new Class[]{s,s,s,s,s,s,s,s,s}, PKG, apk.getPath(),
                        PKG + ".Bootstrap", libs.getPath(), "default", host.getPackageName(), PKG, session, IMAGE_ID);
            }
            if (lateProvider) {
                // Keep the worker reservation on the original session while
                // the launcher selects the same package again.
                java.nio.file.Path selected = new File(host.getFilesDir(), "xr-session.json").toPath();
                byte[] original = emptyWorker ? java.nio.file.Files.readAllBytes(selected) : null;
                android.app.Activity foreground = startActivitySync(new Intent()
                        .setClassName(host, "android.app.Activity").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                try {
                    if (emptyWorker) require(!session.equals(publishFixture()), "worker session unchanged");
                    launch(new Intent().setClassName(PKG, PKG + ".Probe")
                            .putExtra("providerOwner", 0).putExtra("panelProvider", true)
                            .putExtra("emptyWorker", emptyWorker));
                    String cold = provider.poll(8, TimeUnit.SECONDS);
                    require(cold != null && cold.startsWith("absent/"), "unexpected early provider " + cold);
                    worker = cold.substring(cold.indexOf('/'));
                    trace.append("early-worker").append(worker).append(' ');
                } finally {
                    if (original != null) java.nio.file.Files.write(selected, original);
                    runOnMainSync(foreground::finish);
                }
            }
            if (retryRegistration) {
                require("com.xrdroid.fixturehost".equals(host.getPackageName()), "isolated host required");
                require(retryMarker().createNewFile(), "retry marker");
            }
            if (lateProvider) {
                require(canLock(lock, "-s") && !canLock(lock, "-x"), "worker image not pinned");
                trace.append("worker-pinned ");
            }
            host.startActivity(new Intent().setClassName(host, "com.sanbuff.stub.StubActivityAct1")
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra("TARGET_NATIVE_DIR", libs.getPath())
                    .putExtra("TARGET_PACKAGE", PKG).putExtra("TARGET_CLASS", PKG+".Entry$Inbox")
                    .putExtra("TARGET_APK", apk.getPath()).putExtra("TARGET_APP_CLASS", PKG+".Bootstrap")
                    .putExtra("TARGET_PANEL", true).putExtra("TARGET_PROFILE", "default"));
            Integer pid = ready.poll(15, TimeUnit.SECONDS);
            require(pid != null && pid > 0 && pid != android.os.Process.myPid(), "Activity not ready " + pid);
            require(canLock(lock, "-s") && !canLock(lock, "-x"), "live image not pinned");
            trace.append("image-pinned ");
            if (retryRegistration) {
                require(pid.equals(child.poll(2, TimeUnit.SECONDS)), "missing recovery child");
                trace.append("retry-child/").append(pid).append(' ');
            }
            require(panelOwner(session, "default", slot, false) == pid
                    && panelOwner(session, "default", slot, true) == (panelProbe ? 0 : pid)
                    && panelOwner(session, "default", slot, PKG + ".Entry$PanelMail", PKG + ".PRIMARY_MAIL") == 0
                    && panelOwner(session, "default", slot, PKG + ".Entry$Inbox$Mail", PKG + ".OTHER") == 0
                    && panelOwner(session + "-stale", "default", slot, false) == 0
                    && panelOwner(session, "p1", slot, false) == 0
                    && panelOwner(session, "default", slot + 1, false) == 0,
                    "incorrect panel lease owner");
            trace.append(panelProbe ? "panel-no-actions " : "panel-registered ");
            android.app.NotificationManager notifications =
                    host.getSystemService(android.app.NotificationManager.class);
            String channel = "fixture." + pid;
            try {
                require(notifications.getNotificationChannel(channel) != null, "host channel missing");
                trace.append("host-channel/").append(pid).append(' ');
            } finally {
                notifications.deleteNotificationChannel(channel);
            }
            require(before.equals(localeManager.getApplicationLocales()), "host locale changed");
            trace.append("local-locale actstub1/").append(pid).append(' ');
            require(pid.equals(panelService.poll(6, TimeUnit.SECONDS)), "main Service did not reuse Activity process");
            trace.append("panel-service/").append(pid).append(' ');
            require(pid.equals(panelMail.poll(6, TimeUnit.SECONDS)), "explicit receiver lost Activity process");
            trace.append("panel-mail/").append(pid).append(' ');
            String series = panelSeries.poll(8, TimeUnit.SECONDS);
            String expected = panelProbe ? "/42/42/42/42/42/42" : "/42/54/42/42/54/42";
            require(expected.equals(series), "panel broadcast path " + series);
            trace.append("panel-broadcast").append(series).append(' ');
            if (connectivity) {
                Long observed = networks.poll(8, TimeUnit.SECONDS);
                android.net.Network active = host.getSystemService(android.net.ConnectivityManager.class)
                        .getActiveNetwork();
                require(active != null && observed != null && observed == active.getNetworkHandle(),
                        "guest/host default network mismatch");
                trace.append("network-legacy network-callback network-host ");
                require(Integer.valueOf(pid).equals(streams.poll(6, TimeUnit.SECONDS)), "panel stream");
                trace.append("stream-panel/").append(pid).append(' ');
                Client remote = new Client();
                remote.bind(new Intent(PKG + ".NETWORK").setClassName(PKG, PKG + ".Probe")
                        .putExtra("expectedNetwork", observed.longValue()).putExtra("receiver", endpoint()));
                String instance;
                try {
                    instance = expect("bind", null);
                    require(lastBindWorker > 0 && lastBindWorker != pid, "expected remote network worker");
                    trace.append("network-bind/").append(lastBindWorker).append(' ');
                    // The runner bound the worker. No guest call back into the panel
                    // can carry a provider holder as a side effect.
                    host.sendOrderedBroadcast(new Intent(PKG + ".PRIMARY_MAIL").setPackage(host.getPackageName())
                            .putExtra("queryWorker", true).putExtra("pid", pid)
                            .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND),
                            null, null, null, 42, null, null);
                    String owner = reverse.poll(6, TimeUnit.SECONDS);
                    require((pid + "/" + lastBindWorker).equals(owner), "worker publication " + owner);
                    trace.append("worker-publication/").append(owner).append(' ');
                    require(Integer.valueOf(lastBindWorker).equals(streams.poll(6, TimeUnit.SECONDS)), "worker stream");
                    trace.append("stream-worker/").append(lastBindWorker).append(' ');
                } finally {
                    remote.release();
                }
                expect("unbind", instance);
                expect("destroy", instance);
                return;
            }
            if (retryRegistration) return;
            if (panelProbe) {
                // A new launcher selection must not reroute the running guest's
                // private components into another copy of its Application.
                require(host.getSharedPreferences("panel-probe", 0).edit().putString("owner", session).commit(),
                        "cannot persist original panel session");
                String next = publishFixture();
                require(!session.equals(next) && panelOwner(session, "default", slot, false) == pid
                        && panelOwner(next, "default", slot, false) == 0
                        && panelSlot(next, "default") == 0 && panelSlot(session, "p1") == 0
                        && panelSlot(session, "default") == slot, "lost original panel lease");
                String service = (String) call(routes, "serviceStub", new Class[]{Context.class, String.class},
                        host, PKG + ".Entry$PanelWorker");
                Intent mail = new Intent().setClassName(PKG, PKG + ".Entry$PanelMail");
                java.util.List<?> targets = (java.util.List<?>) call(routes, "broadcastTargets",
                        new Class[]{Context.class, Intent.class, boolean.class}, host, mail, false);
                Intent routed = targets.size() == 1 ? (Intent) targets.get(0) : null;
                String receiver = routed == null ? null : routed.getComponent().getClassName();
                require(("com.sanbuff.stub.StubService$Panel" + slot).equals(service)
                        && ("com.sanbuff.stub.StubReceiverBase$Panel" + slot).equals(receiver),
                        "selection split panel " + service + " " + receiver);
                launch(new Intent().setClassName(PKG, PKG + ".Entry$PanelWorker"));
                host.sendBroadcast(routed);
                require(pid.equals(panelService.poll(6, TimeUnit.SECONDS))
                        && pid.equals(panelMail.poll(6, TimeUnit.SECONDS)), "panel changed after selection");
                trace.append("retained-panel/").append(pid).append(' ');
                launch(new Intent().setClassName(PKG, PKG + ".Entry$PanelWorker").putExtra("openChild", true));
                require(pid.equals(child.poll(8, TimeUnit.SECONDS)), "child did not resume in original panel");
                require(panelSlot(session, "default") == slot && panelSlot(next, "default") == 0,
                        "child launch transferred live panel to new selection");
                trace.append("retained-child/").append(pid).append(' ');
                return;
            }
            ActivityMonitor monitor = webProbe ? null : addMonitor("android.app.Activity", null, false);
            for (int i = 0; i < 2; i++) {
                host.sendOrderedBroadcast(new Intent(PKG + ".PRIMARY_MAIL").setPackage(host.getPackageName())
                        .putExtra("releaseProcess", !webProbe && i == 1)
                        .putExtra("probeProvider", !webProbe && i == 0)
                        .putExtra("loadPage", webProbe && i == 0)
                        .putExtra("pid", pid).addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY
                                | Intent.FLAG_RECEIVER_FOREGROUND), null, new BroadcastReceiver() {
                    @Override public void onReceive(Context owner, Intent received) {
                        events.offer("activity-mail/" + getResultCode());
                    }
                }, new Handler(Looper.getMainLooper()), 42, null, null);
                String result = events.poll(6, TimeUnit.SECONDS);
                require("activity-mail/54".equals(result), "NC1 Activity receiver " + result);
                if (!webProbe && i == 0) {
                    String first = provider.poll(8, TimeUnit.SECONDS);
                    require(first != null && first.startsWith(pid + "/"), "initial panel provider " + first);
                    if (lateProvider) require(first.equals(pid + worker), "replaced early worker " + first);
                    worker = first.substring(first.indexOf('/'));
                    trace.append("panel-provider/").append(first).append(' ');
                    checkObservedProvider(observedProviders, workerChanges, first, 1);
                    checkObserverIsolation(observedProviders, session);
                    if (!emptyWorker) checkReverseProvider(reverse, first);
                }
                if (webProbe && i == 0) {
                    require(pid.equals(visual.poll(12, TimeUnit.SECONDS)), "no guest WebView visual callback");
                    trace.append("guest-webview-visual/").append(pid).append(' ');
                }
                trace.append(result).append(' ');
            }
            if (!webProbe) {
                require(Integer.valueOf(0).equals(previous.poll()), "unexpected restored panel");
                android.app.Activity cover = waitForMonitorWithTimeout(monitor, 8000);
                require(cover != null, "missing result cover");
                try {
                    long until = SystemClock.elapsedRealtime() + 8000;
                    while (panelOwner(session, "default", slot, false) == pid
                            && SystemClock.elapsedRealtime() < until) SystemClock.sleep(50);
                    require(panelOwner(session, "default", slot, false) == 0, "panel did not exit");
                } finally {
                    runOnMainSync(() -> {
                        cover.setResult(android.app.Activity.RESULT_OK, new Intent("panel-result"));
                        cover.finish();
                    });
                }
                Integer restored = ready.poll(15, TimeUnit.SECONDS);
                require(restored != null && restored > 0 && !restored.equals(pid)
                        && pid.equals(previous.poll()), "task lost guest state " + restored);
                require(panelOwner(session, "default", slot, false) == restored
                        && restored.equals(panelService.poll(6, TimeUnit.SECONDS))
                        && restored.equals(panelMail.poll(6, TimeUnit.SECONDS)), "restored components " + restored);
                String again = panelSeries.poll(8, TimeUnit.SECONDS);
                require(expected.equals(again) && panelOwner(session, "default", slot, true) == restored,
                        "restored panel filters " + restored + " " + again);
                notifications.deleteNotificationChannel("fixture." + restored);
                trace.append("restored-panel/").append(restored).append(' ');
                String reply = returned.poll(4, TimeUnit.SECONDS);
                require(("98/-1/panel-result/" + pid + "/" + restored).equals(reply) && returned.isEmpty(),
                        "lost restored result " + reply);
                trace.append("restored-result ");
                String second = provider.poll(8, TimeUnit.SECONDS);
                require((restored + worker).equals(second), "restored panel provider " + second);
                trace.append("restored-provider/").append(second).append(' ');
                checkObservedProvider(observedProviders, workerChanges, second, 2);
                require(observedProviders.poll(500, TimeUnit.MILLISECONDS) == null, "observer survived unregister");
                if (!emptyWorker) checkReverseProvider(reverse, second);
            }
        } finally {
            host.unregisterReceiver(listener);
        }
    }

    private void checkObserverIsolation(BlockingQueue<String> reports, String session) throws InterruptedException {
        // A second fixture session/profile in this UID must not notify the
        // existing subscription, even when its authority and paths coincide.
        android.net.Uri root = android.net.Uri.parse("content://com.xrdroid.fixture.primary/watch/foreign");
        java.util.ArrayList<android.net.Uri> batch = new java.util.ArrayList<>(java.util.Arrays.asList(
                android.net.Uri.withAppendedPath(root, "b"), android.net.Uri.withAppendedPath(root, "a")));
        for (String suffix : new String[]{"default/" + session + "-old", "p1/" + session}) {
            host.sendBroadcast(new Intent(host.getPackageName() + ".PRIVATE_CHANGE/" + PKG + "/" + suffix)
                    .setPackage(host.getPackageName()).addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY)
                    .putExtra("pid", android.os.Process.myPid()).putExtra("user", 0)
                    .putExtra("flags", ContentResolver.NOTIFY_UPDATE).putParcelableArrayListExtra("uris", batch));
        }
        require(reports.poll(250, TimeUnit.MILLISECONDS) == null, "cross-session observer");
        trace.append("observer-isolated ");
    }

    private void checkObservedProvider(BlockingQueue<String> reports, BlockingQueue<String> reverse,
                                       String service, int count) throws InterruptedException {
        String actual = reports.poll(5, TimeUnit.SECONDS);
        String pair = service.substring(0, service.lastIndexOf('/'));
        require((pair + "/" + count).equals(actual),
                "panel observer " + count + " got " + actual);
        trace.append("panel-observer/").append(actual).append(' ');
        String changed = reverse.poll(5, TimeUnit.SECONDS);
        require(pair.equals(changed), "worker notification " + count + " got " + changed);
        trace.append("worker-notify/").append(changed).append(' ');
    }

    private void checkReverseProvider(BlockingQueue<String> reverse, String service) throws InterruptedException {
        String actual = reverse.poll(6, TimeUnit.SECONDS);
        require(service.substring(0, service.lastIndexOf('/')).equals(actual), "worker provider " + actual);
        trace.append("worker-provider/").append(actual).append(' ');
    }

    private boolean guestPublished() throws Exception {
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrStubRuntime");
        return (Boolean) call(runtime, "usesFrameworkPublication", new Class<?>[0]);
    }

    private Object primaryProvider() throws Exception {
        Class<?> type = Class.forName("android.app.ActivityThread");
        Object thread = call(type, "currentActivityThread", new Class<?>[0]);
        java.lang.reflect.Field providers = type.getDeclaredField("mLocalProvidersByName");
        providers.setAccessible(true);
        java.lang.reflect.Field lock = type.getDeclaredField("mProviderMap");
        lock.setAccessible(true);
        synchronized (lock.get(thread)) {
            Object named = ((java.util.Map<?, ?>) providers.get(thread)).get(
                    new ComponentName(PKG, PKG + ".Bootstrap$Primary"));
            for (String index : new String[]{"mLocalProviders", "mProviderMap"}) {
                java.lang.reflect.Field field = type.getDeclaredField(index);
                field.setAccessible(true);
                Object found = null;
                for (Object row : ((java.util.Map<?, ?>) field.get(thread)).values()) {
                    java.lang.reflect.Field local = row.getClass().getDeclaredField("mLocalProvider");
                    local.setAccessible(true);
                    Object provider = local.get(row);
                    if (provider != null && (PKG + ".Bootstrap$Primary").equals(provider.getClass().getName())) {
                        require(found == null || found == row, "duplicate provider in " + index);
                        found = row;
                    }
                }
                require(named == found, "inconsistent provider in " + index);
            }
            return named;
        }
    }

    private void checkProviderPublication(Object record) throws Exception {
        java.lang.reflect.Field field = record.getClass().getDeclaredField("mHolder");
        field.setAccessible(true);
        Object registered = field.get(record);
        String key = "com.xrdroid.venture.PROVIDERS";
        Class<?> providers = host.getClassLoader().loadClass("com.xrdroid.venture.XrProcessProviders");
        Class<?>[] signature = {Intent.class, String.class, boolean.class};
        Intent route = new Intent();
        call(providers, "attach", signature, route, "unrelated-session", true);
        call(providers, "attach", signature, route, "unrelated-session", false);
        require(!route.hasExtra(key), "provider published to unrelated session");
        call(providers, "attach", signature, route, call(routes, "sessionId", new Class<?>[0]), false);
        Object slice = route.getParcelableExtra(key);
        require(slice != null, "missing provider publication");
        java.util.List<?> holders = (java.util.List<?>) slice.getClass().getMethod("getList").invoke(slice);
        require(holders.size() == 1 && holders.get(0) == registered, "provider holder was rebuilt");
        trace.append("framework-holder ");
    }

    private void launchWithReceiverControl(File apk) throws Exception {
        String action = PKG + ".ROLLBACK";
        BroadcastReceiver live = new BroadcastReceiver() {
            @Override public void onReceive(Context owner, Intent message) {
                Bundle extras = getResultExtras(true);
                extras.putInt("hostCalls", extras.getInt("hostCalls") + 1);
            }
        };
        host.registerReceiver(live, new IntentFilter(action), Context.RECEIVER_NOT_EXPORTED);
        try {
            launchFallback(apk);
            BlockingQueue<Bundle> results = new LinkedBlockingQueue<>();
            host.sendOrderedBroadcast(new Intent(action).setPackage(host.getPackageName())
                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND),
                    null, new BroadcastReceiver() {
                        @Override public void onReceive(Context owner, Intent message) {
                            results.offer(getResultExtras(true));
                        }
                    }, null, 0, null, new Bundle());
            Bundle result = results.poll(5, TimeUnit.SECONDS);
            require(result != null && result.getInt("hostCalls") == 1, "missing host rollback control");
            require(!result.getBoolean("failedGuest"), "failed Application still receives broadcasts");
            require(!result.getBoolean("attachedGuest"), "failed attach still receives broadcasts");
            trace.append("rollback-receiver ");
        } finally {
            host.unregisterReceiver(live);
        }
    }

    private void checkBoundTarget(File apk) throws Exception {
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Class<?> s = String.class;
        Class<?>[] signature = {s,s,s,s,s,s,s,s,s,s,s,s};
        File other = new File(host.getCacheDir(), "second-image");
        String previous = android.system.Os.getenv("LD_LIBRARY_PATH");
        Class<?> layoutType = host.getClassLoader().loadClass("com.xrdroid.venture.XrGuestLayout");
        Object layout = call(layoutType, "resolve", new Class<?>[]{Context.class, s, File.class, s},
                host, PKG, new File(host.getFilesDir(), "xrdroid/" + PKG), "default");
        Object[] original = {PKG, apk.getPath(), new File(host.getCacheDir(), "fixture-libs").getPath(),
                PKG + ".Bootstrap", null, host.getPackageName(), host.getApplicationInfo().dataDir,
                "default", null, null, null, null};
        int index = 4;
        for (String name : new String[]{"dataRoot", "deviceRoot", "externalFilesRoot",
                "externalCacheRoot", "obbRoot"}) {
            java.lang.reflect.Field field = layoutType.getDeclaredField(name);
            field.setAccessible(true);
            File path = (File) field.get(layout);
            original[index] = path == null ? "" : path.getPath();
            index = index == 4 ? 8 : index + 1;
        }
        require((boolean) call(runtime, "configureEngineTarget", signature, original),
                "bound worker rejected identical target");
        for (int i = 0; i < original.length; ++i) {
            Object[] changed = original.clone();
            changed[i] = i == 4 ? other.getPath() : original[i] + ".other";
            require(!(boolean) call(runtime, "configureEngineTarget", signature, changed),
                    "bound worker accepted changed target field " + i);
        }
        require(!other.exists(), "rejected target created storage");
        require(java.util.Objects.equals(previous, android.system.Os.getenv("LD_LIBRARY_PATH")),
                "bound worker changed library path");
        trace.append("bound-target/12 ");
    }

    private Object packageOwner() throws Exception {
        FutureTask<Object> task = new FutureTask<>(() -> {
            Class<?> type = Class.forName("android.app.ActivityThread");
            Object thread = call(type, "currentActivityThread", new Class<?>[0]);
            java.lang.reflect.Field field = type.getDeclaredField("mPackages");
            field.setAccessible(true);
            java.lang.reflect.Field lock = type.getDeclaredField("mResourcesManager");
            lock.setAccessible(true);
            synchronized (lock.get(thread)) {
                Object ref = ((java.util.Map<?, ?>) field.get(thread)).get(PKG);
                return ref == null ? null : ((java.lang.ref.Reference<?>) ref).get();
            }
        });
        runOnMainSync(task);
        return task.get();
    }

    private void checkPanelCleanup() throws Exception {
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrStubRuntime");
        require(Boolean.FALSE.equals(call(runtime, "inPanelProcess", new Class<?>[0])),
                "failed panel still claims the process");
        java.lang.reflect.Field owner = android.app.Application.class.getDeclaredField("mLoadedApk");
        owner.setAccessible(true);
        Object loaded = owner.get(host);
        java.lang.reflect.Field field = loaded.getClass().getDeclaredField("mReceivers");
        field.setAccessible(true);
        java.util.Map<?, ?> receivers = (java.util.Map<?, ?>) field.get(loaded);
        synchronized (receivers) {
            for (Object map : receivers.values())
                for (Object receiver : ((java.util.Map<?, ?>) map).keySet())
                    require(!receiver.getClass().getName().startsWith(routes.getName() + "$"),
                            "failed panel retained host receiver " + receiver.getClass().getName());
        }
        trace.append("rollback-panel-mail ");
    }

    // Query the actual IPackageManager endpoints, below PackageManager's client cache.
    private void checkPackageReplies(Object process, Object local, android.content.pm.ApplicationInfo live) throws Exception {
        Class<?> api = Class.forName("android.content.pm.IPackageManager");
        Method lookup = api.getMethod("getPackageInfo", String.class, long.class, int.class);
        int user = (Integer) call(android.os.UserHandle.class, "myUserId", new Class<?>[0]);
        for (Object source : new Object[]{process, local}) {
            long flags = android.content.pm.PackageManager.GET_SERVICES;
            android.content.pm.PackageInfo first = (android.content.pm.PackageInfo)
                    lookup.invoke(source, PKG, flags, user);
            String service = first.services[0].name;
            String data = first.applicationInfo.dataDir;
            require(live.dataDir.equals(data) && live.uid == first.applicationInfo.uid
                    && live.dataDir.equals(first.services[0].applicationInfo.dataDir),
                    "package reply lost live owner " + data);
            first.services[0].name = "changed";
            first.applicationInfo.dataDir = "changed";
            for (Object target : new Object[]{process, local}) {
                android.content.pm.PackageInfo next = (android.content.pm.PackageInfo)
                        lookup.invoke(target, PKG, flags, user);
                require(first != next && service.equals(next.services[0].name)
                        && data.equals(next.applicationInfo.dataDir), "mutable archive reply "
                        + (source == process ? "process" : "local") + " -> " + (target == process ? "process" : "local")
                        + " shared=" + (first == next) + " service=" + service + "/" + next.services[0].name
                        + " data=" + data + "/" + next.applicationInfo.dataDir);
            }
        }
        trace.append("isolated-package-replies ");
        for (Object endpoint : new Object[]{process, local}) {
            checkComponentReplies(api, endpoint, live, user);
            checkPrivateLists(api, endpoint, user);
            checkIntentResolution(api, endpoint, user);
        }
        checkWarmArchive(live);
        trace.append("archive-resolve-intent warm-archive ");
        trace.append("archive-query-lists archive-uid ");
        trace.append("component-replies ");
        checkPackageTransactions(api, process, user);
    }

    private void checkIntentResolution(Class<?> api, Object endpoint, int user) throws Exception {
        Method resolve = api.getMethod("resolveIntent", Intent.class, String.class, long.class, int.class);
        Intent alias = new Intent(PKG + ".SHOW_ALIAS").setPackage(PKG);
        android.content.pm.ResolveInfo match = (android.content.pm.ResolveInfo)
                resolve.invoke(endpoint, alias, null, 0L, user);
        require(match != null && PKG.equals(match.resolvePackageName) && match.activityInfo != null
                && (PKG + ".Probe$FirstMail").equals(match.activityInfo.name)
                && (PKG + ".Probe$MetadataTarget").equals(match.activityInfo.targetActivity),
                "missing archive alias");
        for (String name : new String[]{".Entry$Detail", ".Bootstrap$Last", ".Probe"}) {
            Intent request = new Intent().setClassName(PKG, PKG + name);
            match = (android.content.pm.ResolveInfo) resolve.invoke(endpoint, request, null, 0L, user);
            require(match != null && PKG.equals(match.resolvePackageName), "no result for " + name);
            android.content.pm.ComponentInfo row = name.startsWith(".Entry") ? match.activityInfo
                    : name.startsWith(".Bootstrap") ? match.providerInfo : match.serviceInfo;
            require(row != null && (PKG + name).equals(row.name), "wrong resolveIntent type " + name);
        }
    }

    private void checkWarmArchive(android.content.pm.ApplicationInfo live) throws Exception {
        Class<?> packages = host.getClassLoader().loadClass("com.xrdroid.venture.XrArchivePackages");
        Method lookup = packages.getDeclaredMethod("warmActivity", android.content.pm.ApplicationInfo.class, String.class);
        lookup.setAccessible(true);
        String alias = PKG + ".Probe$FirstMail";
        android.content.pm.ActivityInfo first = (android.content.pm.ActivityInfo) lookup.invoke(null, live, alias);
        require(first != null, "bound archive missing");
        first.applicationInfo.dataDir = "modified";
        android.content.pm.ActivityInfo second = (android.content.pm.ActivityInfo) lookup.invoke(null, live, alias);
        require(second != null && live.dataDir.equals(second.applicationInfo.dataDir)
                && (PKG + ".Probe$MetadataTarget").equals(second.targetActivity), "warm metadata leaked");
        android.content.pm.ApplicationInfo foreign = new android.content.pm.ApplicationInfo(live);
        foreign.sourceDir += ".other";
        require(lookup.invoke(null, foreign, alias) == null, "accepted different APK");
        foreign.sourceDir = live.sourceDir;
        foreign.dataDir += ".other";
        require(lookup.invoke(null, foreign, alias) == null, "accepted different data owner");
    }

    private void checkPrivateLists(Class<?> api, Object endpoint, int user) throws Exception {
        for (boolean services : new boolean[]{true, false}) {
            String name = services ? "queryIntentServices" : "queryIntentReceivers";
            Method query = api.getMethod(name, Intent.class, String.class, long.class, int.class);
            Intent request = new Intent(PKG + (services ? ".SERVICE_QUERY" : ".CHAIN")).setPackage(PKG);
            String[] expected = services ? new String[]{"Primary", "Sibling"} : new String[]{"Mail", "FirstMail"};
            for (int pass = 0; pass < 4; ++pass) {
                if (pass == 1) request.setClassName(PKG, PKG + ".Probe$" + expected[1]);
                if (pass == 2) request.setAction(PKG + ".NO_MATCH");
                if (pass == 3) request.setAction(null);
                Object slice = query.invoke(endpoint, request, null, 0L, user);
                require(slice != null, name + " missing slice");
                java.util.List<?> list = (java.util.List<?>) slice.getClass().getMethod("getList").invoke(slice);
                require(list.size() == (pass == 0 ? 2 : pass == 2 ? 0 : 1),
                        name + " pass=" + pass + " count=" + list.size());
                for (int i = 0; i < list.size(); ++i) {
                    android.content.pm.ResolveInfo result = (android.content.pm.ResolveInfo) list.get(i);
                    android.content.pm.ComponentInfo entry = services ? result.serviceInfo : result.activityInfo;
                    require(PKG.equals(result.resolvePackageName) && entry != null
                            && (PKG + ".Probe$" + expected[pass == 0 ? i : 1]).equals(entry.name),
                            "wrong archive query row " + result);
                    entry.name = "changed";
                }
            }
        }
        int uid = android.os.Process.myUid();
        require((Integer) api.getMethod("getPackageUid", String.class, long.class, int.class)
                .invoke(endpoint, PKG, 0L, user) == uid, "archive package UID");
        require(PKG.equals(api.getMethod("getNameForUid", int.class).invoke(endpoint, uid)), "UID name");
        String[] packages = (String[]) api.getMethod("getPackagesForUid", int.class).invoke(endpoint, uid);
        require(packages != null && packages.length == 1 && PKG.equals(packages[0]), "UID packages");
    }

    private void checkPackageTransactions(Class<?> api, Object process, int user) throws Exception {
        Class<?> adapter = host.getClassLoader().loadClass("com.xrdroid.venture.XrArchivePackages");
        Class<?> stub = Class.forName(api.getName() + "$Stub");
        Method resolve = api.getMethod("resolveService", Intent.class, String.class, long.class, int.class);
        Intent request = new Intent().setClassName(PKG, PKG + ".Probe");
        for (int i = 0; i < 2; ++i) {
            android.content.pm.ResolveInfo result = (android.content.pm.ResolveInfo)
                    resolve.invoke(process, request, null, 0L, user);
            require(result != null && PKG.equals(result.resolvePackageName)
                    && result.serviceInfo != null && (PKG + ".Probe").equals(result.serviceInfo.name),
                    "archive resolveService missing");
            result.serviceInfo.name = "changed";
        }
        Intent action = new Intent(PKG + ".ONLY").setPackage(PKG);
        android.content.pm.ResolveInfo first = (android.content.pm.ResolveInfo)
                resolve.invoke(process, action, null, 0L, user);
        android.content.pm.PackageInfo archive = (android.content.pm.PackageInfo)
                api.getMethod("getPackageInfo", String.class, long.class, int.class)
                        .invoke(process, PKG, (long) PackageManager.GET_SERVICES, user);
        require(first != null && archive.services[0].name.equals(first.serviceInfo.name),
                "archive action did not resolve first service");
        int[] forwards = {0};
        android.os.Binder token = new android.os.Binder();
        java.util.concurrent.CountDownLatch notified = new java.util.concurrent.CountDownLatch(1);
        java.lang.reflect.Field notifyField = stub.getDeclaredField("TRANSACTION_notifyPackageUse");
        notifyField.setAccessible(true);
        int notify = notifyField.getInt(null);
        java.lang.reflect.Field dexField = stub.getDeclaredField("TRANSACTION_notifyDexLoad");
        dexField.setAccessible(true);
        int dex = dexField.getInt(null);
        java.util.concurrent.BlockingQueue<String> loaders = new java.util.concurrent.LinkedBlockingQueue<>();
        java.util.Map<String, String> contexts = new java.util.LinkedHashMap<>();
        contexts.put("/fixture/a.dex", "PCL[]");
        contexts.put("/fixture/b.dex", "PCL[/fixture/a.dex]");
        final int echo = android.os.IBinder.LAST_CALL_TRANSACTION - 7;
        android.os.Binder delegate = new android.os.Binder() {
            @Override protected boolean onTransact(int code, android.os.Parcel data,
                                                    android.os.Parcel reply, int flags) {
                require(data.dataPosition() == 0, "forwarded parcel cursor");
                data.enforceInterface(api.getName());
                if (code == echo) {
                    require(data.readStrongBinder() == token && data.readInt() == 73, "lost Binder request");
                    reply.writeNoException();
                    reply.writeStrongBinder(token);
                    reply.writeInt(74);
                    return true;
                }
                if (code == dex) {
                    String loader = data.readString();
                    require(flags == android.os.IBinder.FLAG_ONEWAY && reply == null, "dex flags");
                    require(data.readInt() == contexts.size(), "dex map size");
                    for (java.util.Map.Entry<String, String> item : contexts.entrySet())
                        require(item.getKey().equals(data.readString()) && item.getValue().equals(data.readString()),
                                "dex path or context changed");
                    require("arm64".equals(data.readString()) && data.dataAvail() == 0, "dex ISA or trailer");
                    loaders.add(loader);
                    return true;
                }
                if (code == notify) {
                    if (flags == android.os.IBinder.FLAG_ONEWAY && reply == null
                            && PKG.equals(data.readString()) && data.readInt() == 3) notified.countDown();
                    return true;
                }
                ++forwards[0];
                reply.writeNoException();
                reply.writeInt(forwards[0] <= 2 ? 1 : 0);
                return true;
            }
        };
        Method asInterface = stub.getMethod("asInterface", android.os.IBinder.class);
        Method view = adapter.getDeclaredMethod("processView", Object.class);
        view.setAccessible(true);
        Object endpoint = view.invoke(null, asInterface.invoke(null, delegate));
        Method instant = api.getMethod("isInstantApp", String.class, int.class);
        require(Boolean.FALSE.equals(instant.invoke(endpoint, PKG, user)), "archive reported instant");
        Method activity = api.getMethod("getActivityInfo", ComponentName.class, long.class, int.class);
        activity.invoke(endpoint, new ComponentName(PKG, ".NotDeclared"), 0L, user);
        require(forwards[0] == 0, "handled archive query escaped");
        require(Boolean.TRUE.equals(instant.invoke(endpoint, PKG, user + 1))
                && Boolean.TRUE.equals(instant.invoke(endpoint, "android", user)), "foreign query intercepted");
        activity.invoke(endpoint, new ComponentName(PKG, ".Entry$Detail"), 0L, user + 1);
        require(forwards[0] == 3, "delegate call count " + forwards[0]);
        resolve.invoke(endpoint, request, null, 0L, user + 1);
        resolve.invoke(endpoint, new Intent("system.action"), null, 0L, user);
        resolve.invoke(endpoint, new Intent(request).setPackage("android"), null, 0L, user);
        require(forwards[0] == 6, "service resolution escaped scope");
        for (String query : new String[]{"queryIntentServices", "queryIntentReceivers"}) {
            Method lookup = api.getMethod(query, Intent.class, String.class, long.class, int.class);
            lookup.invoke(endpoint, new Intent("system.action"), null, 0L, user);
            lookup.invoke(endpoint, action, null, 0L, user + 1);
        }
        Method byName = api.getMethod("getPackageUid", String.class, long.class, int.class);
        byName.invoke(endpoint, PKG, 0L, user + 1);
        byName.invoke(endpoint, "android", 0L, user);
        api.getMethod("getPackagesForUid", int.class).invoke(endpoint, android.os.Process.SYSTEM_UID);
        api.getMethod("getNameForUid", int.class).invoke(endpoint, android.os.Process.SYSTEM_UID);
        require(forwards[0] == 14, "foreign list or UID query intercepted " + forwards[0]);
        Method resolvePage = api.getMethod("resolveIntent", Intent.class, String.class, long.class, int.class);
        for (String name : new String[]{PKG + ".SHARED", PKG + ".PAGE16"}) {
            android.content.pm.ResolveInfo page = (android.content.pm.ResolveInfo)
                    resolvePage.invoke(endpoint, new Intent(name).setPackage(PKG), null, 0L, user);
            require(page != null && (PKG + ".Entry$Instant").equals(page.activityInfo.name),
                    "wrong first indexed activity " + name);
        }
        require(forwards[0] == 14, "indexed activity escaped");
        for (String name : new String[]{Intent.ACTION_MAIN, PKG + ".PAGE17", PKG + ".UNKNOWN"}) {
            int before = forwards[0];
            Object page = resolvePage.invoke(endpoint, new Intent(name).setPackage(PKG), null, 0L, user);
            require(page == null && forwards[0] == before + 1, "missing activity delegation " + name);
        }
        trace.append("archive-action-order ");
        android.os.IBinder binder = ((android.os.IInterface) endpoint).asBinder();
        android.os.Parcel in = android.os.Parcel.obtain(), out = android.os.Parcel.obtain();
        try {
            in.writeInterfaceToken(api.getName());
            in.writeStrongBinder(token);
            in.writeInt(73);
            require(binder.transact(echo, in, out, 0), "missing private echo reply");
            out.readException();
            require(out.readStrongBinder() == token && out.readInt() == 74, "lost Binder reply");
        } finally {
            in.recycle();
            out.recycle();
        }
        api.getMethod("notifyPackageUse", String.class, int.class).invoke(endpoint, PKG, 3);
        require(notified.await(2, java.util.concurrent.TimeUnit.SECONDS), "oneway lost flags or payload");
        Method report = api.getMethod("notifyDexLoad", String.class, java.util.Map.class, String.class);
        for (String caller : new String[]{PKG, "android", PKG}) {
            report.invoke(endpoint, caller, contexts, "arm64");
            String actual = loaders.poll(2, java.util.concurrent.TimeUnit.SECONDS);
            String expected = PKG.equals(caller) ? host.getPackageName() : caller;
            require(expected.equals(actual), "dex loader " + actual + " expected " + expected);
        }
        trace.append("package-rewrite ");
        trace.append("package-binder-echo package-oneway ");
        trace.append("archive-resolve-service ");
        trace.append("package-transactions ");
    }

    private void checkComponentReplies(Class<?> api, Object endpoint,
                                       android.content.pm.ApplicationInfo live, int user) throws Exception {
        String[][] cases = {
            {"getActivityInfo", ".Entry$Detail"},
            {"getActivityInfo", ".Probe$FirstMail"},
            {"getReceiverInfo", ".Entry$PanelMail"},
            {"getServiceInfo", ".Probe"},
            {"getProviderInfo", ".Bootstrap$Last"}
        };
        for (String[] item : cases) {
            Method lookup = api.getMethod(item[0], ComponentName.class, long.class, int.class);
            String expected = PKG + item[1];
            for (String name : new String[]{expected, item[1]}) {
                android.content.pm.ComponentInfo result = (android.content.pm.ComponentInfo)
                        lookup.invoke(endpoint, new ComponentName(PKG, name), 0L, user);
                require(result != null && expected.equals(result.name) && PKG.equals(result.packageName)
                        && result.applicationInfo.uid == live.uid && live.dataDir.equals(result.applicationInfo.dataDir),
                        "missing archive " + item[0] + " " + name);
                if (name.endsWith("$FirstMail"))
                    require((PKG + ".Probe$MetadataTarget").equals(((android.content.pm.ActivityInfo) result).targetActivity),
                            "lost alias target");
                result.name = "changed";
                result.applicationInfo.dataDir = "changed";
            }
            require(lookup.invoke(endpoint, new ComponentName(PKG, ".NotDeclared"), 0L, user) == null,
                    "unexpected component " + item[0]);
        }
        Method resolve = api.getMethod("resolveContentProvider", String.class, long.class, int.class);
        android.content.pm.ProviderInfo alias = (android.content.pm.ProviderInfo)
                resolve.invoke(endpoint, PKG + ".alias", 0L, user);
        require(alias != null && (PKG + ".Bootstrap$Last").equals(alias.name)
                && live.dataDir.equals(alias.applicationInfo.dataDir), "wrong provider alias owner");
        require(resolve.invoke(endpoint, PKG + ".alia", 0L, user) == null, "partial authority matched");
        require(resolve.invoke(endpoint, PKG + ".disabled", 0L, user) == null, "disabled provider visible");
        long disabled = android.content.pm.PackageManager.MATCH_DISABLED_COMPONENTS;
        android.content.pm.ProviderInfo hidden = (android.content.pm.ProviderInfo)
                resolve.invoke(endpoint, PKG + ".disabled", disabled, user);
        require(hidden != null && !hidden.enabled, "disabled provider not available on request");
    }

    private void checkComponentState(PackageManager guest) throws Exception {
        ComponentName target = new ComponentName(PKG, PKG + ".Entry$PanelMail");
        for (PackageManager pm : new PackageManager[]{host.getPackageManager(), guest}) {
            require(pm.getComponentEnabledSetting(target) == PackageManager.COMPONENT_ENABLED_STATE_DEFAULT,
                    "unexpected starting component override");
            pm.setComponentEnabledSetting(target, PackageManager.COMPONENT_ENABLED_STATE_DISABLED,
                    PackageManager.DONT_KILL_APP);
            require(pm.getComponentEnabledSetting(target) == PackageManager.COMPONENT_ENABLED_STATE_DEFAULT
                    && pm.getReceiverInfo(target, 0).enabled, "private component state escaped its default");
        }
        trace.append("private-component-default ");
    }

    private void launchFallback(File apk) throws Exception {
        if (panelRollback) {
            Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
            require(Integer.valueOf(1).equals(call(app, "nativeAllocateActIdx",
                    new Class[]{String.class, String.class}, PKG, "default")), "panel reservation failed");
        }
        publishFixture();
        String base = "com.sanbuff.stub.StubActivity" + (panelRollback ? "Act1" : "");
        String key = "com.xrdroid.fixture.resumed";
        System.clearProperty(key);
        System.clearProperty("com.xrdroid.fixture.cross");
        Thread main = Looper.getMainLooper().getThread();
        ClassLoader before = main.getContextClassLoader();
        Object initialPackage = packageOwner();
        Class<?> at = Class.forName("android.app.ActivityThread");
        Object initialManager = call(at, "getPackageManager", new Class<?>[0]);
        require(initialManager.getClass().getName().equals("android.content.pm.IPackageManager$Stub$Proxy")
                && !(((android.os.IInterface) initialManager).asBinder() instanceof android.os.Binder),
                "NC1 did not install the process package manager");
        java.lang.reflect.Field member = Class.forName("android.app.ApplicationPackageManager")
                .getDeclaredField("mPM");
        member.setAccessible(true);
        require(member.get(host.getPackageManager()) == initialManager, "NC1 package endpoints differ");
        trace.append("nc1-packages ");
        checkPackageRecovery(at, initialManager, member);
        require(!guestPublished(), "guest active before launch");
        require(primaryProvider() == null, "dirty provider baseline");
        System.setProperty(PKG + ".replaceLoader", "true");
        if (displaced) System.setProperty(PKG + ".displaced", "true");
        if (rollbackProbe) System.setProperty("com.xrdroid.fixture.failCreate", "true");
        System.setProperty(PKG + ".probeAttachAlias", "pending");
        if (constructorRollback) System.setProperty(PKG + ".failConstructor", "true");
        File libs = new File(host.getCacheDir(), "fixture-libs");
        require(libs.isDirectory() || libs.mkdirs(), "fixture native directory");
        host.startActivity(new Intent().setClassName(host, base).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                .putExtra("TARGET_NATIVE_DIR", libs.getAbsolutePath())
                .putExtra("TARGET_PACKAGE", PKG).putExtra("TARGET_CLASS", PKG+".Entry")
                .putExtra("TARGET_APK", apk.getPath()).putExtra("TARGET_APP_CLASS", PKG+".Bootstrap")
                .putExtra("TARGET_PANEL", true).putExtra("TARGET_PROFILE", "default"));
        long deadline = SystemClock.elapsedRealtime() + 10000;
        Object delegate = null;
        Class<?> taskManager = Class.forName("android.app.ActivityTaskManager");
        Object taskDelegate = null;
        while (SystemClock.elapsedRealtime() < deadline) {
            if ("detail".equals(System.getProperty("com.xrdroid.fixture.cross"))) {
                if (delegate == null) {
                    delegate = decorateManager(android.app.ActivityManager.class, "XrActivityManager");
                    taskDelegate = decorateManager(taskManager, "XrActivityLaunch");
                }
                checkBackgroundResults();
            }
            String state = System.getProperty(key);
            if (state != null) {
                String startup = System.getProperty(PKG + ".localStartup");
                require(constructorRollback ? startup == null : "miss".equals(startup), "local startup provider " + startup);
                String constructor = System.getProperty(PKG + ".constructorAlias");
                require("reserved".equals(constructor), "constructor alias " + constructor);
                trace.append("constructor-reserved ");
                if (!constructorRollback) trace.append("nonblocking-attach ");
                if (rollbackProbe) {
                    String expectedState = constructorRollback ? "throwing-constructor"
                            : displaced ? "displaced" : "throwing-onCreate";
                    require(expectedState.equals(state), "rollback setup failed " + state);
                    runOnMainSync(() -> {});
                    require(main.getContextClassLoader() == before, "guest loader retained on failure");
                    Class<?> thread = Class.forName("android.app.ActivityThread");
                    require(call(thread, "currentApplication", new Class<?>[0]) == host,
                            "failed guest still owns ActivityThread");
                    require(expectedState.equals(System.getProperty(key)), "failed guest resumed");
                    require(call(at, "getPackageManager", new Class<?>[0]) == initialManager,
                            "archive manager retained after failure");
                    try {
                        host.getPackageManager().getPackageInfo(PKG, 0);
                        throw new AssertionError("failed guest retained in package cache");
                    } catch (android.content.pm.PackageManager.NameNotFoundException expected) {}
                    require(primaryProvider() == null, "failed guest retained in mLocalProvidersByName");
                    if (displaced) {
                        java.lang.reflect.Field loaded = android.app.Application.class.getDeclaredField("mLoadedApk");
                        loaded.setAccessible(true);
                        require(packageOwner() == loaded.get(host), "newer package cache entry was lost");
                        trace.append("replacement-retained ");
                    } else require(packageOwner() == initialPackage, "failed LoadedApk retained in mPackages");
                    trace.append("rollback-loaded-apk ");
                    require(!guestPublished(), "failed guest still published to ActivityManager");
                    Class<?> providers = host.getClassLoader().loadClass("com.xrdroid.venture.XrProcessProviders");
                    require((constructorRollback ? "pending" : "reserved").equals(System.getProperty(PKG + ".probeAttachAlias"))
                            && Boolean.FALSE.equals(call(providers, "ownsAuthority",
                                new Class<?>[]{String.class, String.class}, PKG, PKG + ".alias")),
                            "failed Application did not release its worker alias");
                    trace.append("rollback-alias ");
                    if (panelRollback) checkPanelCleanup();
                    checkBoundTarget(apk);
                    trace.append("rollback-loader rollback-app rollback-packages rollback-provider rollback-manager ");
                    return;
                }
                require("ready".equals(state), "Activity round trip failed " + state);
                require(delegate != null && delegate == call(android.app.ActivityManager.class,
                        "getService", new Class<?>[0]), "nested ActivityManager observer after relaunch");
                trace.append("single-iam-observer ");
                require(taskDelegate != null && taskDelegate == call(taskManager, "getService", new Class<?>[0]),
                        "nested ActivityTaskManager adapter after relaunch");
                trace.append("single-atm-adapter ");
                String ownerState = System.clearProperty(PKG + ".activityOwner");
                require(ownerState != null && ownerState.startsWith("shared/"),
                        "Activity metadata owner mismatch " + ownerState);
                trace.append("activity-app-info ");
                require("reserved".equals(System.clearProperty(PKG + ".probeAttachAlias")),
                        "alias was not reserved during Application attachment");
                trace.append("attach-alias-reserved ");
                Object current = call(at, "currentApplication", new Class<?>[0]);
                java.lang.reflect.Field owner = android.app.Application.class.getDeclaredField("mLoadedApk");
                owner.setAccessible(true);
                Object cached = packageOwner();
                require(cached != null && cached == owner.get(current), "mPackages lost ready Application");
                trace.append("ready-loaded-apk ");
                android.app.Application application = (android.app.Application) current;
                checkPackageReplies(initialManager, member.get(application.getPackageManager()), application.getApplicationInfo());
                checkComponentState(application.getPackageManager());
                require(call(at, "getPackageManager", new Class<?>[0]) == initialManager,
                        "Application creation replaced the NC1 manager");
                try (ContentProviderClient client = host.getContentResolver()
                        .acquireUnstableContentProviderClient("com.xrdroid.fixture.first")) {
                    require(client == null, "unavailable worker resolved outside guest");
                }
                try (ContentProviderClient client = host.getContentResolver()
                        .acquireUnstableContentProviderClient("com.xrdroid.fixture.alias")) {
                    require(client == null, "exported worker alias resolved outside guest");
                    trace.append("worker-alias-reserved ");
                }
                try (ContentProviderClient client = host.getContentResolver()
                        .acquireUnstableContentProviderClient("com.xrdroid.fixture.primary")) {
                    require(client != null, "live guest provider lost");
                }
                trace.append("private-authority ");
                checkWidgetRoutes();
                waitForIdleSync();
                SystemClock.sleep(500);
                require("ready".equals(System.getProperty(key)), "lost root " + System.getProperty(key));
                Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
                Method dispatch = app.getDeclaredMethod("nativeExc", int.class, Object.class,
                        Object.class, Object.class);
                dispatch.setAccessible(true);
                java.util.concurrent.FutureTask<Void> replay = new java.util.concurrent.FutureTask<>(() -> {
                    dispatch.invoke(null, 13, 44, -1, new Intent("start"));
                    dispatch.invoke(null, 13, 1741, -1, new Intent("unknown"));
                    checkResultClaims(app, dispatch);
                    return null;
                });
                runOnMainSync(replay);
                replay.get();
                waitForIdleSync();
                String claims = System.getProperty("com.xrdroid.fixture.claims");
                require("P81 P83 P85 P87 A80 A82 A84 A86 A88 ".equals(claims), "queued claims " + claims);
                require("ready".equals(System.getProperty(key)), "unclaimed callback " + System.getProperty(key));
                checkResultRecovery(dispatch, false);
                checkRejectedStub(dispatch);
                require((PKG + ".Bootstrap$GuestLoader").equals(main.getContextClassLoader().getClass().getName()),
                        "successful Application lost its chosen loader");
                trace.append("guest-loader ");
                require(guestPublished(), "successful guest lost ActivityManager routing");
                checkBoundTarget(apk);
                Object primary = primaryProvider();
                require(primary != null, "successful guest lost its provider");
                checkProviderPublication(primary);
                Intent worker = new Intent(PKG + ".PROVIDER").setClassName(PKG, PKG + ".Probe")
                        .putExtra("providerOwner", android.os.Process.myPid()).putExtra("receiver", endpoint());
                if (providerProbe) {
                    String keyName = PKG + ".providerRollback";
                    System.setProperty(keyName, "pending");
                    try {
                        launch(worker);
                        long until = SystemClock.elapsedRealtime() + 8000;
                        while ("pending".equals(System.getProperty(keyName))
                                && SystemClock.elapsedRealtime() < until) SystemClock.sleep(40);
                        String stateAfter = System.getProperty(keyName);
                        require("removed".equals(stateAfter), "remote rollback " + stateAfter);
                        require(primaryProvider() == primary, "remote failure changed primary");
                        require(events.poll(150, TimeUnit.MILLISECONDS) == null, "failed worker ran service");
                        trace.append("remote-rollback ");
                        return;
                    } finally {
                        System.clearProperty(keyName);
                    }
                }
                launch(worker);
                String instance = expect("provider-owner", null);
                require(Boolean.TRUE.equals(call(routes, "stopService", new Class[]{Context.class, Intent.class},
                        host, worker)), "provider worker stop rejected");
                expect("destroy", instance);
                require(primaryProvider() == primary, "remote stop changed local provider");
                if (!providerProbe) {
                    checkRecreatedToken(dispatch);
                    checkReleasedCaller(dispatch);
                }
                trace.append("launch-reentry launch-rollback fallback-resumed single-top detail-result instant-result replay-rejected shared-claims ");
                return;
            }
            SystemClock.sleep(80);
        }
        throw new AssertionError("Activity round trip timed out " + System.getProperty(key));
    }

    private static void collectText(android.view.View view, StringBuilder out) {
        if (view instanceof android.widget.TextView)
            out.append(((android.widget.TextView) view).getText()).append('\n');
        if (view instanceof android.view.ViewGroup) {
            android.view.ViewGroup group = (android.view.ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); ++i) collectText(group.getChildAt(i), out);
        }
    }

    private void checkProfileScreen(String id, File apk, String... expected) {
        Intent intent = new Intent().setClassName(host, "com.vdesk.DeviceProfileEditActivity")
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra("id", id)
                .putExtra("apk", apk.getPath());
        android.app.Activity activity = startActivitySync(intent);
        try {
            StringBuilder text = new StringBuilder();
            long end = SystemClock.elapsedRealtime() + 5000;
            do {
                runOnMainSync(() -> {
                    text.setLength(0);
                    collectText(activity.getWindow().getDecorView(), text);
                });
                if (text.indexOf("正在检查安装包") < 0) break;
                SystemClock.sleep(20);
            } while (SystemClock.elapsedRealtime() < end);
            for (String value : expected)
                require(text.indexOf(value) >= 0, "missing profile field " + value + " in " + text);
            trace.append("profile-").append(id).append(' ');
        } finally {
            runOnMainSync(activity::finish);
            waitForIdleSync();
        }
    }

    private void selectProfile(File apk, String from, int index, boolean route) throws Exception {
        Intent intent = new Intent().setClassName(host, "com.vdesk.DeviceProfileEditActivity")
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra("id", from)
                .putExtra("apk", apk.getPath());
        android.app.Activity activity = startActivitySync(intent);
        try {
            android.view.View root = activity.getWindow().getDecorView();
            android.widget.Spinner spinner = root.findViewWithTag("profile-choices");
            android.view.View save = root.findViewWithTag("profile-save");
            require(spinner != null && spinner.getCount() == 10 && save != null, "profile picker missing");
            android.widget.CheckBox renderer = root.findViewWithTag("webview-route");
            require(renderer != null && !renderer.isChecked(), "unexpected default renderer");
            runOnMainSync(() -> {
                spinner.setSelection(index);
                renderer.setChecked(route);
            });
            // Spinner selection is delivered on a later layout pass. An idle
            // message queue alone does not imply the button has been enabled.
            boolean[] clicked = {false};
            long end = SystemClock.elapsedRealtime() + 5000;
            do {
                runOnMainSync(() -> {
                    if (spinner.getSelectedItemPosition() == index && renderer.isChecked() == route
                            && save.isEnabled()) clicked[0] = save.performClick();
                });
                if (!clicked[0]) SystemClock.sleep(30);
            } while (!clicked[0] && SystemClock.elapsedRealtime() < end);
            require(clicked[0], "profile picker did not enable save " + index);
            end = SystemClock.elapsedRealtime() + 5000;
            while (!activity.isFinishing() && SystemClock.elapsedRealtime() < end) SystemClock.sleep(30);
            require(activity.isFinishing(), "profile save failed " + index);
        } finally {
            runOnMainSync(activity::finish);
            waitForIdleSync();
        }
    }

    private void checkProfileSelection() throws Exception {
        File folder = new File(host.getFilesDir(), "xrdroid/fixture.profile");
        require(folder.mkdirs(), "profile fixture collision");
        File apk = new File(folder, "base.apk");
        File config = new File(folder, "xr-config.json");
        Class<?> factory = host.getClassLoader().loadClass("com.xrdroid.venture.XrComponentFactory");
        java.lang.reflect.Method reader = factory.getDeclaredMethod("deviceProfileId", File.class);
        reader.setAccessible(true);
        try {
            try (java.util.zip.ZipOutputStream zip = new java.util.zip.ZipOutputStream(new FileOutputStream(apk))) {
                zip.putNextEntry(new java.util.zip.ZipEntry("fixture"));
                zip.closeEntry();
            }
            java.nio.file.Files.write(config.toPath(), "{\"quotaDataMb\":81}".getBytes("UTF-8"));
            String previous = "default";
            for (int i : new int[]{1, 2, 3, 4, 5, 6, 7, 8, 9, 0}) {
                selectProfile(apk, previous, i, false);
                previous = i == 0 ? "default" : "p" + i;
                require(previous.equals(reader.invoke(null, folder)), "launch profile mismatch");
                String raw = new String(java.nio.file.Files.readAllBytes(config.toPath()), "UTF-8");
                require(new org.json.JSONObject(raw).getInt("quotaDataMb") == 81, "other config lost");
            }
            java.nio.file.Files.write(config.toPath(), new byte[]{123});
            try {
                factory.getMethod("saveDeviceProfile", Context.class, String.class, String.class, boolean.class)
                        .invoke(null, host, apk.getPath(), "p3", false);
                throw new AssertionError("invalid config overwritten");
            } catch (java.lang.reflect.InvocationTargetException expected) {
                require(expected.getCause() instanceof java.io.IOException && config.length() == 1,
                        "invalid config not preserved");
            }
            trace.append("profile-picker-all-10 ");
        } finally {
            config.delete();
            apk.delete();
            folder.delete();
        }
    }

    private void checkProfiles(File guest) throws Exception {
        checkProfileSelection();
        checkProfileScreen("default", guest, "系统原生", "WebView：不注入", "无网页脚本",
                "安装包未包含独立 WebView 库");
        File local = File.createTempFile("xr-profile-", ".zip", host.getCacheDir());
        try {
            // An inert member must yield a compatibility miss, never a load.
            try (java.util.zip.ZipOutputStream zip =
                    new java.util.zip.ZipOutputStream(new FileOutputStream(local))) {
                zip.putNextEntry(new java.util.zip.ZipEntry(
                        "lib/" + Build.SUPPORTED_ABIS[0] + "/libwebviewchromium.so"));
                zip.write(new byte[32]);
                zip.closeEntry();
            }
            checkProfileScreen("p1", local, "MAR-AL00", "档案包含网页脚本", "内置 WebView 未识别");
        } finally {
            local.delete();
        }
    }

    private void checkServiceLease() throws Exception {
        // Separate fixture pool. No running Service or exit monitor consumes these requests.
        File dir = new File(host.getFilesDir(), "lease-probe");
        require(dir.isDirectory() || dir.mkdir(), "lease probe root");
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Class<?> s = String.class;
        Class<?>[] reserve = {s,s,s,s,s,s,int.class,boolean.class,String[][].class};
        Class<?>[] claim = {s,s,s,s,s,s,int.class};
        Class<?>[] exit = {s,s,s,s,int.class};
        String root = dir.getPath(), session = "fixture-session", name = PKG + ".Probe";
        int pid = android.os.Process.myPid();
        long first = 0x50L + 10 * 0xdc0L, second = first + 0xdc0L;
        if (leaseSeed) {
            require((int) call(runtime, "serviceSlot", reserve, root, session, PKG, "default",
                    PKG, name, 10, true, null) == 1, "seed slot");
            require((boolean) call(runtime, "claimServiceSlot", claim, root, session, PKG, "default",
                    PKG, name, 1), "seed claim");
            trace.append("lease-seed/").append(pid).append(' ');
            return;
        }
        try (RandomAccessFile pool = new RandomAccessFile(new File(dir, "pool.ipc"), "rw")) {
            pool.seek(first + 12);
            int previous = Integer.reverseBytes(pool.readInt());
            require(previous > 0 && previous != pid, "fixture process did not restart");
            require((int) call(runtime, "requestWorkerExit", exit, root, session, PKG,
                    "default", previous) == 0, "dead lease still active");
            require((int) call(runtime, "serviceSlot", reserve, root, session, PKG, "default",
                    PKG, name, 10, true, null) == 1, "dead slot not reclaimed");
            String process = PKG + ":second";
            require((int) call(runtime, "serviceSlot", reserve, root, session, PKG, "default",
                    process, name, 10, true, null) == 2, "second slot");
            require((boolean) call(runtime, "claimServiceSlot", claim, root, session, PKG, "default",
                    process, name, 2), "second claim");
            // Model PID reuse in an unlocked earlier row. Only slot 2 holds a kernel lease.
            pool.seek(first + 12);
            pool.writeInt(Integer.reverseBytes(pid));
            require((int) call(runtime, "requestWorkerExit", exit, root, session, PKG,
                    "default", pid) == -1, "stale PID masked starting worker");
            try (RandomAccessFile stale = new RandomAccessFile(new File(dir, "xr-service-1"), "rw")) {
                stale.writeBytes("old-session");
                stale.writeByte(0);
            }
            pool.seek(second + 0xdbe);
            pool.writeShort(Short.reverseBytes((short) 1));
            require((int) call(runtime, "requestWorkerExit", exit, root, "old-session", PKG,
                    "default", pid) == 0, "stale session accepted");
            pool.seek(second + 0xdbc);
            require(pool.readShort() == 0, "stale request changed live mailbox");
            require((int) call(runtime, "requestWorkerExit", exit, root, session, PKG,
                    "default", pid) == 1, "live exit request lost");
            pool.seek(first + 0xdbc);
            require(pool.readShort() == 0, "dead mailbox was modified");
            pool.seek(second + 0xdbc);
            require(Short.reverseBytes(pool.readShort()) == 1, "live mailbox missing request");
            trace.append("lease-reclaimed/").append(pid).append(" reused-pid session-checked ");
        }
        // Use the single-slot allocator to seed the same Activity pool in this
        // temporary directory. Confirm it as a panel, including the JNI guard
        // which is independent of Java's warm Activity validation.
        int slot = (int) call(runtime, "reserveImmersiveSlot", new Class[]{s,s,s}, root, PKG, "default");
        Class<?>[] confirm = {s,int.class,s,s,s,boolean.class};
        require(slot == 1 && (boolean) call(runtime, "confirmActivitySlot", confirm,
                root, slot, PKG, "default", session, true), "initial panel confirmation");
        require(!(boolean) call(runtime, "confirmActivitySlot", confirm,
                root, slot, PKG, "default", session + "-other", true), "live panel was reassigned");
        require((boolean) call(runtime, "confirmActivitySlot", confirm,
                root, slot, PKG, "default", session, true), "panel reconfirmation");
        require((int) call(runtime, "panelOwnerSlot", new Class[]{s,s,s,s},
                root, session, PKG, "default") == slot, "original panel owner lost");
        trace.append("panel-session-guard ");
    }

    private void checkConcurrentSelection() throws Exception {
        require(android.app.Application.getProcessName().endsWith(":stub1"), "wrong selection worker");
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Class<?> s = String.class;
        Class<?>[] signature = {s,s,s,s,s,s,s,s,s,s,s,s};
        String root = host.getCacheDir().getPath();
        String hostPackage = host.getPackageName(), hostData = host.getApplicationInfo().dataDir;
        String key = "LD_LIBRARY_PATH";
        String previous = android.system.Os.getenv(key);
        ExecutorService pool = Executors.newFixedThreadPool(8);
        CyclicBarrier gate = new CyclicBarrier(8);
        java.util.List<Future<Boolean>> attempts = new java.util.ArrayList<>();
        try {
            android.system.Os.setenv(key, root, true);
            for (int i = 0; i < 8; ++i) {
                int id = i % 2;
                String path = root + "/owner" + id;
                attempts.add(pool.submit(() -> {
                    gate.await(8, TimeUnit.SECONDS);
                    return (boolean) call(runtime, "configureEngineTarget", signature,
                            PKG + ".owner" + id, path + "/game.apk", path + "/explicit",
                            "android.app.Application", path, hostPackage, hostData, "default",
                            "", "", "", "");
                }));
            }
            int mask = 0;
            for (int i = 0; i < attempts.size(); ++i)
                if (attempts.get(i).get(10, TimeUnit.SECONDS)) mask |= 1 << i;
            require(mask == 0x55 || mask == 0xaa, "inconsistent ownership mask " + mask);
            int owner = mask == 0x55 ? 0 : 1;
            String winner = PKG + ".owner" + owner;
            String path = root + "/owner" + owner;
            require((root + ":" + path + "/explicit").equals(android.system.Os.getenv(key)),
                    "losing library path published");
            require(!new File(root, "owner" + (1 - owner)).exists(), "losing directory created");
            checkLibraryEntry(path + "/game.apk", path + "/explicit");
            Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
            require(winner.equals(call(app, "nativeExc",
                    new Class<?>[]{int.class, Object.class, Object.class, Object.class},
                    1, host, null, null)), "NC1 reports different owner");
            require(android.system.Os.stat("/data/user/0/" + winner + "/files").st_ino ==
                    android.system.Os.stat(path + "/files").st_ino, "mapping has different owner");
            trace.append("selection-mask/").append(mask).append(" explicit-lib ");
        } finally {
            pool.shutdownNow();
            if (previous == null) android.system.Os.unsetenv(key);
            else android.system.Os.setenv(key, previous, true);
        }
    }

    private void checkLibraryEntry(String image, String directory) throws Exception {
        File libs = new File(directory);
        require(libs.mkdirs() && new File(image).createNewFile(), "image layout");
        File entry = new File(libs, "libfixture.so");
        try (FileOutputStream out = new FileOutputStream(entry)) { out.write(73); }
        String relative = "!/lib/arm64-v8a/libfixture.so";
        require(android.system.Os.stat(image).st_size == 0, "APK file identity");
        require(android.system.Os.stat(image + relative).st_ino ==
                android.system.Os.stat(entry.getPath()).st_ino, "library entry inode");
        String attr = "user.xrdroid.fixture";
        android.system.Os.setxattr(entry.getPath(), attr, new byte[]{73}, 0);
        require(java.util.Arrays.equals(new byte[]{73}, android.system.Os.getxattr(entry.getPath(), attr)),
                "fixture attribute");
        require(java.util.Arrays.equals(new byte[]{73}, android.system.Os.getxattr(image + relative, attr)),
                "entry attribute");
        android.system.StructStatVfs direct = android.system.Os.statvfs(entry.getPath());
        android.system.StructStatVfs alias = android.system.Os.statvfs(image + relative);
        require(alias.f_fsid == direct.f_fsid && alias.f_bsize == direct.f_bsize &&
                alias.f_blocks == direct.f_blocks, "library filesystem metadata");
        trace.append("library-metadata ");
        try (FileInputStream input = new FileInputStream(image + relative)) {
            require(input.read() == 73 && input.read() == -1, "library entry bytes");
        }
        for (String other : new String[]{image + ".apk" + relative,
                image + "!/lib/x86_64/libfixture.so", image + "!!/lib/arm64-v8a/libfixture.so",
                image + "!/lib/arm64-v8a/../game.apk", image + "!/lib/arm64-v8aX/libfixture.so",
                "/data/app/other/base.apk!" + entry.getPath()}) {
            require(!new File(other).exists(), "unrelated image resolved " + other);
        }
        require(!new File(image + relative).delete() && entry.isFile(), "entry alias allowed deletion");
        try (FileOutputStream ignored = new FileOutputStream(image + relative, true)) {
            throw new AssertionError("entry alias allowed write");
        } catch (FileNotFoundException expected) {}
        trace.append("apk-library-entry ");
    }

    private void checkNc1Reentry(Class<?> app) throws Exception {
        File alternate = new File(host.getCacheDir(), "nc1-alternate");
        require(alternate.mkdir(), "alternate directory");
        Context wrapper = new android.content.ContextWrapper(host) {
            @Override public File getDataDir() { return alternate; }
        };
        Object selected = call(app, "nativeExc",
                new Class<?>[]{int.class, Object.class, Object.class, Object.class},
                1, wrapper, null, null);
        require(PKG.equals(selected), "NC1 lost selected package on reentry");
        require(!new File(alternate, "virtual").exists(), "NC1 adopted a second data root");
        trace.append("nc1-retained-root ");
    }

    private int kernelFilters(int tid) throws IOException {
        int filters = -1, mode = -1, privileges = -1;
        try (BufferedReader in = new BufferedReader(new FileReader("/proc/self/task/" + tid + "/status"))) {
            for (String line; (line = in.readLine()) != null;) {
                if (line.startsWith("Seccomp_filters:")) filters = Integer.parseInt(line.substring(16).trim());
                if (line.startsWith("Seccomp:")) mode = Integer.parseInt(line.substring(8).trim());
                if (line.startsWith("NoNewPrivs:")) privileges = Integer.parseInt(line.substring(11).trim());
            }
        }
        if (filters < 0 || mode != 2 || (!renderer && privileges != 1))
            throw new IOException("kernel filter status " + tid + "/" + mode + "/" + filters + "/" + privileges);
        return filters;
    }

    private void checkKernelScope() throws Exception {
        int main = kernelFilters(android.os.Process.myPid());
        int runner = kernelFilters(android.os.Process.myTid());
        FutureTask<Integer> child = new FutureTask<>(() -> kernelFilters(android.os.Process.myTid()));
        new Thread(child, "fixture-filter-inheritance").start();
        int inherited = child.get(3, TimeUnit.SECONDS);
        trace.append("kernel-filters/").append(main).append('/').append(runner)
                .append('/').append(inherited).append(' ');
        require(main == runner && main == inherited, "inconsistent kernel filter counts");
        if (!renderer) require(main >= 19, "missing worker filter stack");
    }

    private void checkImagePaths() throws Exception {
        require(android.app.Application.getProcessName().endsWith(":stub1"), "wrong image worker");
        Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
        Class<?> s = String.class;
        Class<?>[] signature = {s, s, s, s, s, s, s, s, s, s, s, s};
        String root = host.getCacheDir().getPath();
        String image = root + "/image/game.apk";
        String key = "LD_LIBRARY_PATH";
        String saved = android.system.Os.getenv(key);
        try {
            android.system.Os.setenv(key, root, true);
            String expected = root;
            String rejected = PKG + ".rejected";
            File blocked = new File(root, "not-a-directory");
            require(blocked.createNewFile(), "layout blocker");
            try {
                call(runtime, "configureEngineTarget", signature, rejected, image, root + "/uncommitted",
                        "android.app.Application", blocked.getPath(), host.getPackageName(),
                        host.getApplicationInfo().dataDir, "default", "", "", "", "");
                throw new AssertionError("blocked layout accepted");
            } catch (java.lang.reflect.InvocationTargetException failure) {
                require(failure.getCause() instanceof IllegalStateException &&
                        failure.getCause().getMessage().contains(blocked.getPath()),
                        "unexpected layout error: " + failure.getCause());
            }
            require(expected.equals(android.system.Os.getenv(key)), "layout failure changed library path");
            trace.append("layout-rollback ");
            for (String dir : new String[]{root + ":invalid", root + "x".repeat(700), "", "",
                    root + "/explicit"}) {
                boolean accepted = (boolean) call(runtime, "configureEngineTarget", signature,
                        PKG, image, dir, "android.app.Application", root + "/valid",
                        host.getPackageName(), host.getApplicationInfo().dataDir, "default",
                        "", "", "", "");
                require(accepted == dir.isEmpty(), "invalid path decision for " + dir);
                if (accepted) expected = root + ":" + root + "/image/lib";
                require(expected.equals(android.system.Os.getenv(key)), "unexpected image library path");
            }
            Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
            Object selected = call(app, "nativeExc",
                    new Class<?>[]{int.class, Object.class, Object.class, Object.class},
                    1, host, null, null);
            require(PKG.equals(selected), "rejected path changed the selected package");
            checkLibraryEntry(image, root + "/image/lib");
            checkNc1Reentry(app);
            require(new File(host.getFilesDir(), "xrdroid/" + rejected).mkdirs(), "fixture folder");
            File leaked = new File("/data/user/0/" + rejected + "/files");
            require(!leaked.isDirectory(), "dirty rejected mapping");
            Class<?> stub = host.getClassLoader().loadClass("com.xrdroid.venture.XrStubRuntime");
            try {
                call(stub, "configureTarget", new Class<?>[]{Context.class, s,s,s,s,s,s,s,boolean.class,s},
                        host, rejected, image, root + ":invalid", null, "default", rejected,
                        "stub", false, "invalid-image");
                throw new AssertionError("invalid guest accepted");
            } catch (java.lang.reflect.InvocationTargetException failure) {
                require(failure.getCause() instanceof IllegalStateException &&
                        "Cannot configure native engine target".equals(failure.getCause().getMessage()),
                        "unexpected rejection: " + failure.getCause());
            }
            require(!leaked.isDirectory(), "rejected guest mapping published");
            if (Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState())) {
                File scoped = new File(Environment.getExternalStorageDirectory(),
                        "Android/data/" + host.getPackageName());
                require(new File(scoped, "files").isDirectory() && new File(scoped, "cache").isDirectory(),
                        "Android did not provision scoped storage");
                require(!new File(scoped, "files/xrdroid/" + rejected).exists(),
                        "invalid image created guest external storage");
                trace.append("scoped-storage ");
            }
            File valid = new File("/data/user/0/" + PKG + "/files");
            require(android.system.Os.stat(valid.getPath()).st_ino ==
                    android.system.Os.stat(root + "/valid/files").st_ino, "valid mapping lost");
            trace.append("rejected-mapping-clean ");
            Class<?>[] dispatch = {int.class, Object.class, Object.class, Object.class};
            call(app, "nativeExc", dispatch, 15, host, rejected, "different");
            require(PKG.equals(call(app, "nativeExc", dispatch, 1, host, null, null)),
                    "renderer replaced the worker package");
            trace.append("renderer-role ");
            trace.append("apk-sibling conflicting-lib invalid-lib retained-target ");
        } finally {
            if (saved == null) android.system.Os.unsetenv(key);
            else android.system.Os.setenv(key, saved, true);
        }
    }

    private void checkRendererBinding() throws Exception {
        Intent intent = new Intent().setClassName(host, "com.sanbuff.stub.WebViewRendererStub1")
                .putExtra("TARGET_PACKAGE", PKG).putExtra("TARGET_PROFILE", "bound");
        CompletableFuture<IBinder> result = new CompletableFuture<>();
        ServiceConnection connection = new ServiceConnection() {
            public void onServiceConnected(ComponentName name, IBinder binder) { result.complete(binder); }
            public void onNullBinding(ComponentName name) { result.complete(null); }
            public void onServiceDisconnected(ComponentName name) { result.complete(null); }
        };
        require(host.bindService(intent, connection, Context.BIND_AUTO_CREATE), "renderer bind rejected");
        CountDownLatch died = new CountDownLatch(1);
        try {
            IBinder binder = result.get(6, TimeUnit.SECONDS);
            require(binder != null && binder.isBinderAlive(), "no live renderer Binder");
            binder.linkToDeath(died::countDown, 0);
            String descriptor = binder.getInterfaceDescriptor();
            require("org.chromium.base.process_launcher.IChildProcessService".equals(descriptor),
                    "unexpected renderer interface " + descriptor);
            require(new File(host.getDataDir(), "virtual/bound").isDirectory(), "missing NC16 root");
            trace.append("renderer-bound/").append(descriptor).append(' ');
        } finally {
            host.unbindService(connection);
        }
        require(died.await(5, TimeUnit.SECONDS), "no isolated renderer death after unbind");
        trace.append("renderer-released ");
    }

    private IBinder bindRendererOnMain(android.app.Service owner, Intent intent) throws Exception {
        FutureTask<IBinder> task = new FutureTask<>(() -> owner.onBind(intent));
        runOnMainSync(task);
        return task.get();
    }

    private void checkRendererPaths() throws Exception {
        require(android.app.Application.getProcessName().endsWith(":wvr0"), "wrong renderer process");
        Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
        Class<?>[] signature = {int.class, Object.class, Object.class, Object.class};
        String key = "LD_LIBRARY_PATH";
        String saved = android.system.Os.getenv(key);
        String lib = new File(host.getFilesDir(), "target_apk/" + PKG + "/lib").getPath();
        try {
            File base = new File(host.getDataDir(), "virtual");
            require(base.isDirectory() || base.mkdir(), "renderer base");
            File blocked = new File(base, "blocked");
            require(blocked.createNewFile(), "renderer blocker");
            for (String before : new String[]{null, "", "previous", lib}) {
                if (before == null) android.system.Os.unsetenv(key);
                else android.system.Os.setenv(key, before, true);
                call(app, "nativeExc", signature, 15, host, PKG, "blocked");
                require(java.util.Objects.equals(before, android.system.Os.getenv(key)),
                        "renderer rollback changed path " + before);
            }
            Context missing = new android.content.ContextWrapper(host) {
                @Override public File getDataDir() { return null; }
            };
            call(app, "nativeExc", signature, 15, missing, PKG + ".missing", "missing");
            require(lib.equals(android.system.Os.getenv(key)), "used stale root after missing dataDir");
            File nested = new File(host.getCacheDir(), "nested/files");
            require(nested.mkdirs(), "nested renderer dataDir");
            Context nestedContext = new android.content.ContextWrapper(host) {
                @Override public File getDataDir() { return nested; }
            };
            android.system.Os.unsetenv(key);
            call(app, "nativeExc", signature, 15, nestedContext, PKG, "");
            require(new File(nested, "virtual").isDirectory() &&
                    new File(nested, "files/target_apk/" + PKG + "/lib").getPath()
                            .equals(android.system.Os.getenv(key)), "dataDir suffix stripped");
            trace.append("renderer-data-dir ");
            trace.append("renderer-rollback ");
            String prefix = lib + "-other";
            android.system.Os.setenv(key, prefix, true);
            call(app, "nativeExc", signature, 15, host, PKG, "default");
            require((prefix + ":" + lib).equals(android.system.Os.getenv(key)), "wrong NC15 path");
            require(new File(base, "default").isDirectory(), "missing NC15 root");
            call(app, "nativeExc", signature, 15, host, PKG, "second");
            require(new File(base, "second").isDirectory(), "second NC15 root");
            for (String invalid : new String[]{"../other", "a/b", "p".repeat(128)}) {
                call(app, "nativeExc", signature, 15, host, PKG + ".invalid", invalid);
                require((prefix + ":" + lib).equals(android.system.Os.getenv(key)), "invalid profile published");
            }
            trace.append("renderer-profile ");
            Intent rejected = new Intent().putExtra("TARGET_PACKAGE", PKG + ".rejected")
                    .putExtra("TARGET_PROFILE", "rejected");
            require(call(app, "nativeExc", signature, 16, host, rejected, null) == null,
                    "NC16 accepted Application as Service");
            require(!new File(base, "rejected").exists() &&
                    (prefix + ":" + lib).equals(android.system.Os.getenv(key)),
                    "NC16 wrong owner published renderer state");
            Object stub = host.getClassLoader().loadClass("com.sanbuff.stub.WebViewRendererStub0")
                    .getConstructor().newInstance();
            java.lang.reflect.Method attach = android.content.ContextWrapper.class
                    .getDeclaredMethod("attachBaseContext", Context.class);
            attach.setAccessible(true);
            class RendererContext extends ContextWrapper {
                volatile int attempts;
                volatile Intent delivered;
                volatile ServiceConnection last;
                volatile ComponentName component;
                RendererContext(Context base) { super(base); }
                @Override public boolean bindIsolatedService(Intent intent, int flags,
                        String instance, Executor executor, ServiceConnection connection) {
                    attempts++;
                    delivered = new Intent(intent);
                    last = connection;
                    component = intent.getComponent();
                    return super.bindIsolatedService(intent, flags, instance, executor, connection);
                }
            }
            RendererContext context = new RendererContext(host);
            attach.invoke(stub, context);
            for (String suffix : new String[]{"", "1x", "1".repeat(256)}) {
                rejected.putExtra("TARGET_WV_SERVICE",
                        "org.chromium.content.app.SandboxedProcessService" + suffix);
                require(call(app, "nativeExc", signature, 16, stub, rejected, null) == null,
                        "NC16 accepted invalid child");
                require(!new File(base, "rejected").exists() &&
                        (prefix + ":" + lib).equals(android.system.Os.getenv(key)),
                        "NC16 invalid child published renderer state");
            }
            Class<?> slotRuntime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
            String prefixName = "org.chromium.content.app.SandboxedProcessService";
            for (int n : new int[]{0, 1, 2, 3, 4, 99}) {
                require(Integer.valueOf(Math.min(3, n)).equals(call(slotRuntime, "rendererSlot",
                        new Class[]{String.class}, prefixName + n)), "bad renderer slot " + n);
            }
            trace.append("renderer-slots renderer-invalid-bind-clean ");
            android.app.Service owner = (android.app.Service) stub;
            rejected.putExtra("TARGET_WV_SERVICE",
                    "org.chromium.content.app.SandboxedProcessService999999");
            require(bindRendererOnMain(owner, rejected) == null, "missing renderer returned a child");
            require(PKG.equals(call(app, "nativeExc", signature, 1, host, null, null)) &&
                    (prefix + ":" + lib).equals(android.system.Os.getenv(key)),
                    "failed NC16 replaced NC15 state");
            trace.append("renderer-provider-miss-clean ");
            int attempts = context.attempts;
            Intent retry = new Intent().putExtra("TARGET_PACKAGE", PKG)
                    .putExtra("TARGET_PROFILE", "p".repeat(63));
            for (String oversized : new String[]{"p".repeat(64), "界".repeat(22)}) {
                Intent invalid = new Intent(retry).putExtra("TARGET_PROFILE", oversized);
                require(bindRendererOnMain(owner, invalid) == null && attempts == context.attempts,
                        "NC16 oversized profile reached provider");
            }
            Intent blockedBind = new Intent(retry).putExtra("TARGET_PROFILE", "blocked")
                    .putExtra("TARGET_PACKAGE", PKG + ".blocked");
            require(bindRendererOnMain(owner, blockedBind) == null, "blocked NC16 returned child");
            require(context.attempts == attempts, "blocked NC16 attempted external bind");
            trace.append("renderer-preflight ");
            require(PKG.equals(call(app, "nativeExc", signature, 1, host, null, null)) &&
                    (prefix + ":" + lib).equals(android.system.Os.getenv(key)),
                    "blocked NC16 replaced active image");
            trace.append("renderer-bind-rollback ");
            IBinder live = bindRendererOnMain(owner, retry);
            try {
                require(live != null && live.isBinderAlive(), "NC16 retry failed");
                String provider = android.webkit.WebView.getCurrentWebViewPackage().packageName;
                require(context.attempts == attempts + 1 && provider.equals(context.component.getPackageName())
                        && provider.equals(context.delivered.getPackage()) && context.delivered.getExtras() != null
                        && !context.delivered.hasExtra("TARGET_PROFILE") && !context.delivered.hasExtra("TARGET_PACKAGE")
                        && retry.hasExtra("TARGET_PACKAGE") && new File(base, "p".repeat(63)).isDirectory(),
                        "NC16 provider or routing envelope mismatch");
                trace.append("renderer-provider/").append(provider).append(' ');
                rejected.removeExtra("TARGET_WV_SERVICE");
                require(bindRendererOnMain(owner, rejected) == null && live.isBinderAlive(),
                        "duplicate NC16 replaced child");
                require(PKG.equals(call(app, "nativeExc", signature, 1, host, null, null)) &&
                        (prefix + ":" + lib).equals(android.system.Os.getenv(key)),
                        "duplicate NC16 replaced active image");
                trace.append("renderer-owner-retained ");
                ServiceConnection old = context.last;
                ComponentName component = context.component;
                CountDownLatch released = new CountDownLatch(1);
                live.linkToDeath(released::countDown, 0);
                // Inject only the callback. The connection, unbind, child death and retry are real.
                old.onBindingDied(component);
                require(released.await(5, TimeUnit.SECONDS), "NC16 retained dead binding");
                IBinder replacement = bindRendererOnMain(owner, retry);
                require(replacement != null && replacement != live && replacement.isBinderAlive() &&
                        old != context.last, "NC16 child did not recover");
                old.onServiceDisconnected(component);
                old.onBindingDied(component);
                waitForIdleSync();
                require(replacement.isBinderAlive() && bindRendererOnMain(owner, rejected) == null &&
                        PKG.equals(call(app, "nativeExc", signature, 1, host, null, null)),
                        "late NC16 callback displaced replacement");
                trace.append("renderer-binding-recovered ");
            } finally {
                runOnMainSync(() -> owner.onUnbind(retry));
            }
            checkNc1Reentry(app);
            call(app, "nativeExc", signature, 15, host, PKG, "default");
            require((prefix + ":" + lib).equals(android.system.Os.getenv(key)), "duplicate NC15 path");
            Class<?> runtime = host.getClassLoader().loadClass("com.xrdroid.venture.XrRuntime");
            Class<?> s = String.class;
            String root = host.getCacheDir().getPath();
            require(!(boolean) call(runtime, "configureEngineTarget",
                    new Class<?>[]{s,s,s,s,s,s,s,s,s,s,s,s}, PKG, root + "/app.apk", root + "/lib",
                    "android.app.Application", root + "/worker", host.getPackageName(),
                    host.getApplicationInfo().dataDir, "default", "", "", "", ""),
                    "renderer accepted worker target");
            trace.append("worker-role renderer-retry ");
            StringBuilder longPath = new StringBuilder(prefix);
            while (longPath.length() < 1600) longPath.append(':').append(prefix);
            android.system.Os.setenv(key, longPath.toString(), true);
            call(app, "nativeExc", signature, 15, host, PKG, "default");
            require((longPath + ":" + lib).equals(android.system.Os.getenv(key)), "truncated NC15 path");
            trace.append("renderer-long-path ");
        } finally {
            if (saved == null) android.system.Os.unsetenv(key);
            else android.system.Os.setenv(key, saved, true);
        }
    }

    private void checkStartupFailure() throws Exception {
        ClassLoader loader = host.getClassLoader();
        Class<?> status = loader.loadClass("com.xrdroid.venture.XrLaunchStatus");
        Method begin = status.getDeclaredMethod("begin", File.class, String.class);
        Method enter = status.getDeclaredMethod("enter", String.class);
        Method failed = status.getDeclaredMethod("failed", Throwable.class);
        Method take = status.getDeclaredMethod("take", Context.class, String.class);
        for (Method method : new Method[]{begin, enter, failed, take}) method.setAccessible(true);
        Method after = loader.loadClass("com.xrdroid.venture.XrStubRuntime")
                .getMethod("afterReentry", android.app.Activity.class, boolean.class);
        String session = "fixture-startup";
        begin.invoke(null, host.getFilesDir(), session);
        enter.invoke(null, "fixture-stage");
        failed.invoke(null, new IllegalStateException(new IOException("fixture")));
        after.invoke(null, null, false);
        after.invoke(null, null, true);
        require(take.invoke(null, host, "other") == null, "other session read launch error");
        String message = (String) take.invoke(null, host, session);
        require("fixture-stage失败 · IOException".equals(message), "lost bootstrap cause " + message);
        require(take.invoke(null, host, session) == null, "launch error reported twice");
        trace.append("startup-first-error ");

        // Seed the v2 record left by a previous process before Android restarts it.
        File file = new File(host.getFilesDir(), "xr-startup");
        try (DataOutputStream out = new DataOutputStream(new FileOutputStream(file))) {
            out.writeInt(2);
            out.writeUTF(session);
            out.writeInt(1);
            out.writeInt(0);
            out.writeLong(1);
            out.writeUTF("fixture:previous");
            out.writeUTF("previous-stage");
            out.writeUTF("LinkageError");
        }
        Method active = status.getDeclaredMethod("active");
        Method ready = status.getDeclaredMethod("ready");
        active.setAccessible(true);
        ready.setAccessible(true);
        begin.invoke(null, host.getFilesDir(), session);
        Object first = active.invoke(null);
        begin.invoke(null, host.getFilesDir(), session);
        Object restart = active.invoke(null);
        ready.invoke(first);
        require(active.invoke(null) == restart && file.isFile(), "stale draw consumed restart");
        ready.invoke(restart);
        require(active.invoke(null) == null, "restart still pending");
        require("previous-stage失败 · LinkageError".equals(take.invoke(null, host, session)),
                "successful restart erased prior failure");
        require(!file.exists(), "consumed launch record remained");
        trace.append("startup-restart ");
    }

    private void checkStartup() throws Exception {
        Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
        require(app.getMethod("getAppContext").invoke(null) == host, "application not published");
        require((boolean) app.getMethod("isDexHelperProcessName").invoke(null) == dexHelper,
                "helper role mismatch");
        File output = new File(host.getFilesDir(), "out");
        Class<?> crash = host.getClassLoader().loadClass("com.sanbuff.virtual.DiagCrash");
        boolean installed = crash.isInstance(Thread.getDefaultUncaughtExceptionHandler());
        int monitors = 0;
        for (Thread thread : Thread.getAllStackTraces().keySet())
            if ("vdesk-watchdog".equals(thread.getName()) && thread.isDaemon()) monitors++;
        if (dexHelper) {
            require(!installed && monitors == 0 && !output.exists(), "helper initialized host state");
            trace.append("dex-early-return ");
            return;
        }
        require(installed && monitors == 1 && output.isDirectory(), "missing startup diagnostics");
        checkStartupFailure();
        Client inspector = new Client();
        Intent request = new Intent().setClassName(host, "com.xrdroid.venture.XrInspector");
        require(host.bindIsolatedService(request, Context.BIND_AUTO_CREATE, "probe",
                host.getMainExecutor(), inspector), "isolated inspector rejected");
        try {
            inspector.awaitBinder();
            require("android.os.IMessenger".equals(inspector.binder.getInterfaceDescriptor()),
                    "isolated inspector endpoint");
            trace.append("inspector-bound ");
            File archive = File.createTempFile("inspect-", ".apk", host.getCacheDir());
            try (InputStream input = getContext().getAssets().open("guest.apk")) {
                java.nio.file.Files.copy(input, archive.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                CompletableFuture<Bundle> reply = new CompletableFuture<>();
                Message requestInfo = Message.obtain();
                requestInfo.replyTo = new Messenger(new Handler(Looper.getMainLooper(), message -> {
                    reply.complete(message.getData());
                    return true;
                }));
                try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(archive, ParcelFileDescriptor.MODE_READ_ONLY)) {
                    requestInfo.getData().putParcelable("apk", fd);
                    requestInfo.getData().putParcelable("configuration", host.getResources().getConfiguration());
                    new Messenger(inspector.binder).send(requestInfo);
                    Bundle info = reply.get(5, TimeUnit.SECONDS);
                    require(!info.containsKey("error") && (PKG + ".Entry").equals(info.getString("component")) &&
                            (PKG + ".Entry").equals(info.getString("implementation")) &&
                            Intent.CATEGORY_LAUNCHER.equals(info.getString("matchedCategory")) &&
                            info.getBoolean("panel"), "inspection failed " + info);
                    trace.append("inspector-archive ");
                }
            } finally {
                archive.delete();
            }
        } finally {
            host.unbindService(inspector);
        }
        java.lang.reflect.Constructor<?> ctor =
                crash.getDeclaredConstructor(File.class, Thread.UncaughtExceptionHandler.class);
        ctor.setAccessible(true);
        Throwable failure = new IllegalStateException("fixture-crash");
        int[] forwarded = {0};
        Thread.UncaughtExceptionHandler previous = (thread, error) -> {
            if (thread == Thread.currentThread() && error == failure) forwarded[0]++;
        };
        Thread.UncaughtExceptionHandler probe =
                (Thread.UncaughtExceptionHandler) ctor.newInstance(output, previous);
        probe.uncaughtException(Thread.currentThread(), failure);
        require(forwarded[0] == 1, "uncaught exception not forwarded once");
        checkReport(output, "jcrash_", "fixture-crash");
        trace.append("crash-forwarded ");
        // Instrumentation only. No foreground Activity or input target.
        require(SystemClock.uptimeMillis() > 60000, "watchdog in boot cooldown");
        runOnMainSync(() -> SystemClock.sleep(12500));
        checkReport(output, "anr_", "SystemClock.sleep");
        trace.append("watchdog-stall ");
    }

    private void checkReport(File output, String prefix, String marker) throws IOException {
        File[] reports = output.listFiles(file -> file.getName().startsWith(prefix));
        require(reports != null && reports.length == 1, "expected one " + prefix + " report");
        String text = new String(java.nio.file.Files.readAllBytes(reports[0].toPath()),
                java.nio.charset.StandardCharsets.UTF_8);
        require(text.contains(marker) && text.contains("--- all threads ---"), "missing " + marker);
    }

    private static int transaction(Class<?> stub, String name) throws Exception {
        java.lang.reflect.Field field = stub.getDeclaredField("TRANSACTION_" + name);
        field.setAccessible(true);
        return field.getInt(null);
    }

    private void checkBindingParcel(Intent source) throws Exception {
        String descriptor = "android.app.IActivityManager";
        Class<?> stub = Class.forName(descriptor + "$Stub");
        String alias;
        try {
            transaction(stub, "bindServiceInstance");
            alias = "bindServiceInstance";
        } catch (NoSuchFieldException older) {
            alias = "bindIsolatedService";
        }
        int named = transaction(stub, alias), ordinary = transaction(stub, "bindService");
        boolean wide = false;
        for (Method method : Class.forName(descriptor).getMethods())
            if (alias.equals(method.getName())) wide = method.getParameterTypes()[5] == long.class;
        final boolean longFlags = wide;
        final long options = wide ? (1L << 35) | 1 : 1;
        IBinder caller = new Binder(), token = new Binder(), connection = new Binder();
        int user = android.os.Process.myUid() / 100000;
        for (boolean guest : new boolean[]{true, false}) {
            Intent request = guest ? source : new Intent().setClassName("android", "android.Test");
            Binder sink = new Binder() {
                @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) {
                    require(code == (guest ? ordinary : named), "wrong bind transaction " + code);
                    data.enforceInterface(descriptor);
                    require(data.readStrongBinder() == caller && data.readStrongBinder() == token, "caller/token");
                    require(data.readInt() == 1, "missing intent");
                    Intent routed = Intent.CREATOR.createFromParcel(data);
                    if (guest) {
                        require(routed.getComponent().getClassName().startsWith("com.sanbuff.stub.StubServiceSvc")
                                && "iso#alpha".equals(routed.getStringExtra("XR_SERVICE_ISOLATION")), "slot key");
                    } else require(request.filterEquals(routed), "external intent changed");
                    require("fixture/type".equals(data.readString()), "resolved type");
                    IBinder callback = data.readStrongBinder();
                    require(callback != null && (guest ? callback != connection : callback == connection),
                            "connection mapping");
                    require((longFlags ? data.readLong() : data.readInt()) == options, "lost bind flags");
                    if (!guest) require("alpha".equals(data.readString()), "external instance");
                    require((guest ? host.getPackageName() : PKG).equals(data.readString())
                            && data.readInt() == user && data.dataAvail() == 0, "invalid bind tail");
                    reply.writeNoException();
                    reply.writeInt(37);
                    return true;
                }
            };
            Object delegate = stub.getMethod("asInterface", IBinder.class).invoke(null, sink);
            Class<?> manager = host.getClassLoader().loadClass("com.xrdroid.venture.XrActivityManager");
            IBinder endpoint = (IBinder) call(manager, "createEndpoint",
                    new Class[]{Context.class, String.class, String.class, Object.class},
                    host, PKG, "svcstub", delegate);
            IInterface client = (IInterface) stub.getMethod("asInterface", IBinder.class)
                    .invoke(null, endpoint);
            Parcel in = Parcel.obtain(), out = Parcel.obtain();
            try {
                in.writeInterfaceToken(descriptor);
                in.writeStrongBinder(caller);
                in.writeStrongBinder(token);
                in.writeInt(1);
                request.writeToParcel(in, 0);
                in.writeString("fixture/type");
                in.writeStrongBinder(connection);
                if (wide) in.writeLong(options); else in.writeInt((int) options);
                in.writeString("alpha");
                in.writeString(PKG);
                in.writeInt(user);
                require(client.asBinder().transact(named, in, out, 0), "bind transport");
                out.readException();
                require(out.readInt() == 37, "bind reply");
            } finally {
                out.recycle();
                in.recycle();
            }
        }
        trace.append(alias).append(wide ? "/64 " : "/32 ").append("bind-rewrite+forward ");
    }

    private void checkInstanceBindings() throws Exception {
        ClassLoader loader = host.getClassLoader();
        Class<?> manager = loader.loadClass("com.xrdroid.venture.XrActivityManager");
        require(Boolean.TRUE.equals(call(manager, "install",
                new Class[]{String.class, Context.class, String.class}, PKG, host, "svcstub")), "IAM unavailable");
        Context caller = (Context) loader.loadClass("com.xrdroid.venture.XrStubContext")
                .getConstructor(Context.class).newInstance(host);
        Intent source = new Intent("fixture.BIND_INSTANCE").setClassName(PKG, PKG + ".Probe$Instance");
        BlockingQueue<String> nested = new LinkedBlockingQueue<>();
        ResultReceiver result = new ResultReceiver(null) {
            @Override protected void onReceiveResult(int pid, Bundle data) {
                nested.offer(pid + "/" + (data == null ? "failed" :
                        data.getString("descriptor") + "/" + data.getString("component")));
            }
        };
        java.util.List<Client> live = new java.util.ArrayList<>();
        java.util.List<String> ids = new java.util.ArrayList<>();
        try {
            for (String instance : new String[]{"alpha", "alpha", "beta", null}) {
                Client client = new Client();
                boolean bound = instance == null
                        ? caller.bindService(new Intent(source).putExtra("nested", endpoint(result)), client, Context.BIND_AUTO_CREATE)
                        : caller.bindIsolatedService(source, Context.BIND_AUTO_CREATE, instance, Runnable::run, client);
                require(bound, "bind refused " + instance);
                live.add(client);
                require(client.ready.await(10, TimeUnit.SECONDS) && client.binder != null,
                        "missing framework reply " + instance);
                require(source.getComponent().equals(client.connectedName), "component " + client.connectedName);
                String id = client.binder.getInterfaceDescriptor();
                require(id != null && id.startsWith("fixture."), "unexpected service " + id);
                ids.add(id);
                require(PKG.equals(source.getComponent().getPackageName()), "mutated caller intent");
            }
            require(ids.get(0).equals(ids.get(1)) && new java.util.HashSet<>(ids).size() == 3,
                    "instance allocation " + ids);
            trace.append("binding-workers/").append(ids).append(' ');
            checkBindingParcel(source);
            String pid = ids.get(3).substring("fixture.".length());
            String reply = nested.poll(10, TimeUnit.SECONDS);
            trace.append("nested/").append(reply).append(' ');
            require((pid + "/nested." + pid + "/" + PKG + "/" + PKG + ".Probe$Nested").equals(reply),
                    "nested bind escaped process " + reply);
        } finally {
            for (Client client : live) caller.unbindService(client);
        }
        trace.append("binding-unbound ");
    }

    private void checkHostDispatch() throws Exception {
        Class<?> app = host.getClassLoader().loadClass("com.sanbuff.virtual.VApp");
        Class<?>[] signature = {int.class, Object.class, Object.class, Object.class};
        // libvhost has no 22 branch. An accidental service dispatch would return 2.
        require(call(app, "nativeExc", signature, 22, null, null, 7) == null,
                "service command accepted in host");
        checkCommonDispatch(app, signature);
        trace.append("host-dispatch ");
    }

    @Override public void onStart() {
        Bundle report = new Bundle();
        int result = 0;
        File apk = null;
        try {
            // Instrumentation starts before Application.onCreate on the same bind message.
            runOnMainSync(() -> {});
            host = getTargetContext().getApplicationContext();
            if (diagnostics || dexHelper || renderer || paths || selection || leaseSeed || lease || panelReleased) {
                if (selection || renderer) checkKernelScope();
                if (panelReleased) checkReleasedPanel();
                else if (leaseSeed || lease) checkServiceLease();
                else if (selection) checkConcurrentSelection();
                else if (paths) checkImagePaths();
                else if (renderer) {
                    checkRendererPaths();
                    checkRendererBinding();
                }
                else checkStartup();
                report.putString("status", "PASS");
                result = -1;
                return;
            }
            if (rollbackProbe) {
                require(retriedPackages, "NC1 failed to retry initial conflict");
                trace.append("nc1-retry ");
            }
            if (panelRollback) require(android.app.Application.getProcessName().endsWith(":actstub1"),
                    "wrong panel rollback process");
            else if (fallbackProbe) checkFallbackDispatch();
            else if (!bindingProbe) checkHostDispatch();
            routes = host.getClassLoader().loadClass("com.xrdroid.venture.XrStubRoutes");
            File folder = new File(host.getFilesDir(), "xrdroid/" + PKG);
            require(folder.isDirectory() || folder.mkdirs(), "fixture folder");
            if (activityProbe || immersiveProbe || panelRollback) {
                File runtime = new File(folder, ".runtime");
                require(runtime.mkdirs(), "fresh activity fixture runtime");
                try (FileOutputStream stamp = new FileOutputStream(new File(runtime, "image.json"))) {
                    stamp.write(new byte[]{'{','}'});
                }
                apk = new File(runtime, "game.apk");
                require(apk.createNewFile(), "activity fixture APK");
            } else apk = File.createTempFile("xr-service-fixture-", ".apk", host.getCacheDir());
            try (InputStream in = getContext().getAssets().open("guest.apk");
                 FileOutputStream stream = new FileOutputStream(apk)) {
                require(apk.setReadOnly(), "read-only fixture");
                byte[] chunk = new byte[16384];
                for (int n; (n = in.read(chunk)) > 0;) stream.write(chunk,0,n);
            }
            if (activityProbe || immersiveProbe) {
                if (routeProbe) {
                    File source = new File(folder, "base.apk");
                    java.nio.file.Files.copy(apk.toPath(), source.toPath());
                    selectProfile(source, "default", 0, true);
                    trace.append("webview-route-saved ");
                }
                if (immersiveProbe) immersiveActivity(apk);
                else activityMail(apk);
                report.putString("status","PASS");
                result = -1;
                return;
            }
            if (!fallbackProbe && !orderedProbe && !bindingProbe) checkProfiles(apk);
            if (fallbackProbe) {
                if (rollbackProbe) launchWithReceiverControl(apk);
                else launchFallback(apk);
                report.putString("status","PASS");
                result = -1;
                return;
            }
            Class<?> s = String.class;
            call(routes,"setConfig",new Class[]{s,s,s,s,s,s,s,s,s},PKG,apk.getPath(),
                    PKG+".Bootstrap","","default",host.getPackageName(),PKG,
                    (orderedProbe || bindingProbe) ? publishFixture() : java.util.UUID.randomUUID().toString(), null);
            if (bindingProbe) {
                checkInstanceBindings();
            } else if (orderedProbe) {
                orderedWorker();
            } else {
                String first = coldPublication();
                String second = scenario(false);
                require(!first.equals(second), "old instance reused after STOP");
                twoClients();
                overlappingClients();
                cancelDuringBind();
                rebindFilters();
                nullBinding();
                selfStop();
                earlyStop();
                stopWhileBound();
                for (int attempt = 0; attempt < 5; ++attempt) {
                    stopDuringRestart();
                    stopAfterSibling();
                }
                delayedConnection();
                expectStub(false);
                burst();
                expectStub(false);
                siblings();
                mixedBinding();
                coldSiblingBinding();
                boundOnlyStop(0);
                boundOnlyStop(1);
                primaryProcess();
                stopInsideBind(false);
                stopInsideBind(true);
                directCapacity();
            }
            require(events.poll(500,TimeUnit.MILLISECONDS)==null, "unexpected callback");
            report.putString("status","PASS");
            result = -1;
        } catch (Throwable t) {
            report.putString("failure",android.util.Log.getStackTraceString(t));
        } finally {
            if (fallbackProbe) System.clearProperty(PKG + ".replaceLoader");
            if (displaced) System.clearProperty(PKG + ".displaced");
            if (rollbackProbe) System.clearProperty("com.xrdroid.fixture.failCreate");
            System.clearProperty(PKG + ".probeAttachAlias");
            System.clearProperty(PKG + ".localStartup");
            System.clearProperty(PKG + ".constructorAlias");
            System.clearProperty(PKG + ".failConstructor");
            if (apk != null) apk.delete();
            report.putString("events",trace.toString());
            finish(result,report);
        }
    }
}
