// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import com.sanbuff.stub.StubService;
import com.sanbuff.stub.StubReceiverBase;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.ParameterizedType;
import java.lang.reflect.Type;
import java.util.List;

/** Stub process IAM transaction policy. The native IAM endpoint installed
 * into ActivityManager.IActivityManagerSingleton dispatches registered
 * transactions here while keeping the public Stub$Proxy shape. */
final class XrActivityManager {
    // ActivityThread requires a distinct IBinder for each local Service.
    // Only the host registration was issued by ActivityManager.
    private static final class LocalServiceToken extends android.os.Binder {}

    private static volatile String activeGuest;
    private static volatile String activeHost;
    private static volatile Context activeWorker;
    private static volatile Object backend;
    private static volatile Class<?> apiClass;
    private static volatile XrExitHistory history;
    private static volatile android.app.Application receiverHost;

    private static native IBinder createEndpoint(Context worker, String host, String guest, Object system);
    private static native void clearEndpoint();

    static IBinder nativeCreateEndpoint(Context worker, String host, String guest, Object system) {
        return createEndpoint(worker, host, guest, system);
    }

    // 0x2e0a5c: native app init installs the endpoint and publishes state here.
    static synchronized void activate(String guest, String host, Context worker, Object system) {
        if (guest == null || guest.isEmpty() || host == null || host.isEmpty()) return;
        try {
            Class<?> api = Class.forName("android.app.IActivityManager");
            activeGuest = guest;
            activeHost = host;
            activeWorker = worker;
            backend = system;
            apiClass = api;
            history = new XrExitHistory(api);
        } catch (ReflectiveOperationException | RuntimeException | LinkageError error) {
            Log.w("XrGame", "Activity manager state unavailable", error);
        }
    }

    private static boolean observeWorker(android.app.Application app) {
        if (app == null) return false;
        receiverHost = app;
        return activeGuest != null;
    }

    static boolean observesReceiverFinish() { return receiverHost != null; }

    // sendFinished holds the PendingResult monitor. Claim under the publication
    // lock, then bootstrap on main outside both monitors. If dispatch fails,
    // return the original completion to Android exactly once.
    private static boolean finishStub(Method method, Object[] args, IBinder token) {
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
                        invokeSystem(method, args);
                    } catch (ReflectiveOperationException error) {
                        Log.e("XrGame", "Pending receiver completion failed", error);
                    }
                }
            }
        });
    }

    static boolean published() { return activeGuest != null; }

    static boolean routesPackageBroadcast(Intent source) {
        String guest = activeGuest;
        Context worker = activeWorker;
        return guest != null && worker != null && source != null
                && source.getComponent() == null && guest.equals(source.getPackage())
                && XrStubRoutes.isGuestTarget(source);
    }

    static synchronized void discard(String guest) {
        if (guest != null && guest.equals(activeGuest)) {
            activeGuest = null;
            activeWorker = null;
            clearEndpoint();
        }
    }

    static synchronized boolean install(String guest, Context context, String role) {
        String host = context.getPackageName();
        if (guest == null || guest.isEmpty() || guest.equals(host)) return false;
        if (activeGuest != null)
            return activeGuest.equals(guest) && host.equals(activeHost);
        try {
            Class<?> api = Class.forName("android.app.IActivityManager");
            Field field = ActivityManager.class.getDeclaredField("IActivityManagerSingleton");
            field.setAccessible(true);
            Object singleton = field.get(null);
            Class<?> type = Class.forName("android.util.Singleton");
            Field instance = type.getDeclaredField("mInstance");
            instance.setAccessible(true);
            boolean route = "svcstub".equals(role) || "rcvstub".equals(role)
                    || context instanceof com.sanbuff.stub.StubActivity && !(context instanceof XrImmersiveActivity);
            Context worker = route ? context.getApplicationContext() : null;
            synchronized (singleton) {
                Object system = type.getMethod("get").invoke(singleton);
                if (!api.isInstance(system)) throw new IllegalStateException("Missing activity manager");
                IBinder endpoint = nativeCreateEndpoint(context.getApplicationContext(), host, guest, system);
                if (endpoint == null) return false;
                Class<?> stub = Class.forName("android.app.IActivityManager$Stub");
                Method asInterface = stub.getDeclaredMethod("asInterface", IBinder.class);
                asInterface.setAccessible(true);
                Object proxy = asInterface.invoke(null, endpoint);
                if (proxy == null) return false;
                instance.set(singleton, proxy);
                backend = system;
                apiClass = api;
                history = new XrExitHistory(api);
                activeGuest = guest;
                activeHost = host;
                activeWorker = worker;
                return true;
            }
        } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
            Log.w("XrGame", "Activity manager endpoint unavailable", e);
            return false;
        }
    }

    // Only completions for an in-flight local target are consumed here.
    // Host registration and unrelated system transactions always pass through.
    private static final int PUBLISHED = -1;
    private static final int UNBIND_FINISHED = -2;

    private static native StubService publicationOwner(IBinder token);
    private static native boolean routeForeground(IBinder token, Object[] request);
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
    private static String receiverScope(String guest) {
        String session = XrStubRoutes.sessionId();
        String host = activeHost;
        if (session == null || session.isEmpty() || guest == null || host == null) return null;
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
    private static final class WorkerChain extends BroadcastReceiver {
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
            return invokeSystem(method, args);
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
                    invokeSystem(method, args);
                } else send();
            } catch (ReflectiveOperationException error) {
                Log.e("XrGame", "Private ordered broadcast continuation failed", error);
            }
        }
    }

    // A worker ContextImpl reaches ActivityManager without XrStubContext.
    private static Object workerBroadcast(Context worker, String guest, Method method, Object[] args)
            throws ReflectiveOperationException {
        String host = activeHost;
        int index = "broadcastIntentWithFeature".equals(method.getName()) ? 2 : 1;
        int end = args.length;
        if (end < index + 12 || method.getReturnType() != int.class
                || !(args[index] instanceof Intent) || !(args[end - 3] instanceof Boolean)
                || !Boolean.FALSE.equals(args[end - 2]) || !(args[end - 1] instanceof Integer))
            return invokeSystem(method, args);
        Intent source = (Intent) args[index];
        boolean ordered = (Boolean) args[end - 3];
        Object endpoint = args[index + 2];
        if (!XrStubRoutes.isGuestTarget(source) || (!ordered && endpoint != null))
            return invokeSystem(method, args);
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
            return invokeSystem(method, routed);
        }
        if (ordered && targets.size() > 1)
            return new WorkerChain(worker, method, routed, index, targets, registeredAbort).send();
        Object result = 0;
        for (Intent target : targets) {
            routed[index] = target;
            result = invokeSystem(method, routed);
        }
        return result;
    }

    private static Object invokeSystem(Method method, Object[] args) throws ReflectiveOperationException {
        try {
            return method.invoke(backend, args);
        } catch (InvocationTargetException error) {
            Throwable cause = error.getCause();
            if (cause instanceof ReflectiveOperationException) throw (ReflectiveOperationException) cause;
            if (cause instanceof RuntimeException) throw (RuntimeException) cause;
            if (cause instanceof Error) throw (Error) cause;
            throw error;
        }
    }

    private static Method findMethod(String name, int argc) throws ClassNotFoundException {
        Class<?> api = apiClass != null ? apiClass : Class.forName("android.app.IActivityManager");
        for (Method method : api.getMethods())
            if (method.getName().equals(name) && method.getParameterCount() == argc) return method;
        return null;
    }

    private static int argCount(String name) {
        switch (name) {
            case "registerReceiver": return 7;
            case "registerReceiverWithFeature": return 9;
            case "unregisterReceiver": return 1;
            case "broadcastIntent": return 13;
            case "broadcastIntentWithFeature": return 16;
            case "finishReceiver": return 6;
            case "getContentProvider": return 5;
            case "publishContentProviders": return 2;
            case "startService": return 7;
            case "stopService": return 4;
            case "stopServiceToken": return 3;
            case "publishService": return 3;
            case "setServiceForeground": return 6;
            case "getForegroundServiceType": return 2;
            case "serviceDoneExecuting": return 5;
            case "unbindFinished": return 2;
            case "getIntentSender": return 10;
            case "getIntentSenderWithFeature": return 11;
            default: return -1;
        }
    }

    private static Object readInterface(Parcel in, Class<?> type) throws Exception {
        IBinder binder = in.readStrongBinder();
        if (binder == null) return null;
        Class<?> stub = Class.forName(type.getName() + "$Stub");
        Method asInterface = stub.getMethod("asInterface", IBinder.class);
        asInterface.setAccessible(true);
        return asInterface.invoke(null, binder);
    }

    private static Object readParcelable(Parcel in, Class<?> type) throws Exception {
        Field creator = type.getField("CREATOR");
        android.os.Parcelable.Creator<?> value = (android.os.Parcelable.Creator<?>) creator.get(null);
        return in.readTypedObject(value);
    }

    private static Object readArg(Parcel in, Method method, int index) throws Exception {
        Class<?> type = method.getParameterTypes()[index];
        if (type == String.class) return in.readString();
        if (type == int.class) return in.readInt();
        if (type == boolean.class) return in.readBoolean();
        if (type == long.class) return in.readLong();
        if (type == String[].class) return in.createStringArray();
        if (type == Intent[].class) return in.createTypedArray(Intent.CREATOR);
        if (android.os.IInterface.class.isAssignableFrom(type)) return readInterface(in, type);
        if (List.class.isAssignableFrom(type)) {
            Type generic = method.getGenericParameterTypes()[index];
            if (generic instanceof ParameterizedType) {
                ParameterizedType parameterized = (ParameterizedType) generic;
                Type element = parameterized.getActualTypeArguments()[0];
                if (element instanceof Class<?>) {
                    Class<?> elementClass = (Class<?>) element;
                    Field creator = elementClass.getField("CREATOR");
                    android.os.Parcelable.Creator<?> value =
                            (android.os.Parcelable.Creator<?>) creator.get(null);
                    return in.createTypedArrayList(value);
                }
            }
            throw new IllegalArgumentException("Unsupported list argument " + generic);
        }
        if (android.os.Parcelable.class.isAssignableFrom(type)) return readParcelable(in, type);
        throw new IllegalArgumentException("Unsupported argument type " + type);
    }

    private static void writeResult(Parcel out, Method method, Object result) throws Exception {
        out.writeNoException();
        Class<?> type = method.getReturnType();
        if (type == void.class) return;
        if (type == int.class) { out.writeInt((Integer) result); return; }
        if (type == boolean.class) { out.writeBoolean((Boolean) result); return; }
        if (type == long.class) { out.writeLong((Long) result); return; }
        if (type == IBinder.class) { out.writeStrongBinder((IBinder) result); return; }
        if (android.os.IInterface.class.isAssignableFrom(type)) {
            out.writeStrongInterface((android.os.IInterface) result);
            return;
        }
        if (android.os.Parcelable.class.isAssignableFrom(type)) {
            out.writeTypedObject((android.os.Parcelable) result, 1);
            return;
        }
        throw new IllegalArgumentException("Unsupported result type " + type);
    }

    // Called from the native IAM transaction dispatcher. Decode the AIDL
    // arguments, run the existing policy path and write the complete reply.
    static boolean dispatchParcel(String operation, Parcel in, Parcel out) throws Throwable {
        int count = argCount(operation);
        if (count < 0) return false;
        Method method = findMethod(operation, count);
        if (method == null) throw new NoSuchMethodException(operation);
        Object[] args = new Object[count];
        for (int i = 0; i < count; ++i) args[i] = readArg(in, method, i);
        Object result = dispatchOperation(operation, method, args);
        writeResult(out, method, result);
        return true;
    }

    private static Object dispatchOperation(String operation, Method method, Object[] args) throws Throwable {
        if ("finishReceiver".equals(operation) && args != null && args.length == 6) {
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
        String guest = activeGuest;
        String host = activeHost;
        Context worker = activeWorker;
        if (guest != null && history != null && history.matches(method, args, guest, host))
            return history.empty();
        // Both IActivityManager variants take (type, creatorPackage, ...).
        if (guest != null && args != null && args.length >= 2
                && args[0] instanceof Integer && guest.equals(args[1])
                && ("getIntentSender".equals(operation)
                    || "getIntentSenderWithFeature".equals(operation))) {
            args = args.clone();
            args[1] = host;
        }
        try {
            if (worker != null && args != null) {
                if ("broadcastIntentWithFeature".equals(operation) || "broadcastIntent".equals(operation)) {
                    return workerBroadcast(worker, guest, method, args);
                }
                if (args.length >= 4 && args[1] instanceof Intent
                        && XrStubRoutes.isGuestTarget((Intent) args[1])) {
                    if ("startService".equals(operation) && args[3] instanceof Boolean)
                        return XrStubRoutes.startService(worker, (Intent) args[1], (Boolean) args[3]);
                    if ("stopService".equals(operation))
                        return XrStubRoutes.stopService(worker, (Intent) args[1]) ? 1 : 0;
                }
            }
            if (guest != null && "getContentProvider".equals(operation) && args != null && args.length == 5
                    && args[2] instanceof String && args[3] instanceof Integer && args[4] instanceof Boolean
                    && "android.app.ContentProviderHolder".equals(method.getReturnType().getName())
                    && XrProcessProviders.ownsAuthority(guest, (String) args[2])) {
                return null;
            }
            if (guest != null && args != null && args.length >= 2
                    && ("registerReceiverWithFeature".equals(operation)
                        || "registerReceiver".equals(operation))
                    && method.getParameterTypes()[1] == String.class
                    && host != null && !host.isEmpty()) {
                int filter = args.length - 4;
                XrStubContext panel = filter > 2 && args[filter] instanceof XrStubContext.PanelFilter
                        ? ((XrStubContext.PanelFilter) args[filter]).owner : null;
                if (!guest.equals(args[1]) && !(host.equals(args[1]) && panel != null && guest.equals(panel.mPkg)))
                    return invokeSystem(method, args);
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
            if (args != null && args.length >= 2 && args[1] instanceof LocalServiceToken
                    && ("setServiceForeground".equals(operation)
                        || "getForegroundServiceType".equals(operation))) {
                Object[] request = args.clone();
                if (!routeForeground((IBinder) args[1], request)) {
                    if (method.getReturnType() == int.class) return 0;
                    return null;
                }
                return invokeSystem(method, request);
            }
            if ("stopServiceToken".equals(operation) && args != null
                    && args.length >= 2 && args[1] instanceof LocalServiceToken) {
                if (args.length != 3 || !(args[2] instanceof Integer)) return false;
                return requestStop((IBinder) args[1], (Integer) args[2]);
            }
            if (args != null && args.length >= 2 && args[0] instanceof LocalServiceToken) {
                IBinder token = (IBinder) args[0];
                boolean main = Looper.myLooper() == Looper.getMainLooper();
                if ("publishService".equals(operation) || "unbindFinished".equals(operation)) {
                    boolean publish = "publishService".equals(operation);
                    if (!main || !(args[1] instanceof Intent)
                            || !bindingReturned(token, (Intent) args[1], publish ? PUBLISHED : UNBIND_FINISHED,
                                    publish ? (IBinder) args[2] : null))
                        Log.w("XrGame", "Unmatched local binding " + operation);
                    return null;
                }
                if ("serviceDoneExecuting".equals(operation)) {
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
                    Log.i("XrGame", "Local service completion kind=" + kind);
                    return null;
                }
            }
            if ("publishService".equals(operation) && args != null && args.length == 3
                    && args[0] instanceof IBinder && args[1] instanceof Intent
                    && args[2] == null && Looper.myLooper() == Looper.getMainLooper()) {
                StubService owner = publicationOwner((IBinder) args[0]);
                if (owner != null) {
                    Object[] publication = args.clone();
                    if (owner.publishBinding((IBinder) args[0], (Intent) args[1], binder -> {
                        publication[2] = binder;
                        try {
                            invokeSystem(method, publication);
                            Log.i("XrGame", "Framework published target binder=" + (binder != null));
                        } catch (ReflectiveOperationException error) {
                            Log.e("XrGame", "Framework publishService failed", error);
                        }
                    })) return null;
                }
            }
            Object result = invokeSystem(method, args);
            if (guest != null && "serviceDoneExecuting".equals(operation) && args != null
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
