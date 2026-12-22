// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.*;
import android.content.*;
import android.content.pm.*;
import android.os.*;
import android.util.Log;
import java.io.*;
import org.json.JSONObject;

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
    private static final String CATEGORY = "com.xrdroid.venture.MATCHED_CATEGORY";
    private static final String IMMERSIVE = "org.khronos.openxr.intent.category.IMMERSIVE_HMD";
    // Original launch Intent contract (Sanbuff MainActivity.doLaunch /
    // StubActivity). XRDroid publishes these exact fields so the C++ engine
    // sees one canonical launch description; TARGET_HOSTING explicitly marks
    // which side owns component creation.
    static final String TARGET = "com.xrdroid.venture.TARGET";
    private static final String TARGET_PACKAGE = "TARGET_PACKAGE";
    private static final String TARGET_CLASS = "TARGET_CLASS";
    private static final String TARGET_LABEL = "TARGET_LABEL";
    private static final String TARGET_APK = "TARGET_APK";
    private static final String TARGET_APP_CLASS = "TARGET_APP_CLASS";
    private static final String TARGET_NATIVE_DIR = "TARGET_NATIVE_DIR";
    private static final String TARGET_PROFILE = "TARGET_PROFILE";
    private static final String TARGET_HOSTING = "TARGET_HOSTING";
    // Android (XrComponentFactory) instantiates the guest Activity directly;
    // the native target_host reentry must not create a second virtual host.
    private static final String HOSTING_DIRECT = "direct";
    private static final String EXTRA = "com.xrdroid.venture.GAME";
    private static final String TAG = "XrGame";
    private static final String SELECTED = "xr-session.json";
    // Optional per-package xr-config.json may select a "deviceProfileId" to
    // keep slots of different virtual device configurations separate, matching
    // the original package + active DeviceProfile id key.  Without a configured
    // id every guest uses one stable default configuration.
    private static final String DEFAULT_DEVICE_PROFILE_ID = "default";
    private static final String PROCESS = XrProcesses.MAIN;
    static final String STARTUP = PROCESS + ".game.init";
    private static XrRuntime.Session active;
    static String sessionId() { return active == null ? null : active.id; }
    static String trace() { return active == null ? "session=none" : active.trace(); }
    private static final String SESSION = "com.xrdroid.venture.SESSION";
    private static File folder;
    private static XrGuestContext context;

    public static Context guestContext(Context base) {
        if (context == null) {
            slots = new XrComponentSlots(base, active.id);
            context = new XrGuestContext(base, folder, slots);
        }
        return context.getBaseContext() == base ? context : new XrGuestContext(base, context);
    }

    public static Context receiverContext(Context base) {
        // Registered deliveries use the application. Keep the restricted
        // Framework context for explicit manifest deliveries.
        return base instanceof Application && base == context.getApplicationContext()
                ? context : guestContext(base);
    }

    // ActivityThread.handleReceiver casts Application.getBaseContext() to
    // ContextImpl. Keep ContextWrapper's delegation through the guest context,
    // but expose the actual framework base for that contract.
    public static Context applicationBase(Context base) {
        return base instanceof XrGuestContext ? ((XrGuestContext) base).getBaseContext() : base;
    }

    private static native void pinGame(String path, String imageId);

    // Prepare the guest directory layout (Sanbuff 0x17e238) and install the
    // path table read by the native seccomp SIGSYS handler to map virtual
    // /data and external paths onto the private roots.  Called before the
    // process filter is armed and before any guest class is loaded.
    private static native void configureGuest(String pkg, String dataDir, String deviceDataDir,
            String externalFilesDir, String externalCacheDir, String obbDir);

    private static boolean isRoot(String name) {
        return name.startsWith(PANEL) || name.startsWith(SLOT);
    }

    static java.util.List<ActivityManager.AppTask> tasks(Context host, String pkg) throws IOException {
        java.util.List<ActivityManager.AppTask> tasks = new java.util.ArrayList<>();
        if (!new File(host.getFilesDir(), SELECTED).isFile()) return tasks;
        int[] ids = XrRuntime.taskIds(host.getFilesDir().getPath(), pkg);
        if (ids.length == 0) return tasks;
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        android.util.SparseArray<ActivityManager.AppTask> available = new android.util.SparseArray<>();
        for (ActivityManager.AppTask task : manager.getAppTasks()) {
            ActivityManager.RecentTaskInfo info;
            try { info = task.getTaskInfo(); }
            catch (IllegalArgumentException gone) { continue; }
            ComponentName root = info.baseActivity;
            if (root == null || !PROCESS.equals(root.getPackageName())) continue;
            String name = root.getClassName();
            if (isRoot(name) || name.startsWith(XrComponentSlots.ACTIVITY)) available.put(info.taskId, task);
        }
        for (int id : ids) {
            ActivityManager.AppTask task = available.get(id);
            if (task != null) tasks.add(task);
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

    // Original MainActivity.doLaunch keys the root slot by package plus the
    // active DeviceProfile id; the same key is used by the launcher and by
    // Startup in the guest process.
    private static int allocateRootSlot(String pkg, String profileId) {
        try {
            return XrEngine.nativeAllocateActIdx(pkg, profileId);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "nativeAllocateActIdx unavailable: " + error);
            return 0;
        }
    }

    private static String deviceProfileId(File packageFolder) {
        if (packageFolder == null) return DEFAULT_DEVICE_PROFILE_ID;
        File file = new File(packageFolder, "xr-config.json");
        if (!file.isFile()) return DEFAULT_DEVICE_PROFILE_ID;
        try {
            if (file.length() > 64 * 1024) return DEFAULT_DEVICE_PROFILE_ID;
            JSONObject config = new JSONObject(readText(file));
            String id = config.optString("deviceProfileId", "").trim();
            return id.isEmpty() ? DEFAULT_DEVICE_PROFILE_ID : id;
        } catch (Exception error) {
            Log.w(TAG, "Ignoring invalid private config: " + file, error);
            return DEFAULT_DEVICE_PROFILE_ID;
        }
    }

    private static String readText(File file) throws IOException {
        byte[] raw = new byte[(int) file.length()];
        int offset = 0;
        try (InputStream in = new FileInputStream(file)) {
            while (offset < raw.length) {
                int read = in.read(raw, offset, raw.length - offset);
                if (read < 0) break;
                offset += read;
            }
        }
        return new String(raw, 0, offset, java.nio.charset.StandardCharsets.UTF_8);
    }

    // Single launcher-owned description of the target component, shared by
    // the root launch Intent and every in-app routed Activity/Service Intent.
    // The canonical TARGET_* keys are what the native engine reads.
    private static Intent describeTarget(Intent intent, XrRuntime.Session session,
            String targetClass, String label, File packageFolder) {
        File runtime = new File(packageFolder, ".runtime");
        String name = label == null || label.isEmpty() ? session.pkg : label;
        return intent
                .putExtra(TARGET_PACKAGE, session.pkg)
                .putExtra(TARGET_CLASS, targetClass)
                .putExtra(TARGET_LABEL, name)
                .putExtra(TARGET_APK, new File(runtime, "game.apk").getPath())
                .putExtra(TARGET_APP_CLASS, session.application == null ? "" : session.application)
                .putExtra(TARGET_NATIVE_DIR, new File(runtime, "lib").getPath())
                .putExtra(TARGET_PROFILE, session.profile)
                .putExtra(TARGET_HOSTING, HOSTING_DIRECT);
    }

    private static String labelOf(Activity host, PackageInfo game) {
        try {
            CharSequence label = game.applicationInfo.loadLabel(host.getPackageManager());
            return label == null ? null : label.toString();
        } catch (RuntimeException error) {
            return null;
        }
    }

    static void launch(Activity host, PackageInfo game, XrInspection.Entry launch, String imageId) throws IOException {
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
        File packageFolder = new File(new File(host.getFilesDir(), "xrdroid"), pkg);
        // Resolve the profile once and store it in the immutable session so
        // launcher, root Activity slot and guest components all agree.
        String profile = deviceProfileId(packageFolder);
        XrRuntime.Session next = XrRuntime.publish(host, game, launch, imageId, mode, profile);
        int actIdx = allocateRootSlot(pkg, next.profile);
        Log.i(TAG, "Published " + next.trace() + " package=" + pkg + " entry=" + next.entry
                + " category=" + next.category + " profile=" + next.profile + " actSlot=" + actIdx);
        Intent intent = new Intent(Intent.ACTION_MAIN).setClassName(host, next.root)
                .addCategory(panel ? Intent.CATEGORY_LAUNCHER : IMMERSIVE)
                .putExtra(CATEGORY, next.category)
                .putExtra(XrActivityBridge.EXTRA_ACTIVITY_INDEX, actIdx)
                .putExtra(EXTRA, pkg).putExtra(SESSION, next.id).putExtra(TARGET, entry).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        describeTarget(intent, next, entry, labelOf(host, game), packageFolder);
        host.startActivity(intent);
        host.finish();
    }

    static XrRuntime.Session selection(Context host) throws IOException {
        return new File(host.getFilesDir(), SELECTED).isFile() ? XrRuntime.selected(host) : null;
    }

    static String selectedPackage(Context context) throws IOException {
        return XrRuntime.selected(context).pkg;
    }

    private static ClassLoader guestLoader;
    private static String guestLoaderSession;
    private static int guestLoaderRole = Integer.MIN_VALUE;

    @Override public ClassLoader instantiateClassLoader(ClassLoader cl, ApplicationInfo info) {
        int workerIndex = XrProcesses.workerIndex(Application.getProcessName());
        boolean worker = workerIndex >= 0;
        if (!worker && !PROCESS.equals(Application.getProcessName())) return cl;
        File files = new File(info.dataDir, "files");
        if (guestLoader != null) {
            // LoadedApk/Resources can call back into the factory while the
            // application is still attaching.  Reuse the initialized loader
            // for the same immutable session and reject a different one.
            final XrRuntime.Session current;
            try { current = XrRuntime.readOnly(files.getPath()); }
            catch (IOException e) { throw new IllegalStateException("Cannot read private session", e); }
            if (current.id.equals(guestLoaderSession) && guestLoaderRole == workerIndex) {
                Log.i(TAG, "Reusing guest class loader " + current.trace());
                return guestLoader;
            }
            throw new IllegalStateException("Private process already bound to another session");
        }
        final XrRuntime.Session current;
        try { current = XrRuntime.read(files.getPath(), workerIndex); }
        catch (IOException e) { throw new IllegalStateException("Cannot read private session", e); }
        if (!worker) XrLaunchStatus.begin(files, current.id);
        try {
            XrLaunchStatus.enter("准备应用目录");
            prepareGuestLayout(info, files, current, workerIndex);
            XrLaunchStatus.enter("进程限制");
            XrRuntime.restrict(worker ? "worker " + workerIndex : "primary");
            XrLaunchStatus.enter("加载应用");
            ClassLoader guest = loadGuest(cl, current);
            guestLoader = guest;
            guestLoaderSession = current.id;
            guestLoaderRole = workerIndex;
            XrLaunchStatus.enter("创建 Application");
            return guest;
        } catch (RuntimeException | LinkageError e) {
            XrLaunchStatus.failed(e);
            throw e;
        }
    }

    private static String path(File file) {
        return file == null ? "" : file.getPath();
    }

    private static void prepareGuestLayout(ApplicationInfo info, File files,
            XrRuntime.Session current, int workerIndex) {
        if (!current.pkg.matches("[A-Za-z0-9_]+(\\.[A-Za-z0-9_]+)+"))
            throw new IllegalStateException("Invalid game");
        active = current;
        folder = new File(new File(files, "xrdroid"), current.pkg);
        pinGame(folder.getPath(), current.imageId);
        XrGuestLayout layout = XrGuestLayout.resolve(info, current.pkg, folder);
        // The C++ directory prep and XrGuestContext both use this resolved
        // layout, so launch-time creation and runtime Context paths agree.
        configureGuest(current.pkg, layout.dataRoot.getPath(), layout.deviceRoot.getPath(),
                path(layout.externalFilesRoot), path(layout.externalCacheRoot),
                layout.obbRoot.getPath());
        File runtime = new File(folder, ".runtime");
        String application = current.application == null || current.application.isEmpty()
                ? "android.app.Application" : current.application;
        if (!XrRuntime.configureEngineTarget(current.pkg, path(new File(runtime, "game.apk")),
                path(new File(runtime, "lib")), application, layout.dataRoot.getPath(),
                info.packageName == null ? "" : info.packageName,
                info.dataDir == null ? "" : info.dataDir, current.profile))
            throw new IllegalStateException("Cannot configure native engine target");
        // Android exposes a distinct /proc/<pid>/cmdline per process: the
        // primary process is the session's declared process name (defaults to
        // the package), a worker is its mapped guest process (e.g.
        // com.example.app:push).  Native libraries derive per-process files
        // and locks from this name, so a shared marker would collide.
        String guestProcess = null;
        try { guestProcess = XrRuntime.processName(files.getPath(), workerIndex); }
        catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Cannot resolve process name for worker=" + workerIndex + ": " + error);
        }
        if (guestProcess == null || guestProcess.isEmpty())
            guestProcess = workerIndex < 0 ? current.pkg : current.pkg + ":worker" + workerIndex;
        try { XrRuntime.setProcessCmdline(guestProcess); }
        catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Cannot set process cmdline: " + error);
        }
        Log.i(TAG, "Guest process=" + guestProcess + " worker=" + workerIndex);
        applyGuestConfig(folder);
    }

    // Optional per-package launch config (<host files>/xrdroid/<pkg>/xr-config.json):
    //   {"quotaDataMb": N, "quotaSystemMb": N, "quotaMemoryMb": N,
    //    "deviceProfileId": "..."}
    // Quota values are in MiB; 0 disables the corresponding statfs/sysinfo
    // override.  deviceProfileId is an optional virtual device configuration
    // identity used for root Activity slot separation.
    private static void applyGuestConfig(File folder) {
        File file = new File(folder, "xr-config.json");
        if (!file.isFile()) return;
        try {
            if (file.length() > 64 * 1024) throw new IOException("Private config too large");
            JSONObject config = new JSONObject(readText(file));
            XrRuntime.configureQuota(config.optInt("quotaDataMb", 0),
                    config.optInt("quotaSystemMb", 0), config.optInt("quotaMemoryMb", 0));
            Log.i(TAG, "Applied private config for " + folder.getName());
        } catch (Exception e) {
            Log.w(TAG, "Ignoring invalid private config: " + file, e);
        }
    }

    static String takeLaunchError(Context host) {
        if (Build.VERSION.SDK_INT < 30 || !new File(host.getFilesDir(), SELECTED).isFile()) return null;
        try {
            XrRuntime.Session current = XrRuntime.selected(host);
            String message = XrLaunchStatus.take(host, current.id);
            return message == null ? null : current.pkg + "\n" + message;
        } catch (IOException e) {
            Log.w(TAG, "Cannot read private selection", e);
            return null;
        }
    }

    private static ClassLoader loadGuest(ClassLoader cl, XrRuntime.Session current) {
        try {
            File runtime = new File(folder, ".runtime");
            File apk = new File(runtime, "game.apk");
            if (!apk.isFile() || apk.canWrite()) throw new IOException("Game image must be read-only");
            String libraries = new File(runtime, "lib").getPath();
            String[] extracted = new File(libraries).list();
            Log.i(TAG, "Pinned " + current.trace() + " process=" + Application.getProcessName()
                    + " package=" + current.pkg + " entry=" + current.entry
                    + " native=" + (extracted == null ? 0 : extracted.length)
                    + " libcxx=" + new File(libraries, "libc++_shared.so").isFile());
            XrRuntime.prepareArt(libraries);
            // Keep boot classes first, then the private APK, then host dependencies.
            // Generated subclasses must still resolve this exact bridge.
            ClassLoader guest = new XrGuestClassLoader(apk.getPath(), libraries, cl);
            if (guest.loadClass(XrComponentFactory.class.getName()) != XrComponentFactory.class)
                throw new ClassNotFoundException("Private image shadows the component bridge");
            XrComponentLoader.bind(Class.forName(current.implementation, false, guest).asSubclass(Activity.class));
            if (!active.application.isEmpty())
                XrComponentLoader.bind(Class.forName(active.application, false, guest).asSubclass(Application.class));
            return guest;
        } catch (IOException | ClassNotFoundException e) { throw new IllegalStateException(e); }
    }

    // Android normally loads the target manifest's android:appComponentFactory
    // and instantiates every component through it.  Third-party factories
    // (safe-mode wrappers, plugin hooks) must observe the same construction
    // path; keep a per-process instance like LoadedApk.getAppFactory().
    private static AppComponentFactory guestFactory;
    private static String guestFactoryName;

    static AppComponentFactory guestFactoryFor(ClassLoader loader) {
        return guestFactory(loader);
    }

    private static synchronized AppComponentFactory guestFactory(ClassLoader loader) {
        String name = active == null ? "" : active.factory;
        if (name == null || name.isEmpty() || name.equals(XrComponentFactory.class.getName()))
            return null;
        if (guestFactory != null && name.equals(guestFactoryName)) return guestFactory;
        try {
            Object value = loader.loadClass(name).getDeclaredConstructor().newInstance();
            if (!(value instanceof AppComponentFactory)) {
                Log.w(TAG, "Guest AppComponentFactory is not a factory: " + name);
                return null;
            }
            guestFactory = (AppComponentFactory) value;
            guestFactoryName = name;
            Log.i(TAG, "Guest AppComponentFactory=" + name);
            return guestFactory;
        } catch (Throwable error) {
            Log.w(TAG, "Guest AppComponentFactory unavailable: " + name, error);
            return null;
        }
    }

    private static Application instantiateApplicationBound(Class<?> bound)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        ClassLoader loader = bound.getClassLoader();
        AppComponentFactory factory = guestFactory(loader);
        if (factory != null) {
            try {
                Application app = factory.instantiateApplication(loader, bound.getName());
                if (app != null) return app;
            } catch (Throwable error) {
                Log.w(TAG, "Guest AppComponentFactory application failed", error);
            }
        }
        return new AppComponentFactory().instantiateApplication(loader, bound.getName());
    }

    private static Activity instantiateActivityBound(Class<?> bound, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        ClassLoader loader = bound.getClassLoader();
        AppComponentFactory factory = guestFactory(loader);
        if (factory != null) {
            try {
                Activity activity = factory.instantiateActivity(loader, bound.getName(), intent);
                if (activity != null) return activity;
            } catch (Throwable error) {
                Log.w(TAG, "Guest AppComponentFactory activity failed", error);
            }
        }
        return new AppComponentFactory().instantiateActivity(loader, bound.getName(), intent);
    }

    private static Service instantiateServiceBound(Class<?> bound, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        ClassLoader loader = bound.getClassLoader();
        AppComponentFactory factory = guestFactory(loader);
        if (factory != null) {
            try {
                Service service = factory.instantiateService(loader, bound.getName(), intent);
                if (service != null) return service;
            } catch (Throwable error) {
                Log.w(TAG, "Guest AppComponentFactory service failed", error);
            }
        }
        return new AppComponentFactory().instantiateService(loader, bound.getName(), intent);
    }

    @Override public Application instantiateApplication(ClassLoader cl, String name)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (folder == null) return super.instantiateApplication(cl, name);
        if (!active.application.isEmpty()) {
            Class<?> bound = XrComponentLoader.bind(cl.loadClass(active.application).asSubclass(Application.class));
            return created("Application", name, active.application,
                    instantiateApplicationBound(bound));
        }
        return created("Application", name, Application.class.getName(), new LocalApplication());
    }

    private static <T> T created(String kind, String slot, String target, T instance) {
        Log.i(TAG, "Created " + kind + " slot=" + slot + " target=" + target
                + " actual=" + instance.getClass().getName() + " " + trace());
        return instance;
    }

    static ActivityInfo declaredActivity(String name) {
        return context.activities.declared(name);
    }

    static ActivityInfo hostedActivity(String name) {
        if (name.equals(active.root)) return declaredActivity(active.entry);
        if (name.startsWith(XrComponentSlots.ACTIVITY)) return declaredActivity(slots.target(name));
        return null;
    }

    public static Intent route(Intent intent) {
        Intent request = XrIntentFilters.target(intent);
        ComponentName target = request.getComponent();
        if (context == null) return intent;
        String pkg = target == null ? request.getPackage() : target.getPackageName();
        if (!PROCESS.equals(pkg) && !active.pkg.equals(pkg)) return intent;
        ActivityInfo info;
        if (target == null) {
            String mime = request.resolveTypeIfNeeded(context.getContentResolver());
            java.util.List<ResolveInfo> matches = context.activities.query(request, mime, PackageManager.MATCH_DEFAULT_ONLY);
            ResolveInfo resolved = XrIntentFilters.resolve(matches);
            if (resolved == null && !matches.isEmpty())
                throw new ActivityNotFoundException("Ambiguous private activity: " + request.getAction());
            info = resolved == null ? null : resolved.activityInfo;
        } else {
            info = declaredActivity(target.getClassName());
        }
        if (info == null) {
            if (pkg.equals(active.pkg)) throw new ActivityNotFoundException(target == null ? request.getAction() : target.toString());
            return intent;
        }
        String slot = info.name.equals(active.entry) ? active.root : slots.activity(info);
        return routeComponent(intent, slot, info.name);
    }

    // Leave data, flags, URI grants and ClipData visible to Android. Nest
    // guest extras so no guest key can collide with routing metadata.
    static Intent routeComponent(Intent source, String slot, String target) {
        Intent routed = new Intent(source).setClassName(PROCESS, slot);
        if (active.pkg.equals(source.getPackage())) routed.setPackage(PROCESS);
        Bundle payload = source.getExtras();
        routed.replaceExtras((Bundle) null);
        routed.putExtra(ORIGINAL_PACKAGE, source.getPackage());
        routed.putExtra(ORIGINAL_COMPONENT, source.getComponent());
        if (payload != null) routed.putExtra(PAYLOAD, payload);
        if (folder != null) describeTarget(routed, active, target, null, folder);
        return routed.putExtra(EXTRA, active.pkg).putExtra(SESSION, active.id).putExtra(TARGET, target);
    }

    private static void restoreComponent(Intent copy, Intent envelope, ClassLoader loader) {
        copy.setComponent(envelope.getParcelableExtra(ORIGINAL_COMPONENT));
        copy.setPackage(envelope.getStringExtra(ORIGINAL_PACKAGE));
        copy.replaceExtras(envelope.getBundleExtra(PAYLOAD));
        copy.setExtrasClassLoader(loader);
    }

    private static final String RECEIVER = PROCESS + ".XrPrivateReceiver";
    private static final String DELIVERY = PROCESS + ".DELIVERY";

    private static ActivityInfo receiver(ComponentName component) {
        if (component == null || context == null) return null;
        if (!active.pkg.equals(component.getPackageName()) && !PROCESS.equals(component.getPackageName())) return null;
        return context.receivers.declared(component.getClassName());
    }

    static Intent routeBroadcast(Intent intent) {
        ActivityInfo target = receiver(intent.getComponent());
        if (target == null && intent.getComponent() == null)
            return active.pkg.equals(intent.getPackage()) ? new Intent(intent).setPackage(PROCESS) : intent;
        if (target == null && !active.pkg.equals(intent.getComponent().getPackageName())) return intent;
        // Leave the action, data, flags and permissions to Android. The session
        // prevents a queued delivery from being forwarded to another import.
        return new Intent(intent).setPackage(null).setClassName(PROCESS, RECEIVER)
                .replaceExtras(new Bundle()).putExtra(DELIVERY, active.id).putExtra(TARGET, intent);
    }

    public static class DroppedDelivery extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {}
    }

    @Override public BroadcastReceiver instantiateReceiver(ClassLoader cl, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (!RECEIVER.equals(name)) return super.instantiateReceiver(cl, name, intent);
        Startup.lifecycle.receiverStarted();
        if (active == null || intent == null || !active.id.equals(intent.getStringExtra(DELIVERY)))
            return new DroppedDelivery();
        Intent original = intent.getParcelableExtra(TARGET);
        if (original == null) return new DroppedDelivery();
        original.setExtrasClassLoader(cl);
        ActivityInfo info = receiver(original.getComponent());
        if (info == null || !info.enabled) return new DroppedDelivery();
        intent.replaceExtras(original).setPackage(original.getPackage()).setComponent(original.getComponent());
        intent.setExtrasClassLoader(cl);
        return XrManifestReceiver.instantiate(cl, info.name, intent);
    }

    // Android notifies started services for tasks from the entire installed
    // package. Forward only this session's root or child Activity envelopes.
    public static Intent deliverRemovedTask(Intent intent) {
        ComponentName component = intent == null ? null : intent.getComponent();
        if (component == null || active == null) return null;
        String slot = component.getClassName();
        if (!slot.equals(active.root) && !slot.startsWith(XrComponentSlots.ACTIVITY)) return null;
        return deliverActivity(slot, intent, context.getClassLoader());
    }

    public static Intent deliverService(Intent intent) {
        if (intent == null) return null; // START_STICKY restart
        ComponentName target = intent.getComponent();
        if (target == null || !PROCESS.equals(target.getPackageName())
                || !target.getClassName().startsWith(XrComponentSlots.SERVICE)) return intent;
        if (!matches(target.getClassName(), intent)) {
            Log.w(TAG, "Discarding expired private service callback: " + target);
            return null;
        }
        Intent copy = new Intent(intent);
        restoreComponent(copy, intent, context.getClassLoader());
        return copy;
    }

    @Override public Service instantiateService(ClassLoader cl, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (context != null && name.startsWith(XrComponentSlots.SERVICE)) {
            String target = context.services.resolve(name);
            Class<?> bound = XrComponentLoader.bind(cl.loadClass(target).asSubclass(Service.class));
            return created("Service", name, target, instantiateServiceBound(bound, intent));
        }
        return super.instantiateService(cl, name, intent);
    }

    private static boolean matches(String name, Intent intent) {
        if (intent == null || active == null || !active.id.equals(intent.getStringExtra(SESSION))
                || !active.pkg.equals(intent.getStringExtra(EXTRA))) return false;
        ComponentName component = intent.getComponent();
        if (component == null || !PROCESS.equals(component.getPackageName())
                || !name.equals(component.getClassName())) return false;
        String expected;
        if (name.equals(active.root)) expected = active.entry;
        else if (name.startsWith(XrComponentSlots.ACTIVITY) || name.startsWith(XrComponentSlots.SERVICE))
            expected = slots.target(name);
        else return false;
        if (expected == null || !expected.equals(intent.getStringExtra(TARGET))) return false;
        ComponentName original = intent.getParcelableExtra(ORIGINAL_COMPONENT);
        return original == null || (expected.equals(original.getClassName())
                && (PROCESS.equals(original.getPackageName()) || active.pkg.equals(original.getPackageName())));
    }

    // The caller-aware overload may call onNewIntent(Intent) again. Mark
    // only the validated, in-memory copy; a parcelled Intent must revalidate.
    private static final class DeliveredIntent extends Intent {
        final String slot, sessionId;
        DeliveredIntent(String slot, Intent envelope, ClassLoader loader) {
            super(envelope);
            this.slot = slot;
            this.sessionId = active.id;
            restoreComponent(this, envelope, loader);
            // Only the library launch uses a host window category. Preserve
            // categories supplied by the guest on later in-app navigation.
            String category = envelope.getStringExtra(CATEGORY);
            if (category != null && slot.equals(active.root)) {
                removeCategory(Intent.CATEGORY_LAUNCHER);
                removeCategory(IMMERSIVE);
                addCategory(category);
            }
            // Android resolves implicit launches before handing them to the Activity.
            if (getComponent() == null) setComponent(new ComponentName(
                    getPackage() != null ? getPackage() : active.pkg, envelope.getStringExtra(TARGET)));
        }
    }

    public static Intent deliver(Activity receiver, Intent intent) {
        return deliverActivity(receiver.getComponentName().getClassName(), intent, receiver.getClassLoader());
    }

    private static Intent deliverActivity(String slot, Intent intent, ClassLoader loader) {
        if (intent instanceof DeliveredIntent) {
            DeliveredIntent delivered = (DeliveredIntent) intent;
            return slot.equals(delivered.slot) && active != null && active.id.equals(delivered.sessionId)
                    ? delivered : null;
        }
        if (intent == null) return null;
        intent.setExtrasClassLoader(loader);
        if (!matches(slot, intent)) return null;
        return new DeliveredIntent(slot, intent, loader);
    }

    static boolean owns(Activity activity) {
        return !(activity instanceof ExpiredActivity) && hostedActivity(activity.getComponentName().getClassName()) != null;
    }

    private static final class ExpiredActivity extends Activity {
        @Override protected void onCreate(Bundle state) {
            super.onCreate(null);
            finish();
        }
    }

    /** Resolve a host manifest component slot to the bound subclass of the
     * current guest target. Called from XrGuestClassLoader for code paths
     * (third-party Instrumentation hooks) that load the component class name
     * directly instead of calling AppComponentFactory.instantiateActivity. */
    static Class<?> interceptHostComponentClass(String name, ClassLoader guestLoader) {
        if (active == null || guestLoader == null || context == null) {
            if (name.startsWith(XrProcesses.PROVIDER)) return Startup.class;
            if (name.equals(RECEIVER)) return DroppedDelivery.class;
            return null;
        }
        try {
            if (name.equals(active.root)) {
                ActivityInfo info = declaredActivity(active.entry);
                return info == null ? null : bindActivity(guestLoader, info);
            }
            if (name.startsWith(XrComponentSlots.ACTIVITY)) {
                ActivityInfo info = hostedActivity(name);
                return info == null ? null : bindActivity(guestLoader, info);
            }
            if (name.startsWith(XrComponentSlots.SERVICE)) {
                String target = context.services.resolve(name);
                if (target == null || target.isEmpty()) return null;
                return XrComponentLoader.bind(guestLoader.loadClass(target).asSubclass(Service.class));
            }
            if (name.equals(RECEIVER)) return DroppedDelivery.class;
            if (name.startsWith(XrProcesses.PROVIDER)) return Startup.class;
        } catch (RuntimeException | LinkageError | ClassNotFoundException error) {
            Log.w(TAG, "Cannot resolve host component class " + name + ": " + error);
        }
        return null;
    }

    private static Class<?> bindActivity(ClassLoader guestLoader, ActivityInfo info)
            throws ClassNotFoundException {
        String type = info.targetActivity == null ? info.name : info.targetActivity;
        return XrComponentLoader.bind(guestLoader.loadClass(type).asSubclass(Activity.class));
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
        Class<?> bound = bindActivity(cl, target);
        return created("Activity", name, type, instantiateActivityBound(bound, intent));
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
    public static class Startup extends ContentProvider {
        private static final XrGameLifecycle lifecycle = new XrGameLifecycle();

        @Override public boolean onCreate() {
            Application app = (Application) getContext().getApplicationContext();
            if (context == null) guestContext(app.getBaseContext());
            // Engine application init runs after attachBaseContext and before
            // guest Application.onCreate, matching VApp.onCreate's ordering.
            XrEngine.initialize(app);
            Log.i(TAG, "Framework cache lookups=" + XrRuntime.frameworkCacheLookups());
            XrLaunchStatus.enter("注册应用组件");
            if (XrProcesses.workerIndex(Application.getProcessName()) >= 0) {
                context.providers.install(app);
            } else {
                // Original MainActivity.doLaunch: allocate the root Activity
                // slot in the process that owns the configured engine.
                int slot = allocateRootSlot(active.pkg, active.profile);
                XrActivityBridge.setPendingLaunchSlot(slot);
                Log.i(TAG, "Root activity slot=" + slot);
                lifecycle.install(app, context, active.entry);
            }
            XrLaunchStatus.enter("执行 Application.onCreate");
            return true;
        }
        @Override public Bundle call(String method, String sessionId, Bundle extras) {
            if (Binder.getCallingUid() != android.os.Process.myUid()) return null;
            if ("provider".equals(method)) {
                if (!active.id.equals(sessionId) || extras == null ||
                        !(context.providers.resolver instanceof XrContentResolver)) return null;
                return ((XrContentResolver) context.providers.resolver).exportLocal(extras.getString("name"));
            }
            if (!"exit".equals(method)) return slots.workers.dispatch(method, sessionId, extras, context, slots);
            if (slots.workers.isWorker || sessionId == null || !lifecycle.requestExit(sessionId)) return null;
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
