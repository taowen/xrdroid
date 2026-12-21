// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.*;
import android.content.*;
import android.content.pm.*;
import android.os.*;
import android.util.AtomicFile;
import android.util.Log;
import dalvik.system.PathClassLoader;
import java.io.*;

/** The system owns Activity attachment, window tokens, lifecycle, and dispatch.
 * Guest code shares the app UID. Only use this path for explicitly trusted apps.
 */
public final class XrComponentFactory extends AppComponentFactory {
    private static final String SLOT = "com.xrdroid.venture.XrGameActivity";
    private static final String PANEL = "com.xrdroid.venture.XrPanelActivity";
    private static XrComponentSlots slots;
    private static final String ORIGINAL_PACKAGE = "com.xrdroid.venture.ORIGINAL_PACKAGE";
    private static final String ORIGINAL_COMPONENT = "com.xrdroid.venture.ORIGINAL_COMPONENT";
    private static final String PAYLOAD = "com.xrdroid.venture.PAYLOAD";
    private static final String TARGET = "com.xrdroid.venture.TARGET";
    private static final String EXTRA = "com.xrdroid.venture.GAME";
    private static final String TAG = "XrGame";
    private static final String SELECTED = "xr-selection";
    private static final String PROCESS = XrProcesses.MAIN;
    static final String STARTUP = PROCESS + ".game.init";
    private static String selected, activity, applicationClass, session, rootSlot;
    static String sessionId() { return session; }
    private static final String SESSION = "com.xrdroid.venture.SESSION";
    private static File folder;
    private static XrGuestContext context;

    public static Context guestContext(Context base) {
        if (context == null) {
            slots = new XrComponentSlots(base, session);
            context = new XrGuestContext(base, folder, slots);
        }
        return context.getBaseContext() == base ? context : new XrGuestContext(base, context);
    }

    // ActivityThread.handleReceiver casts Application.getBaseContext() to
    // ContextImpl. Keep ContextWrapper's delegation through the guest context,
    // but expose the actual framework base for that contract.
    public static Context applicationBase(Context base) {
        return base instanceof XrGuestContext ? ((XrGuestContext) base).getBaseContext() : base;
    }

    private static native void restrictProcess();
    private static native void pinGame(String path);

    private static String rootName(boolean panel, int mode) throws IOException {
        if (mode < 0 || mode >= XrSlots.ACTIVITIES.length) throw new IOException("Unknown launch mode " + mode);
        return (panel ? PANEL : SLOT) + (mode == 0 ? "" : Integer.toString(mode));
    }

    private static boolean isRoot(String name) {
        return name.startsWith(PANEL) || name.startsWith(SLOT);
    }

    static java.util.List<ActivityManager.AppTask> tasks(Context host, String pkg) throws IOException {
        java.util.List<ActivityManager.AppTask> tasks = new java.util.ArrayList<>();
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        for (ActivityManager.AppTask task : manager.getAppTasks()) {
            ComponentName root = task.getTaskInfo().baseActivity;
            if (root == null || !PROCESS.equals(root.getPackageName())) continue;
            String name = root.getClassName();
            if ((isRoot(name) || name.startsWith(XrComponentSlots.ACTIVITY))
                    && pkg.equals(selectedPackage(host))) tasks.add(task);
        }
        return tasks;
    }

    static ActivityManager.AppTask activeTask(Context host, String pkg) throws IOException {
        java.util.List<ActivityManager.AppTask> tasks = tasks(host, pkg);
        return tasks.isEmpty() ? null : tasks.get(0);
    }

    static boolean resumeExisting(Activity host, String pkg) throws IOException {
        ActivityManager.AppTask task = activeTask(host, pkg);
        if (task != null) {
            task.moveToFront();
            host.finish();
            return true;
        }
        if (guestRunning(host)) throw new IOException("请先退出正在运行的应用，再启动其他应用。");
        return false;
    }

    static boolean guestRunning(Context host) {
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        java.util.List<ActivityManager.RunningAppProcessInfo> processes = manager.getRunningAppProcesses();
        if (processes != null) for (ActivityManager.RunningAppProcessInfo process : processes) {
            if (PROCESS.equals(process.processName) || XrProcesses.workerIndex(process.processName) >= 0) return true;
        }
        return false;
    }

    static void launch(Activity host, PackageInfo game, XrInspection.Entry launch) throws IOException {
        String entry = launch.name;
        boolean panel = launch.panel;
        String pkg = game.packageName;
        if (resumeExisting(host, pkg)) return;
        if (Build.VERSION.SDK_INT < 30) throw new IOException("需要 Android 11 或更新版本");
        int mode = -1;
        if (game.activities != null) for (ActivityInfo info : game.activities) {
            if (entry.equals(info.name)) {
                if (!info.enabled || !info.exported ||
                        !launch.implementation.equals(info.targetActivity == null ? info.name : info.targetActivity))
                    throw new IOException("Invalid private launcher: " + entry);
                mode = info.launchMode;
                break;
            }
        }
        String root = rootName(panel, mode);
        String id = java.util.UUID.randomUUID().toString();
        AtomicFile state = new AtomicFile(new File(host.getFilesDir(), SELECTED));
        FileOutputStream stream = state.startWrite();
        try {
            DataOutputStream out = new DataOutputStream(stream);
            out.writeUTF(pkg);
            out.writeUTF(entry);
            out.writeUTF(game.applicationInfo.className == null ? "" : game.applicationInfo.className);
            out.writeUTF(id);
            out.writeBoolean(panel);
            out.writeInt(mode);
            out.writeUTF(launch.implementation);
            out.flush();
            state.finishWrite(stream);
        } catch (IOException e) {
            state.failWrite(stream);
            throw e;
        }
        Intent intent = new Intent(Intent.ACTION_MAIN).setClassName(host, root)
                .addCategory(panel ? Intent.CATEGORY_LAUNCHER : "org.khronos.openxr.intent.category.IMMERSIVE_HMD")
                .putExtra(EXTRA, pkg).putExtra(SESSION, id).putExtra(TARGET, entry).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        host.startActivity(intent);
        host.finish();
    }

    private static final class Selection {
        final String pkg, entry, application, id, root, implementation;

        Selection(File files) throws IOException {
            AtomicFile state = new AtomicFile(new File(files, SELECTED));
            try (DataInputStream in = new DataInputStream(state.openRead())) {
                pkg = in.readUTF();
                entry = in.readUTF();
                application = in.readUTF();
                id = in.available() == 0 ? "legacy-" + pkg : in.readUTF();
                root = in.available() == 0 ? null : rootName(in.readBoolean(), in.available() == 0 ? 0 : in.readInt());
                implementation = in.available() == 0 ? entry : in.readUTF();
            }
        }
    }

    static String selectedPackage(Context context) throws IOException {
        return new Selection(context.getFilesDir()).pkg;
    }

    @Override public ClassLoader instantiateClassLoader(ClassLoader cl, ApplicationInfo info) {
        boolean worker = XrProcesses.workerIndex(Application.getProcessName()) >= 0;
        if (!worker && !PROCESS.equals(Application.getProcessName())) return cl;
        File files = new File(info.dataDir, "files");
        final Selection current;
        try { current = new Selection(files); }
        catch (IOException e) { throw new IllegalStateException("Cannot read private session", e); }
        if (!worker) XrLaunchStatus.begin(files, current.id);
        try {
            XrLaunchStatus.enter("加载原生库");
            System.loadLibrary("venture");
            XrLaunchStatus.enter("进程限制");
            restrictProcess();
            XrLaunchStatus.enter("加载应用");
            ClassLoader guest = loadGuest(cl, files, current);
            XrLaunchStatus.enter("创建 Application");
            return guest;
        } catch (RuntimeException | LinkageError e) {
            XrLaunchStatus.failed(e);
            throw e;
        }
    }

    static String takeLaunchError(Context host) {
        if (Build.VERSION.SDK_INT < 30 || !new File(host.getFilesDir(), SELECTED).isFile()) return null;
        try {
            Selection current = new Selection(host.getFilesDir());
            String message = XrLaunchStatus.take(host, current.id);
            return message == null ? null : current.pkg + "\n" + message;
        } catch (IOException e) {
            Log.w(TAG, "Cannot read private selection", e);
            return null;
        }
    }

    private static ClassLoader loadGuest(ClassLoader cl, File files, Selection current) {
        try {
            rootSlot = current.root;
            selected = current.pkg;
            activity = current.entry;
            applicationClass = current.application;
            session = current.id;
            if (!selected.matches("[A-Za-z0-9_]+(\\.[A-Za-z0-9_]+)+")) throw new IOException("Invalid game");
            folder = new File(new File(files, "xrdroid"), selected);
            pinGame(folder.getPath());
            File runtime = new File(folder, ".runtime");
            File apk = new File(runtime, "game.apk");
            if (!apk.isFile() || apk.canWrite()) throw new IOException("Game image must be read-only");
            String libraries = new File(runtime, "lib").getPath();
            Log.i(TAG, "Loading " + selected + " " + activity + " from " + apk);
            ClassLoader guest = new PathClassLoader(apk.getPath(), libraries, cl);
            XrComponentLoader.bind(Class.forName(current.implementation, false, guest).asSubclass(Activity.class));
            if (!applicationClass.isEmpty())
                XrComponentLoader.bind(Class.forName(applicationClass, false, guest).asSubclass(Application.class));
            return guest;
        } catch (IOException | ClassNotFoundException e) { throw new IllegalStateException(e); }
    }

    @Override public Application instantiateApplication(ClassLoader cl, String name)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (folder == null) return super.instantiateApplication(cl, name);
        if (!applicationClass.isEmpty()) {
            Class<?> bound = XrComponentLoader.bind(cl.loadClass(applicationClass).asSubclass(Application.class));
            return super.instantiateApplication(bound.getClassLoader(), bound.getName());
        }
        return new LocalApplication();
    }

    static ActivityInfo declaredActivity(String name) {
        if (context.archive.activities != null) for (ActivityInfo info : context.archive.activities)
            if (info.enabled && info.name.equals(name)) return info;
        return null;
    }

    static ActivityInfo hostedActivity(String name) {
        if (name.equals(rootSlot)) return declaredActivity(activity);
        if (name.startsWith(XrComponentSlots.ACTIVITY)) return declaredActivity(slots.target(name));
        return null;
    }

    public static Intent route(Intent intent) {
        ComponentName target = intent.getComponent();
        if (context == null) return intent;
        String pkg = target == null ? intent.getPackage() : target.getPackageName();
        if (!PROCESS.equals(pkg) && !selected.equals(pkg)) return intent;
        ActivityInfo info;
        if (target == null) {
            String mime = intent.resolveTypeIfNeeded(context.getContentResolver());
            java.util.List<ResolveInfo> matches = context.activities.query(intent, mime, PackageManager.MATCH_DEFAULT_ONLY);
            ResolveInfo resolved = XrIntentFilters.resolve(matches);
            if (resolved == null && !matches.isEmpty())
                throw new ActivityNotFoundException("Ambiguous private activity: " + intent.getAction());
            info = resolved == null ? null : resolved.activityInfo;
        } else {
            info = declaredActivity(target.getClassName());
        }
        if (info == null) {
            if (pkg.equals(selected)) throw new ActivityNotFoundException(target == null ? intent.getAction() : target.toString());
            return intent;
        }
        String slot = info.name.equals(activity) && rootSlot != null ? rootSlot : slots.activity(info);
        Intent routed = new Intent(intent).setClassName(context, slot);
        if (selected.equals(intent.getPackage())) routed.setPackage(PROCESS);
        // Keep URI grants, data, flags and ClipData visible to Android. Only
        // extras move inside the envelope so no guest key is reserved.
        routed.replaceExtras((Bundle) null);
        routed.putExtra(ORIGINAL_PACKAGE, intent.getPackage());
        routed.putExtra(ORIGINAL_COMPONENT, target);
        if (intent.getExtras() != null) routed.putExtra(PAYLOAD, intent.getExtras());
        return routed.putExtra(EXTRA, selected).putExtra(SESSION, session).putExtra(TARGET, info.name);
    }

    private static final String RECEIVER = PROCESS + ".XrPrivateReceiver";
    private static final String DELIVERY = PROCESS + ".DELIVERY";

    private static ActivityInfo receiver(ComponentName component) {
        if (component == null || context == null) return null;
        if (!selected.equals(component.getPackageName()) && !PROCESS.equals(component.getPackageName())) return null;
        return context.receivers.declared(component.getClassName());
    }

    static Intent routeBroadcast(Intent intent) {
        ActivityInfo target = receiver(intent.getComponent());
        if (target == null && intent.getComponent() == null)
            return selected.equals(intent.getPackage()) ? new Intent(intent).setPackage(PROCESS) : intent;
        if (target == null && !selected.equals(intent.getComponent().getPackageName())) return intent;
        // Leave the action, data, flags and permissions to Android. The session
        // prevents a queued delivery from being forwarded to another import.
        return new Intent(intent).setPackage(null).setClassName(PROCESS, RECEIVER)
                .replaceExtras(new Bundle()).putExtra(DELIVERY, session).putExtra(TARGET, intent);
    }

    public static final class DroppedDelivery extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {}
    }

    @Override public BroadcastReceiver instantiateReceiver(ClassLoader cl, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (!RECEIVER.equals(name)) return super.instantiateReceiver(cl, name, intent);
        Startup.lifecycle.receiverStarted();
        if (session == null || intent == null || !session.equals(intent.getStringExtra(DELIVERY)))
            return new DroppedDelivery();
        Intent original = intent.getParcelableExtra(TARGET);
        if (original == null) return new DroppedDelivery();
        original.setExtrasClassLoader(cl);
        ActivityInfo info = receiver(original.getComponent());
        if (info == null || !info.enabled) return new DroppedDelivery();
        intent.replaceExtras(original).setPackage(original.getPackage()).setComponent(original.getComponent());
        intent.setExtrasClassLoader(cl);
        Class<?> bound = XrComponentLoader.bind(cl.loadClass(info.name).asSubclass(BroadcastReceiver.class));
        return super.instantiateReceiver(bound.getClassLoader(), bound.getName(), intent);
    }

    public static Intent deliverService(Intent intent) {
        return context.services.deliver(intent);
    }

    @Override public Service instantiateService(ClassLoader cl, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (context != null && name.startsWith(XrComponentSlots.SERVICE)) {
            Class<?> bound = XrComponentLoader.bind(cl.loadClass(context.services.resolve(name)).asSubclass(Service.class));
            return super.instantiateService(bound.getClassLoader(), bound.getName(), intent);
        }
        return super.instantiateService(cl, name, intent);
    }

    private static boolean matches(String name, Intent intent) {
        if (intent == null || session == null || !session.equals(intent.getStringExtra(SESSION))
                || !selected.equals(intent.getStringExtra(EXTRA))) return false;
        ComponentName component = intent.getComponent();
        if (component == null || !PROCESS.equals(component.getPackageName())
                || !name.equals(component.getClassName())) return false;
        String expected = name.equals(rootSlot) ? activity :
                name.startsWith(XrComponentSlots.ACTIVITY) ? slots.target(name) : null;
        if (expected == null || !expected.equals(intent.getStringExtra(TARGET))) return false;
        ComponentName original = intent.getParcelableExtra(ORIGINAL_COMPONENT);
        return original == null || (expected.equals(original.getClassName())
                && (PROCESS.equals(original.getPackageName()) || selected.equals(original.getPackageName())));
    }

    // The caller-aware overload may call onNewIntent(Intent) again. Mark
    // only the validated, in-memory copy; a parcelled Intent must revalidate.
    private static final class DeliveredIntent extends Intent {
        final String slot, sessionId;
        DeliveredIntent(String slot, Intent envelope, ClassLoader loader) {
            super(envelope);
            this.slot = slot;
            this.sessionId = session;
            ComponentName original = envelope.getParcelableExtra(ORIGINAL_COMPONENT);
            String pkg = envelope.getStringExtra(ORIGINAL_PACKAGE);
            // Android resolves implicit launches before handing them to the Activity.
            setComponent(original != null ? original : new ComponentName(
                    pkg != null ? pkg : selected, envelope.getStringExtra(TARGET)));
            setPackage(pkg);
            replaceExtras(envelope.getBundleExtra(PAYLOAD));
            setExtrasClassLoader(loader);
        }
    }

    public static Intent deliver(Activity receiver, Intent intent) {
        String slot = receiver.getComponentName().getClassName();
        if (intent instanceof DeliveredIntent) {
            DeliveredIntent delivered = (DeliveredIntent) intent;
            return slot.equals(delivered.slot) && session != null && session.equals(delivered.sessionId)
                    ? delivered : null;
        }
        if (intent == null) return null;
        intent.setExtrasClassLoader(receiver.getClassLoader());
        if (!matches(slot, intent)) return null;
        return new DeliveredIntent(slot, intent, receiver.getClassLoader());
    }

    private static final class ExpiredActivity extends Activity {
        @Override protected void onCreate(Bundle state) {
            super.onCreate(null);
            finish();
        }
    }

    @Override public Activity instantiateActivity(ClassLoader cl, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        boolean child = name.startsWith(XrComponentSlots.ACTIVITY);
        if (!child && !isRoot(name)) return super.instantiateActivity(cl, name, intent);
        if (intent != null) intent.setExtrasClassLoader(cl);
        if (!matches(name, intent)) {
            Log.w(TAG, "Discarding expired private activity: " + name);
            return new ExpiredActivity();
        }
        XrLaunchStatus.enter("打开首个页面");
        ActivityInfo target = hostedActivity(name);
        if (target == null) throw new ActivityNotFoundException("Invalid private target");
        String type = target.targetActivity == null ? target.name : target.targetActivity;
        Log.i(TAG, "Instantiating " + type);
        Class<?> bound = XrComponentLoader.bind(cl.loadClass(type).asSubclass(Activity.class));
        return super.instantiateActivity(bound.getClassLoader(), bound.getName(), intent);
    }

    // A declared Application always takes precedence. The framework calls
    // attachBaseContext and onCreate on that instance, including custom SDKs.
    private static final class LocalApplication extends Application {
        @Override public Context getBaseContext() {
            return applicationBase(super.getBaseContext());
        }
        @Override protected void attachBaseContext(Context base) {
            super.attachBaseContext(guestContext(base));
        }
    }

    @Override public ContentProvider instantiateProvider(ClassLoader cl, String name)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (name.startsWith(XrProcesses.PROVIDER) && folder != null) return new Startup();
        return super.instantiateProvider(cl, name);
    }

    // Installed by ActivityThread after Application.attach and before Application.onCreate.
    public static final class Startup extends ContentProvider {
        private static final XrGameLifecycle lifecycle = new XrGameLifecycle();

        @Override public boolean onCreate() {
            Application app = (Application) getContext().getApplicationContext();
            if (context == null) guestContext(app.getBaseContext());
            XrLaunchStatus.enter("注册应用组件");
            if (XrProcesses.workerIndex(Application.getProcessName()) >= 0) context.providers.install(app);
            else lifecycle.install(app, context, activity);
            XrLaunchStatus.enter("执行 Application.onCreate");
            return true;
        }
        @Override public Bundle call(String method, String pkg, Bundle extras) {
            if (Binder.getCallingUid() != android.os.Process.myUid()) return null;
            if ("provider".equals(method)) {
                if (!session.equals(pkg) || extras == null ||
                        !(context.providers.resolver instanceof XrContentResolver)) return null;
                return ((XrContentResolver) context.providers.resolver).exportLocal(extras.getString("name"));
            }
            if (!"exit".equals(method)) return slots.workers.dispatch(method, pkg, extras, context, slots);
            if (!selected.equals(pkg) || !PROCESS.equals(Application.getProcessName())) return null;
            lifecycle.requestExit();
            return Bundle.EMPTY;
        }
        @Override public android.database.Cursor query(android.net.Uri uri, String[] projection,
                String selection, String[] args, String order) { return null; }
        @Override public String getType(android.net.Uri uri) { return null; }
        @Override public android.net.Uri insert(android.net.Uri uri, ContentValues v) { return null; }
        @Override public int update(android.net.Uri uri, ContentValues v, String s, String[] a) { return 0; }
        @Override public int delete(android.net.Uri uri, String s, String[] a) { return 0; }
    }
}
