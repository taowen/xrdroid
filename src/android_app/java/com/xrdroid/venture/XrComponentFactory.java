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
    private static final String CHILD = "com.xrdroid.venture.XrChildActivity";
    static final String TARGET = "com.xrdroid.venture.TARGET";
    private static final String EXTRA = "com.xrdroid.venture.GAME";
    private static final String TAG = "XrGame";
    private static final String SELECTED = "xr-selection";
    private static final String PROCESS = "com.xrdroid.venture";
    private static String selected, activity, applicationClass;
    private static File folder;
    private static XrGuestContext context;

    public static Context guestContext(Context base) {
        if (context == null) context = new XrGuestContext(base, folder);
        return context.getBaseContext() == base ? context : new XrGuestContext(base, context);
    }
    private static native void restrictProcess();
    private static native void pinGame(String path);

    static ActivityManager.AppTask activeTask(Context host, String pkg) throws IOException {
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        for (ActivityManager.AppTask task : manager.getAppTasks()) {
            ComponentName root = task.getTaskInfo().baseActivity;
            if (root != null && (SLOT.equals(root.getClassName()) || PANEL.equals(root.getClassName()))
                    && pkg.equals(selectedPackage(host))) return task;
        }
        return null;
    }

    static boolean resumeExisting(Activity host, String pkg) throws IOException {
        ActivityManager.AppTask task = activeTask(host, pkg);
        if (task != null) {
            task.moveToFront();
            host.finish();
            return true;
        }
        ActivityManager manager = host.getSystemService(ActivityManager.class);
        for (ActivityManager.RunningAppProcessInfo process : manager.getRunningAppProcesses()) {
            if (PROCESS.equals(process.processName))
                throw new IOException("请先退出正在运行的应用，再启动其他应用。");
        }
        return false;
    }

    static void launch(Activity host, PackageInfo game, String entry, boolean panel) throws IOException {
        String pkg = game.packageName;
        if (resumeExisting(host, pkg)) return;
        if (Build.VERSION.SDK_INT < 30) throw new IOException("需要 Android 11 或更新版本");
        AtomicFile state = new AtomicFile(new File(host.getFilesDir(), SELECTED));
        FileOutputStream stream = state.startWrite();
        try {
            DataOutputStream out = new DataOutputStream(stream);
            out.writeUTF(pkg);
            out.writeUTF(entry);
            out.writeUTF(game.applicationInfo.className == null ? "" : game.applicationInfo.className);
            out.flush();
            state.finishWrite(stream);
        } catch (IOException e) {
            state.failWrite(stream);
            throw e;
        }
        Intent intent = new Intent(Intent.ACTION_MAIN).setClassName(host, panel ? PANEL : SLOT)
                .addCategory(panel ? Intent.CATEGORY_LAUNCHER : "org.khronos.openxr.intent.category.IMMERSIVE_HMD")
                .putExtra(EXTRA, pkg).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        host.startActivity(intent);
        host.finish();
    }

    static String selectedPackage(Context context) throws IOException {
        try (DataInputStream in = new DataInputStream(new AtomicFile(new File(context.getFilesDir(), SELECTED)).openRead())) {
            return in.readUTF();
        }
    }

    @Override public ClassLoader instantiateClassLoader(ClassLoader cl, ApplicationInfo info) {
        if (!PROCESS.equals(Application.getProcessName())) return cl;
        File files = new File(info.dataDir, "files");
        String stage = "原生库";
        try {
            System.loadLibrary("venture");
            stage = "进程限制";
            restrictProcess();
            stage = "应用加载";
            return loadGuest(cl, files);
        } catch (RuntimeException | LinkageError e) {
            Throwable cause = e.getCause() == null ? e : e.getCause();
            Log.e(TAG, "Failed during " + stage, e);
            AtomicFile error = new AtomicFile(new File(files, "xr-launch-error"));
            FileOutputStream stream = null;
            try {
                stream = error.startWrite();
                new DataOutputStream(stream).writeUTF(stage + "失败 · " + cause.getClass().getSimpleName()
                        + ("进程限制".equals(stage) ? " " + cause.getMessage() : ""));
                error.finishWrite(stream);
            } catch (IOException failure) {
                error.failWrite(stream);
                e.addSuppressed(failure);
            }
            throw e;
        }
    }

    static String takeLaunchError(File files) {
        AtomicFile error = new AtomicFile(new File(files, "xr-launch-error"));
        if (!error.getBaseFile().isFile()) return null;
        try (DataInputStream in = new DataInputStream(error.openRead())) {
            return in.readUTF();
        } catch (IOException e) {
            Log.w(TAG, "Cannot read launch error", e);
            return null;
        } finally { error.delete(); }
    }

    private static ClassLoader loadGuest(ClassLoader cl, File files) {
        try (DataInputStream in = new DataInputStream(new AtomicFile(new File(files, SELECTED)).openRead())) {
            selected = in.readUTF();
            activity = in.readUTF();
            applicationClass = in.readUTF();
            if (!selected.matches("[A-Za-z0-9_]+(\\.[A-Za-z0-9_]+)+")) throw new IOException("Invalid game");
            folder = new File(new File(files, "xrdroid"), selected);
            pinGame(folder.getPath());
            File runtime = new File(folder, ".runtime");
            File apk = new File(runtime, "game.apk");
            if (!apk.isFile() || apk.canWrite()) throw new IOException("Game image must be read-only");
            String libraries = new File(runtime, "lib").getPath();
            Log.i(TAG, "Loading " + selected + " " + activity + " from " + apk);
            ClassLoader guest = new PathClassLoader(apk.getPath(), libraries, cl);
            XrComponentLoader.bind(Class.forName(activity, false, guest).asSubclass(Activity.class));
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

    public static Intent route(Intent intent) {
        ComponentName target = intent.getComponent();
        if (target == null || context == null) return intent;
        String pkg = target.getPackageName();
        if (!pkg.equals(context.getPackageName()) && !pkg.equals(selected)) return intent;
        ActivityInfo info = declaredActivity(target.getClassName());
        if (info == null) {
            if (pkg.equals(selected)) throw new ActivityNotFoundException(target.toString());
            return intent;
        }
        return new Intent(intent).setClassName(context, CHILD)
                .putExtra(EXTRA, selected).putExtra(TARGET, info.name);
    }

    @Override public Service instantiateService(ClassLoader cl, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        if (context != null && name.startsWith(XrServices.PREFIX)) {
            Class<?> bound = XrComponentLoader.bind(cl.loadClass(context.services.resolve(name)).asSubclass(Service.class));
            return super.instantiateService(bound.getClassLoader(), bound.getName(), intent);
        }
        return super.instantiateService(cl, name, intent);
    }

    @Override public Activity instantiateActivity(ClassLoader cl, String name, Intent intent)
            throws InstantiationException, IllegalAccessException, ClassNotFoundException {
        boolean child = CHILD.equals(name);
        if (!child && !SLOT.equals(name) && !PANEL.equals(name)) return super.instantiateActivity(cl, name, intent);
        if (intent != null) intent.setExtrasClassLoader(cl);
        if (selected == null || intent == null || !selected.equals(intent.getStringExtra(EXTRA)))
            throw new IllegalStateException("Game session changed");
        String type = activity;
        if (child) {
            ActivityInfo target = declaredActivity(intent.getStringExtra(TARGET));
            if (target == null) throw new ActivityNotFoundException("Invalid private target");
            type = target.targetActivity == null ? target.name : target.targetActivity;
        }
        Log.i(TAG, "Instantiating " + type);
        Class<?> bound = XrComponentLoader.bind(cl.loadClass(type).asSubclass(Activity.class));
        return super.instantiateActivity(bound.getClassLoader(), bound.getName(), intent);
    }

    // A declared Application always takes precedence. The framework calls
    // attachBaseContext and onCreate on that instance, including custom SDKs.
    private static final class LocalApplication extends Application {
        @Override protected void attachBaseContext(Context base) {
            super.attachBaseContext(guestContext(base));
        }
    }

    // Installed by ActivityThread after Application.attach and before Application.onCreate.
    public static final class Startup extends ContentProvider {
        private final XrGameLifecycle lifecycle = new XrGameLifecycle();

        @Override public boolean onCreate() {
            Application app = (Application) getContext().getApplicationContext();
            if (context == null) guestContext(app.getBaseContext());
            lifecycle.install(app, context, activity);
            return true;
        }
        @Override public Bundle call(String method, String pkg, Bundle extras) {
            if (Binder.getCallingUid() != android.os.Process.myUid() || !"exit".equals(method)
                    || !selected.equals(pkg)) return null;
            new Handler(Looper.getMainLooper()).post(lifecycle::exit);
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
