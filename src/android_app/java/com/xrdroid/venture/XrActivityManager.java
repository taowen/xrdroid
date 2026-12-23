// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.IBinder;
import android.os.Looper;
import com.sanbuff.stub.StubService;
import com.sanbuff.stub.StubReceiverBase;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.List;

/** Stub process ActivityManager adapter for local service receipts, receiver
 * ownership and isolation of exit history shared by all packages in this UID. */
final class XrActivityManager implements InvocationHandler {
    // ActivityThread requires a distinct IBinder for each local Service.
    // Only the host registration was issued by ActivityManager.
    private static final class LocalServiceToken extends android.os.Binder {}

    private final Object system;
    // NC1 can install the process observer before a guest exists. Publish
    // the validated guest and its routing context together, never in stages.
    private static final class Routing {
        final XrActivityManager manager;
        final String guest;
        final Context worker;

        Routing(XrActivityManager manager, String guest, Context worker) {
            this.manager = manager;
            this.guest = guest;
            this.worker = worker;
        }
    }
    private static volatile Routing active;

    private final String host;
    private final XrExitHistory history;

    private XrActivityManager(Object system, String host, Class<?> api) {
        this.system = system;
        this.host = host;
        history = new XrExitHistory(api);
    }

    // nativeExc(1) can precede both the first START and the first BIND.
    // No guest policy is active until the private envelope has been checked.
    private static volatile android.app.Application receiverHost;

    private static boolean observeWorker(android.app.Application app) {
        if (observe(app.getPackageName()) == null) return false;
        receiverHost = app;
        return true;
    }

    static boolean observesReceiverFinish() { return receiverHost != null; }

    // sendFinished holds the PendingResult monitor. Claim under the publication
    // lock, then bootstrap on main outside both monitors. If dispatch fails,
    // return the original completion to Android exactly once.
    private boolean finishStub(Method method, Object[] args, IBinder token) {
        StubReceiverBase stub;
        Intent envelope;
        synchronized (StubReceiverBase.class) {
            stub = StubReceiverBase.sLastStub;
            if (stub == null || !XrRuntime.receiverFinishMatches(stub, token)) return false;
            envelope = XrRuntime.claimReceiver(stub);
        }
        if (envelope == null) return false;
        return new android.os.Handler(Looper.getMainLooper()).post(() -> {
            boolean queued = false;
            try {
                queued = XrStubRuntime.receive(receiverHost, envelope, stub);
                Log.i("XrGame", "finishReceiver consumed stub queued=" + queued);
            } catch (RuntimeException | LinkageError error) {
                Log.e("XrGame", "Pending receiver dispatch failed", error);
            } finally {
                if (!queued) {
                    try {
                        method.invoke(system, args);
                    } catch (ReflectiveOperationException error) {
                        Log.e("XrGame", "Pending receiver completion failed", error);
                    }
                }
            }
        });
    }

    static boolean published() { return active != null; }

    // Package broadcasts need the original filter until the worker can
    // resolve both registered and manifest receivers in one operation.
    static boolean routesPackageBroadcast(Intent source) {
        Routing routing = active;
        return routing != null && routing.worker != null && source != null
                && source.getComponent() == null && routing.guest.equals(source.getPackage())
                && XrStubRoutes.isGuestTarget(source);
    }

    static synchronized void discard(String guest) {
        Routing current = active;
        if (current != null && current.guest.equals(guest)) active = null;
    }

    static synchronized boolean install(String guest, Context context, String role) {
        String host = context.getPackageName();
        if (guest == null || guest.isEmpty() || guest.equals(host)) return false;
        Routing current = active;
        if (current != null && (!current.guest.equals(guest) || !current.manager.host.equals(host)))
            return false;
        // A guest can decorate IAM after Application startup. Wrapping its
        // delegate on each Activity launch would nest the same observer.
        XrActivityManager manager = current == null ? observe(host) : current.manager;
        if (manager == null) return false;
        boolean route = "svcstub".equals(role) || "rcvstub".equals(role)
                || context instanceof com.sanbuff.stub.StubActivity && !(context instanceof XrImmersiveActivity);
        Context worker = current == null ? null : current.worker;
        if (route && worker == null) worker = context.getApplicationContext();
        if (current == null || current.worker != worker)
            active = new Routing(manager, guest, worker);
        return true;
    }

    private static XrActivityManager observe(String host) {
        if (host == null || host.isEmpty()) return null;
        try {
            Class<?> api = Class.forName("android.app.IActivityManager");
            Field field = ActivityManager.class.getDeclaredField("IActivityManagerSingleton");
            field.setAccessible(true);
            Object singleton = field.get(null);
            Class<?> type = Class.forName("android.util.Singleton");
            Field instance = type.getDeclaredField("mInstance");
            instance.setAccessible(true);
            synchronized (singleton) {
                Object system = type.getMethod("get").invoke(singleton);
                if (!api.isInstance(system)) throw new IllegalStateException("Missing activity manager");
                if (Proxy.isProxyClass(system.getClass())
                        && Proxy.getInvocationHandler(system) instanceof XrActivityManager) {
                    XrActivityManager current = (XrActivityManager) Proxy.getInvocationHandler(system);
                    return host.equals(current.host) ? current : null;
                }
                XrActivityManager handler = new XrActivityManager(system, host, api);
                Object local = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api}, handler);
                instance.set(singleton, local);
                return handler;
            }
        } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
            Log.w("XrGame", "Activity manager observer unavailable", e);
            return null;
        }
    }

    private static native StubService publicationOwner(IBinder token);
    private static native boolean routeForeground(IBinder token, Object[] request);
    // Only completions for an in-flight local target are consumed here.
    // Host registration and unrelated system transactions always pass through.
    private static final int PUBLISHED = -1;
    private static final int UNBIND_FINISHED = -2;
    private static native boolean bindingReturned(IBinder token,
            Intent request, int kind, IBinder result);
    private static native void stopReturned(IBinder token);
    private static native boolean requestStop(IBinder token, int startId);
    private static boolean postStop(IBinder token, long ticket) {
        return new android.os.Handler(Looper.getMainLooper()).post(() -> stopCurrent(token, ticket));
    }
    private static native void stopCurrent(IBinder token, long ticket);
    private static native void createReturned(IBinder token);
    private static native void serviceReturned(IBinder token, int startId);

    // The system result is for the routed component. The caller must see
    // the original Intent on the Handler chosen by ContextImpl.
    // Scope only package-directed broadcasts. Regular system broadcasts still
    // match the original actions and categories. The marker is not a credential.
    private String receiverScope(String guest) {
        String session = XrStubRoutes.sessionId();
        if (session == null || session.isEmpty() || guest == null) return null;
        return host + ".registered." + java.util.UUID.nameUUIDFromBytes(
                (guest + "/" + session).getBytes(java.nio.charset.StandardCharsets.UTF_8));
    }

    private static final class RegisteredReply extends BroadcastReceiver {
        final BroadcastReceiver target;
        final Context owner;
        final String guest, scope, host;

        RegisteredReply(BroadcastReceiver target, String guest, String scope, String host, Context owner) {
            this.target = target;
            this.owner = owner;
            this.guest = guest;
            this.scope = scope;
            this.host = host;
        }

        @Override public void onReceive(Context context, Intent intent) {
            XrStubRuntime.OrderedToken continuation = null;
            if (host.equals(intent.getPackage()) && intent.hasCategory(scope)) {
                intent = new Intent(intent).setPackage(guest);
                intent.removeCategory(scope);
                if (intent.hasCategory(scope + ".added")) {
                    intent.removeCategory(scope + ".added");
                    intent.removeFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
                    if (isOrderedBroadcast() && (intent.getFlags() & Intent.FLAG_RECEIVER_NO_ABORT) == 0) {
                        intent.setExtrasClassLoader(target.getClass().getClassLoader());
                        String key = intent.getStringExtra(scope + ".abort");
                        if (key != null) {
                            intent.removeExtra(scope + ".abort");
                            continuation = new XrStubRuntime.OrderedToken(null, intent, null, key);
                        }
                    }
                }
            }
            XrRuntime.receiveRegistered(owner == null ? context : owner, this, target, intent, continuation);
        }
    }

    private static final class OrderedReply extends BroadcastReceiver {
        private final BroadcastReceiver target;
        private final Intent original;

        OrderedReply(BroadcastReceiver target, Intent original) {
            this.target = target;
            this.original = original;
        }

        @Override public void onReceive(Context context, Intent ignored) {
            XrStubContext.deliverOrderedResult(context, this, target, original);
        }
    }

    // Every hop uses the original ActivityManager method, caller, user,
    // permissions and options. Only the component and result fields change.
    private final class WorkerChain extends BroadcastReceiver {
        private final Context worker;
        private final Method method;
        private final Object[] args;
        private final int index;
        private final List<Intent> targets;
        private final Object completion;
        private final String registeredAbort;
        private int next;

        WorkerChain(Context worker, Method method, Object[] args, int index, List<Intent> targets,
                String registeredAbort) {
            this.worker = worker;
            this.method = method;
            this.args = args;
            this.index = index;
            this.targets = targets;
            this.registeredAbort = registeredAbort;
            completion = args[index + 2];
        }

        Object send() throws ReflectiveOperationException {
            args[index] = targets.get(next++);
            if (next < targets.size()) {
                Object dispatcher = XrRuntime.relayDispatcher(worker, this,
                        new android.os.Handler(worker.getMainLooper()));
                if (dispatcher == null) throw new IllegalStateException("Missing relay dispatcher");
                args[index + 2] = dispatcher;
            } else {
                args[index + 2] = completion;
            }
            return method.invoke(system, args);
        }

        @Override public void onReceive(Context context, Intent ignored) {
            Intent sent = targets.get(next - 1);
            boolean aborted = sent.getComponent() == null
                    ? XrStubRoutes.restoreAbort(registeredAbort, this)
                    : XrStubRoutes.restoreAbort(sent, this);
            args[index + 3] = getResultCode();
            args[index + 4] = getResultData();
            args[index + 5] = getResultExtras(false);
            try {
                if (aborted) {
                    if (completion == null) return;
                    // Finish on the caller's dispatcher and original Handler.
                    // No further manifest or registered receiver may run.
                    args[index] = new Intent().setComponent(new android.content.ComponentName(
                            worker, OrderedReply.class)).addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
                    args[index + 2] = completion;
                    method.invoke(system, args);
                } else send();
            } catch (ReflectiveOperationException error) {
                Log.e("XrGame", "Private ordered broadcast continuation failed", error);
            }
        }
    }

    // A worker ContextImpl reaches ActivityManager without XrStubContext.
    private Object workerBroadcast(Context worker, String guest, Method method, Object[] args)
            throws ReflectiveOperationException {
        int index = "broadcastIntentWithFeature".equals(method.getName()) ? 2 : 1;
        int end = args.length;
        if (end < index + 12 || method.getReturnType() != int.class
                || !(args[index] instanceof Intent) || !(args[end - 3] instanceof Boolean)
                || !Boolean.FALSE.equals(args[end - 2]) || !(args[end - 1] instanceof Integer))
            return method.invoke(system, args);
        Intent source = (Intent) args[index];
        boolean ordered = (Boolean) args[end - 3];
        Object endpoint = args[index + 2];
        if (!XrStubRoutes.isGuestTarget(source) || (!ordered && endpoint != null))
            return method.invoke(system, args);
        if (ordered) source = XrStubRoutes.snapshotIntent(source);
        List<Intent> targets = XrStubRoutes.broadcastTargets(worker, source, ordered);
        String scope = receiverScope(guest);
        String registeredAbort = null;
        if (scope != null && source.getComponent() == null && guest.equals(source.getPackage())
                && source.getAction() != null && source.getSelector() == null) {
            Intent registered = new Intent(source).setPackage(host).addCategory(scope);
            if (ordered && !targets.isEmpty() && (source.getFlags() & Intent.FLAG_RECEIVER_NO_ABORT) == 0) {
                registeredAbort = java.util.UUID.randomUUID().toString();
                registered.putExtra(scope + ".abort", registeredAbort);
            }
            if ((source.getFlags() & Intent.FLAG_RECEIVER_REGISTERED_ONLY) == 0)
                registered.addCategory(scope + ".added").addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
            targets = new java.util.ArrayList<>(targets);
            targets.add(0, registered);
        }
        Object[] routed = args.clone();
        if (endpoint != null) {
            routed[index + 2] = XrRuntime.orderedDispatcher(endpoint, source);
            if (routed[index + 2] == null)
                throw new IllegalStateException("No private ordered broadcast dispatcher");
        }
        if (targets.isEmpty()) {
            if (endpoint == null) return 0;
            // Preserve the initial result without resolving an installed namesake.
            routed[index] = new Intent(source).setPackage(null)
                    .setComponent(new android.content.ComponentName(worker, OrderedReply.class))
                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY);
            return method.invoke(system, routed);
        }
        if (ordered && targets.size() > 1)
            return new WorkerChain(worker, method, routed, index, targets, registeredAbort).send();
        Object result = 0;
        for (Intent target : targets) {
            routed[index] = target;
            result = method.invoke(system, routed);
        }
        return result;
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        if ("finishReceiver".equals(method.getName()) && args != null && args.length == 6) {
            if (args[0] instanceof XrStubRuntime.OrderedToken) {
                XrStubRuntime.OrderedToken token = (XrStubRuntime.OrderedToken) args[0];
                if (token.advance((Boolean) args[4])) return null;
                args = args.clone();
                args[0] = token.system;
                if (token.abortKey != null && (Boolean) args[4])
                    args[2] = args[2] == null ? token.abortKey : token.abortKey + ":" + args[2];
            } else if (args[0] instanceof IBinder && StubReceiverBase.sLastIntent != null
                    && finishStub(method, args, (IBinder) args[0])) {
                return null;
            }
        }
        Routing routing = active;
        if (routing != null && routing.manager != this) routing = null;
        String guest = routing == null ? null : routing.guest;
        if (guest != null && history.matches(method, args, guest, host))
            return history.empty();
        // Both IActivityManager variants take (type, creatorPackage, ...).
        // Attribute creation to the installed UID without rewriting the
        // feature ID, destination Intents, flags or user.
        if (guest != null && args != null && args.length >= 2
                && args[0] instanceof Integer && guest.equals(args[1])
                && ("getIntentSender".equals(method.getName())
                    || "getIntentSenderWithFeature".equals(method.getName()))) {
            args = args.clone();
            args[1] = host;
        }
        try {
            Context worker = routing == null ? null : routing.worker;
            if (worker != null && args != null) {
                String operation = method.getName();
                if ("broadcastIntentWithFeature".equals(operation) || "broadcastIntent".equals(operation)) {
                    return workerBroadcast(worker, guest, method, args);
                }
                if ("unbindService".equals(operation) && args.length == 1
                        && XrServiceConnection.releaseFramework(worker, args[0])) return true;
                if (("bindServiceInstance".equals(operation) || "bindService".equals(operation))
                        && args.length >= 8 && args[2] instanceof Intent && args[5] instanceof Number) {
                    Intent source = (Intent) args[2];
                    long flags = ((Number) args[5]).longValue();
                    if (XrStubRoutes.isGuestTarget(source)) {
                        if (args.length == 9 && args[6] != null) return 0;
                        return XrServiceConnection.bindFramework(worker, source, args[4], flags) ? 1 : 0;
                    }
                    Intent renderer = args.length <= 9 ? XrStubRoutes.rendererTarget(source, flags) : null;
                    if (renderer != null) {
                        Object[] request = args.clone();
                        request[2] = renderer;
                        // The manifest stub is a regular service. NC16 binds the isolated child.
                        flags &= ~0x80000000L;
                        if (args[5] instanceof Long) request[5] = flags;
                        else request[5] = (int) flags;
                        if (args.length == 9) request[6] = null;
                        request[args.length - 2] = host;
                        return method.invoke(system, request);
                    }
                }
                if (args.length >= 4 && args[1] instanceof Intent
                        && XrStubRoutes.isGuestTarget((Intent) args[1])) {
                    if ("startService".equals(operation) && args[3] instanceof Boolean)
                        return XrStubRoutes.startService(worker, (Intent) args[1], (Boolean) args[3]);
                    if ("stopService".equals(operation))
                        return XrStubRoutes.stopService(worker, (Intent) args[1]) ? 1 : 0;
                }
            }
            // ActivityThread has already tried its live local/imported providers.
            // Returning no holder preserves a private miss without contacting AMS.
            if (guest != null && "getContentProvider".equals(method.getName()) && args != null && args.length == 5
                    && args[2] instanceof String && args[3] instanceof Integer && args[4] instanceof Boolean
                    && "android.app.ContentProviderHolder".equals(method.getReturnType().getName())
                    && XrProcessProviders.isPrivateAuthority(guest, (String) args[2])) {
                return null;
            }
            // A Framework-created service has the archive's ContextImpl. Only
            // the actual registered host can own its dynamic receivers. Keep
            // the feature, permission, flags, UID and user untouched.
            if (guest != null && args != null && args.length >= 2
                    && ("registerReceiverWithFeature".equals(method.getName())
                        || "registerReceiver".equals(method.getName()))
                    && method.getParameterTypes()[1] == String.class
                    && host != null && !host.isEmpty()) {
                int filter = args.length - 4;
                XrStubContext panel = filter > 2 && args[filter] instanceof XrStubContext.PanelFilter
                        ? ((XrStubContext.PanelFilter) args[filter]).owner : null;
                if (!guest.equals(args[1]) && !(host.equals(args[1]) && panel != null && guest.equals(panel.mPkg)))
                    return method.invoke(system, args);
                args = args.clone();
                args[1] = host;
                String scope = worker == null ? null : receiverScope(guest);
                if (filter > 2 && args[filter] instanceof IntentFilter) {
                    IntentFilter copy = new IntentFilter((IntentFilter) args[filter]);
                    if (scope != null && args[filter - 1] != null && XrRuntime.scopeReceiver(
                            args[filter - 1], guest, scope, host, panel)) {
                        copy.addCategory(scope);
                        copy.addCategory(scope + ".added");
                    }
                    args[filter] = copy;
                }
            }
            // Preserve the caller's notification, flags and type. Android
            // validates these against the actual registered service.
            if (args != null && args.length >= 2 && args[1] instanceof LocalServiceToken
                    && ("setServiceForeground".equals(method.getName())
                        || "getForegroundServiceType".equals(method.getName()))) {
                Object[] request = args.clone();
                if (!routeForeground((IBinder) args[1], request)) {
                    if (method.getReturnType() == int.class) return 0;
                    return null;
                }
                return method.invoke(system, request);
            }
            // ActivityThread attaches this manager before invoking onCreate.
            // stopServiceToken carries the token in argument 1, unlike the
            // lifecycle receipts below. Never send a local token to AMS.
            if ("stopServiceToken".equals(method.getName()) && args != null
                    && args.length >= 2 && args[1] instanceof LocalServiceToken) {
                if (args.length != 3 || !(args[2] instanceof Integer)) return false;
                return requestStop((IBinder) args[1], (Integer) args[2]);
            }
            if (args != null && args.length >= 2 && args[0] instanceof LocalServiceToken) {
                IBinder token = (IBinder) args[0];
                String name = method.getName();
                boolean main = Looper.myLooper() == Looper.getMainLooper();
                if ("publishService".equals(name) || "unbindFinished".equals(name)) {
                    boolean publish = "publishService".equals(name);
                    if (!main || !(args[1] instanceof Intent)
                            || !bindingReturned(token, (Intent) args[1], publish ? PUBLISHED : UNBIND_FINISHED,
                                    publish ? (IBinder) args[2] : null))
                        Log.w("XrGame", "Unmatched local binding " + name);
                    return null;
                }
                if ("serviceDoneExecuting".equals(name)) {
                    if (!main || args.length < 4) {
                        Log.w("XrGame", "Unexpected local service completion");
                        return null;
                    }
                    int kind = (Integer) args[1];
                    Intent request = args.length > 4 && args[4] instanceof Intent ? (Intent) args[4] : null;
                    if (bindingReturned(token, request, kind, null)) return null;
                    if (kind == 0) createReturned(token);
                    else if (kind == 1) serviceReturned(token, (Integer) args[2]);
                    else if (kind != 2) Log.w("XrGame", "Unmatched local completion " + kind);
                    // A target STOP has no AMS registration to retire.
                    Log.i("XrGame", "Local service completion kind=" + kind);
                    return null;
                }
            }
            if ("publishService".equals(method.getName()) && args != null && args.length == 3
                    && args[0] instanceof IBinder && args[1] instanceof Intent
                    && args[2] == null && Looper.myLooper() == Looper.getMainLooper()) {
                StubService owner = publicationOwner((IBinder) args[0]);
                if (owner != null) {
                    Object[] publication = args.clone();
                    if (owner.publishBinding((IBinder) args[0], (Intent) args[1], binder -> {
                        publication[2] = binder;
                        try {
                            method.invoke(system, publication);
                            Log.i("XrGame", "Framework published target binder=" + (binder != null));
                        } catch (ReflectiveOperationException error) {
                            Log.e("XrGame", "Framework publishService failed", error);
                        }
                    })) return null;
                }
            }
            Object result = method.invoke(system, args);
            // Only a normal return is observable. CREATE, START and STOP
            // identify distinct transitions, even for the same token.
            if (routing != null && routing == active && "serviceDoneExecuting".equals(method.getName()) && args != null
                    && (args.length == 4 || args.length == 5)
                    && args[0] instanceof IBinder && args[1] instanceof Integer
                    && args[2] instanceof Integer && args[3] instanceof Integer) {
                if ((Integer) args[1] == 1)
                    serviceReturned((IBinder) args[0], (Integer) args[2]);
                else if ((Integer) args[1] == 2)
                    stopReturned((IBinder) args[0]);
            }
            return result;
        } catch (InvocationTargetException error) {
            throw error.getCause();
        }
    }
}
