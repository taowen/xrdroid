// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.PermissionInfo;
import android.os.Binder;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.WeakHashMap;

/**
 * Virtual Activity stack & ClientTransaction dispatcher ported from sanbuff-cpp
 * (vdesk_lifecycle_launch.c, vdesk_lifecycle_state.c). Launches real guest
 * Activities under their own LoadedApk while attaching their windows to
 * StubActivity's real PICO VR WindowToken via sandbox_window_session.c.
 */
final class SandboxLifecycle {
    private static final String TAG = "XRdroid";
    private static final int GUEST_PERM_REQUEST = 0x5659;

    private static final class Entry {
        final IBinder token;
        final String className;
        final String taskAffinity;
        IBinder callerToken;
        String resultWho;
        int requestCode;
        boolean paused;

        Entry(IBinder token, String className, String taskAffinity,
              IBinder callerToken, String resultWho, int reqCode) {
            this.token = token;
            this.className = className;
            this.taskAffinity = taskAffinity != null ? taskAffinity : "";
            this.callerToken = callerToken;
            this.resultWho = resultWho;
            this.requestCode = reqCode;
        }
    }

    private static final List<Entry> sStack = new ArrayList<>();
    private static final WeakHashMap<IBinder, Boolean> sKnownTokens = new WeakHashMap<>();
    private static IBinder sHostToken;
    private static StubActivity sHost;
    private static String[] sPendingPerms;
    private static int[] sPendingPermResults;
    private static IBinder sPendingPermToken;
    private static String sPendingPermWho;
    private static int sPendingPermReqCode;

    private SandboxLifecycle() {}

    static void attachHost(StubActivity host, IBinder hostToken) {
        sHost = host;
        sHostToken = hostToken;
    }

    static IBinder getHostToken() {
        return sHostToken;
    }

    static synchronized boolean isVirtualToken(IBinder token) {
        return token != null && sKnownTokens.containsKey(token);
    }

    static synchronized boolean isRootVirtualToken(IBinder token) {
        return token != null && !sStack.isEmpty() && sStack.get(0).token == token;
    }

    static synchronized boolean isTopVirtualToken(IBinder token) {
        return token != null && !sStack.isEmpty() && sStack.get(sStack.size() - 1).token == token;
    }

    static synchronized String callingPackageForToken(IBinder token) {
        Entry e = findEntry(token);
        if (e == null || e.callerToken == null || e.requestCode < 0) return null;
        return SandboxPackageStore.guestPackage();
    }

    static synchronized ComponentName callingActivityForToken(IBinder token) {
        Entry e = findEntry(token);
        if (e == null || e.callerToken == null || e.requestCode < 0) return null;
        Entry caller = findEntry(e.callerToken);
        String pkg = SandboxPackageStore.guestPackage();
        if (caller == null || pkg == null) return null;
        return new ComponentName(pkg, caller.className);
    }

    static synchronized ComponentName activityClassForToken(IBinder token) {
        Entry e = findEntry(token);
        String pkg = SandboxPackageStore.guestPackage();
        if (e == null || pkg == null) return null;
        return new ComponentName(pkg, e.className);
    }

    static boolean finishAffinityFromBinder(IBinder token) {
        List<Entry> victims = new ArrayList<>();
        synchronized (SandboxLifecycle.class) {
            int idx = -1;
            for (int i = sStack.size() - 1; i >= 0; --i) {
                if (sStack.get(i).token == token) {
                    idx = i;
                    break;
                }
            }
            if (idx < 0) return false;
            String aff = sStack.get(idx).taskAffinity;
            for (int i = idx; i >= 0; --i) {
                Entry e = sStack.get(i);
                if (!aff.equals(e.taskAffinity)) break;
                victims.add(sStack.remove(i));
            }
        }
        for (Entry victim : victims) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(victim.token, true);
            } catch (Throwable t) {
                Log.w(TAG, "finishAffinity destroy failed for " + victim.className + ": " + t.getMessage());
            }
        }
        boolean empty;
        synchronized (SandboxLifecycle.class) {
            empty = sStack.isEmpty();
        }
        if (empty) {
            StubActivity.finishHost();
        } else {
            resumeTopIfPaused();
        }
        return true;
    }

    private static void resumeTopIfPaused() {
        Entry nextTop;
        synchronized (SandboxLifecycle.class) {
            nextTop = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (nextTop == null || !nextTop.paused) return;
            nextTop.paused = false;
        }
        try {
            SandboxTransactions.dispatchResumeTransaction(nextTop.token);
            Log.i(TAG, "Resumed guest Activity: " + nextTop.className);
        } catch (Throwable t) {
            Log.w(TAG, "Resume failed for " + nextTop.className + ": " + t.getMessage());
        }
    }

    private static synchronized Entry findEntry(IBinder token) {
        for (Entry e : sStack) {
            if (e.token == token) return e;
        }
        return null;
    }

    static void launchMainActivity(String guestPkg, String mainClass) {
        Intent intent = new Intent(Intent.ACTION_MAIN);
        intent.addCategory(Intent.CATEGORY_LAUNCHER);
        intent.setComponent(new ComponentName(guestPkg, mainClass));
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        launchFromBinder(intent, null, null, -1);
    }

    // Invoked from native sandbox_activity.c or launchMainActivity.
    static int launchFromBinder(Intent intent, IBinder resultTo, String resultWho, int reqCode) {
        if (intent == null) return -1;
        ActivityInfo info = null;
        ComponentName cn = intent.getComponent();
        if (cn != null) {
            info = SandboxPackageStore.findActivityInfo(cn.getClassName());
        } else {
            android.content.pm.ResolveInfo ri = SandboxPackageStore.resolveIntent(intent);
            if (ri != null) {
                info = ri.activityInfo;
                if (info != null) intent.setComponent(new ComponentName(info.packageName, info.name));
            }
        }
        if (info == null) {
            Log.w(TAG, "SandboxLifecycle cannot resolve activity for " + intent);
            return -1;
        }
        int flags = intent.getFlags();
        int mode = info.launchMode;
        boolean singleTop = (mode == ActivityInfo.LAUNCH_SINGLE_TOP)
                || (flags & Intent.FLAG_ACTIVITY_SINGLE_TOP) != 0;
        boolean singleTask = (mode == ActivityInfo.LAUNCH_SINGLE_TASK)
                || (mode == ActivityInfo.LAUNCH_SINGLE_INSTANCE)
                || (mode == 4); // ActivityInfo.LAUNCH_SINGLE_INSTANCE_PER_TASK
        boolean clearTop = singleTask || (flags & Intent.FLAG_ACTIVITY_CLEAR_TOP) != 0;
        boolean reorderToFront = !clearTop && (flags & Intent.FLAG_ACTIVITY_REORDER_TO_FRONT) != 0;

        List<Entry> toDestroy = new ArrayList<>();
        Entry reuseTarget = null;
        Entry pauseTop = null;
        synchronized (SandboxLifecycle.class) {
            if (!sStack.isEmpty() && sStack.get(sStack.size() - 1).className.equals(info.name)
                    && (singleTop || singleTask)) {
                reuseTarget = sStack.get(sStack.size() - 1);
            } else if (clearTop) {
                int hit = -1;
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    if (sStack.get(i).className.equals(info.name)) {
                        hit = i;
                        break;
                    }
                }
                if (hit >= 0) {
                    for (int i = sStack.size() - 1; i > hit; --i) {
                        toDestroy.add(sStack.remove(i));
                    }
                    if (singleTask || singleTop) {
                        reuseTarget = sStack.get(hit);
                    } else {
                        toDestroy.add(sStack.remove(hit));
                    }
                }
            } else if (reorderToFront) {
                int hit = -1;
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    if (sStack.get(i).className.equals(info.name)) {
                        hit = i;
                        break;
                    }
                }
                if (hit >= 0) {
                    reuseTarget = sStack.get(hit);
                    if (hit < sStack.size() - 1) {
                        pauseTop = sStack.get(sStack.size() - 1);
                        sStack.remove(hit);
                        sStack.add(reuseTarget);
                    }
                }
            }
        }
        if (pauseTop != null && !pauseTop.paused) {
            pauseTop.paused = true;
            try {
                SandboxTransactions.dispatchPauseTransaction(pauseTop.token);
            } catch (Throwable t) {
                Log.w(TAG, "Pause top failed during reorderToFront for " + pauseTop.className + ": " + t.getMessage());
            }
        }
        for (Entry victim : toDestroy) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(victim.token, true);
            } catch (Throwable t) {
                Log.w(TAG, "ClearTop destroy failed for " + victim.className + ": " + t.getMessage());
            }
        }
        if (reuseTarget != null) {
            if (reuseTarget.paused) {
                reuseTarget.paused = false;
                try {
                    SandboxTransactions.dispatchResumeTransaction(reuseTarget.token);
                } catch (Throwable t) {
                    Log.w(TAG, "Resume reused failed for " + reuseTarget.className + ": " + t.getMessage());
                }
            }
            SandboxTransactions.dispatchNewIntent(reuseTarget.token, new Intent(intent));
            Log.i(TAG, "Reused guest Activity instance: " + reuseTarget.className);
            return 0;
        }

        IBinder vtoken = null;
        try {
            vtoken = SandboxBinderBridge.nativeNewVirtualToken();
        } catch (Throwable ignored) {
        }
        final IBinder token = vtoken != null ? vtoken : new Binder();
        String affinity = (info.taskAffinity != null && !info.taskAffinity.isEmpty())
                ? info.taskAffinity : info.packageName;
        boolean forwardResult = (flags & Intent.FLAG_ACTIVITY_FORWARD_RESULT) != 0;
        Entry prevTop;
        IBinder effCaller = resultTo;
        String effWho = resultWho;
        int effReq = reqCode;
        synchronized (SandboxLifecycle.class) {
            sKnownTokens.put(token, Boolean.TRUE);
            prevTop = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (forwardResult) {
                Entry src = null;
                if (resultTo != null) {
                    for (Entry e : sStack) {
                        if (e.token == resultTo) {
                            src = e;
                            break;
                        }
                    }
                } else {
                    src = prevTop;
                }
                if (src != null && src.callerToken != null && src.requestCode >= 0) {
                    effCaller = src.callerToken;
                    effWho = src.resultWho;
                    effReq = src.requestCode;
                    src.callerToken = null;
                    src.resultWho = null;
                    src.requestCode = -1;
                }
            }
            sStack.add(new Entry(token, info.name, affinity, effCaller, effWho, effReq));
        }
        if (prevTop != null && !prevTop.paused) {
            prevTop.paused = true;
            try {
                SandboxTransactions.dispatchPauseTransaction(prevTop.token);
            } catch (Throwable t) {
                Log.w(TAG, "Pause caller failed before launching " + info.name + ": " + t.getMessage());
            }
        }
        try {
            SandboxTransactions.dispatchLaunchTransaction(sHost, token, intent, info);
            Log.i(TAG, "Launched guest Activity via ClientTransaction: " + info.name);
            return 0; // ActivityManager.START_SUCCESS
        } catch (Throwable t) {
            Log.e(TAG, "ClientTransaction launch failed for " + info.name, t);
            synchronized (SandboxLifecycle.class) {
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    if (sStack.get(i).token == token) sStack.remove(i);
                }
            }
            return -1;
        }
    }

    static boolean finishSubActivityFromBinder(IBinder callerToken, String resultWho, int reqCode) {
        List<Entry> victims = new ArrayList<>();
        synchronized (SandboxLifecycle.class) {
            boolean callerExists = false;
            for (Entry e : sStack) {
                if (e.token == callerToken) {
                    callerExists = true;
                    break;
                }
            }
            if (!callerExists) return false;
            for (int i = sStack.size() - 1; i >= 0; --i) {
                Entry e = sStack.get(i);
                boolean whoOk = (resultWho == null) ? (e.resultWho == null) : resultWho.equals(e.resultWho);
                if (e.callerToken == callerToken && e.requestCode == reqCode && whoOk) {
                    e.callerToken = null;
                    e.requestCode = -1;
                    victims.add(sStack.remove(i));
                }
            }
        }
        for (Entry victim : victims) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(victim.token, true);
            } catch (Throwable t) {
                Log.w(TAG, "finishSubActivity destroy failed for " + victim.className + ": " + t.getMessage());
            }
        }
        resumeTopIfPaused();
        return true;
    }

    static boolean finishFromBinder(IBinder token, int resultCode, Intent data) {
        Entry entry;
        synchronized (SandboxLifecycle.class) {
            entry = findEntry(token);
            if (entry == null) return false;
        }
        try {
            SandboxTransactions.dispatchDestroyTransaction(token, true);
        } catch (Throwable t) {
            Log.w(TAG, "Destroy transaction failed: " + t.getMessage());
        }
        if (entry.callerToken != null && entry.requestCode >= 0) {
            try {
                SandboxTransactions.dispatchActivityResult(entry.callerToken, entry.resultWho,
                        entry.requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
        boolean handled = onDestroyedFromBinder(token);
        resumeTopIfPaused();
        return handled;
    }

    static boolean onDestroyedFromBinder(IBinder token) {
        boolean empty;
        synchronized (SandboxLifecycle.class) {
            boolean found = false;
            for (int i = sStack.size() - 1; i >= 0; --i) {
                if (sStack.get(i).token == token) {
                    sStack.remove(i);
                    found = true;
                    break;
                }
            }
            if (!found) return false;
            empty = sStack.isEmpty();
        }
        if (empty) {
            StubActivity.finishHost();
        }
        return true;
    }

    static boolean onStoppedFromBinder(IBinder token) {
        Entry e = findEntry(token);
        if (e == null) return false;
        e.paused = true;
        return true;
    }

    static int requestPermissionsFromBinder(String[] perms, IBinder resultTo,
                                            String resultWho, int reqCode) {
        StubActivity host = sHost;
        if (host == null || perms == null) return -1;
        // Resolve declared host permissions first. Asking PermissionController for
        // an undeclared or non-runtime permission (e.g. com.oculus.permission.*)
        // flashes PicoVrGrantPermissionsActivity for ~20 ms,
        // triggering a transient StubActivity.onPause() that deadlocks Unity 2022.3.
        Set<String> hostDeclared = new HashSet<>();
        PackageManager pm = host.getPackageManager();
        try {
            PackageInfo hostPi = pm.getPackageInfo(
                    host.getPackageName(), PackageManager.GET_PERMISSIONS);
            if (hostPi != null && hostPi.requestedPermissions != null) {
                for (String hp : hostPi.requestedPermissions) {
                    if (hp != null) hostDeclared.add(hp);
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "Cannot inspect host requestedPermissions: " + t.getMessage());
        }
        // On API 30+/33+, WRITE_EXTERNAL_STORAGE and READ_EXTERNAL_STORAGE are
        // deprecated (maxSdkVersion=29/32); auto-grant them for virtualized guest
        // storage redirected by seccomp to prevent Unity ANRs and startup stalls.
        int[] results = new int[perms.length];
        List<String> toPrompt = new ArrayList<>();
        for (int i = 0; i < perms.length; ++i) {
            String p = perms[i];
            if (p == null) {
                results[i] = PackageManager.PERMISSION_DENIED;
            } else if (Build.VERSION.SDK_INT >= 33
                    && android.Manifest.permission.READ_EXTERNAL_STORAGE.equals(p)) {
                results[i] = PackageManager.PERMISSION_GRANTED;
            } else if (Build.VERSION.SDK_INT >= 30
                    && android.Manifest.permission.WRITE_EXTERNAL_STORAGE.equals(p)) {
                results[i] = PackageManager.PERMISSION_GRANTED;
            } else if (host.checkSelfPermission(p) == PackageManager.PERMISSION_GRANTED) {
                results[i] = PackageManager.PERMISSION_GRANTED;
            } else {
                results[i] = PackageManager.PERMISSION_DENIED;
                if (hostDeclared.contains(p) && isRuntimePermission(pm, p)) {
                    toPrompt.add(p);
                }
            }
        }
        if (toPrompt.isEmpty()) {
            Log.i(TAG, "Resolved guest permissions locally: " + Arrays.toString(perms)
                    + " -> " + Arrays.toString(results)
                    + " (who=" + resultWho + " req=" + reqCode + ")");
            final String[] copyPerms = perms.clone();
            final int[] copyResults = results;
            final IBinder targetToken = resultTo;
            final String targetWho = resultWho;
            final int targetReq = reqCode;
            new Handler(Looper.getMainLooper()).post(new Runnable() {
                @Override public void run() {
                    deliverPermissionResult(targetToken, targetWho, targetReq, copyPerms, copyResults);
                }
            });
            return 0;
        }
        synchronized (SandboxLifecycle.class) {
            sPendingPerms = perms.clone();
            sPendingPermResults = results;
            sPendingPermToken = resultTo;
            sPendingPermWho = resultWho;
            sPendingPermReqCode = reqCode;
        }
        Log.i(TAG, "Prompting host for guest permissions: " + toPrompt);
        host.requestPermissions(toPrompt.toArray(new String[0]), GUEST_PERM_REQUEST);
        return 0;
    }

    private static boolean isRuntimePermission(PackageManager pm, String perm) {
        try {
            PermissionInfo pi = pm.getPermissionInfo(perm, 0);
            if (Build.VERSION.SDK_INT >= 28) {
                return pi.getProtection() == PermissionInfo.PROTECTION_DANGEROUS;
            }
            return (pi.protectionLevel & PermissionInfo.PROTECTION_MASK_BASE)
                    == PermissionInfo.PROTECTION_DANGEROUS;
        } catch (Throwable ignored) {
            return false;
        }
    }

    static void onHostRequestPermissionsResult(int requestCode, String[] perms, int[] grants) {
        if (requestCode != GUEST_PERM_REQUEST) return;
        String[] fullPerms;
        int[] fullResults;
        IBinder targetToken;
        String targetWho;
        int targetReq;
        synchronized (SandboxLifecycle.class) {
            fullPerms = sPendingPerms;
            fullResults = sPendingPermResults;
            targetToken = sPendingPermToken;
            targetWho = sPendingPermWho;
            targetReq = sPendingPermReqCode;
            sPendingPerms = null;
            sPendingPermResults = null;
            sPendingPermToken = null;
            sPendingPermWho = null;
            sPendingPermReqCode = 0;
        }
        if (fullPerms != null && fullResults != null && perms != null && grants != null) {
            for (int j = 0; j < perms.length && j < grants.length; ++j) {
                for (int i = 0; i < fullPerms.length; ++i) {
                    if (perms[j] != null && perms[j].equals(fullPerms[i])) {
                        fullResults[i] = grants[j];
                    }
                }
            }
            deliverPermissionResult(targetToken, targetWho, targetReq, fullPerms, fullResults);
            return;
        }
        deliverPermissionResult(targetToken, targetWho, targetReq, perms, grants);
    }

    static void onHostActivityResult(int requestCode, int resultCode, Intent data) {
        Entry top;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
        }
        if (top != null) {
            try {
                SandboxTransactions.dispatchActivityResult(top.token, null, requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
    }

    static void onHostPause() {
        Entry top;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (top != null) {
                top.paused = true;
            }
        }
        if (top != null) {
            try {
                SandboxTransactions.dispatchPauseTransaction(top.token);
            } catch (Throwable t) {
                Log.w(TAG, "dispatchPauseTransaction failed: " + t.getMessage());
            }
        }
    }

    static void onHostResume() {
        Entry top;
        boolean shouldResume = false;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (top != null && top.paused) {
                top.paused = false;
                shouldResume = true;
            }
        }
        if (shouldResume) {
            try {
                SandboxTransactions.dispatchResumeTransaction(top.token);
                Log.i(TAG, "Resumed guest Activity: " + top.className);
            } catch (Throwable t) {
                Log.w(TAG, "dispatchResumeTransaction failed: " + t.getMessage());
            }
        }
    }

    static void onHostDestroy() {
        List<Entry> copy;
        synchronized (SandboxLifecycle.class) {
            copy = new ArrayList<>(sStack);
            sStack.clear();
        }
        for (int i = copy.size() - 1; i >= 0; --i) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(copy.get(i).token, true);
            } catch (Throwable ignored) {
            }
        }
    }

    private static void deliverPermissionResult(IBinder resultTo, String resultWho, int reqCode,
                                                String[] perms, int[] grants) {
        IBinder targetToken = (resultTo != null && SandboxTransactions.findActivityByToken(resultTo) != null)
                ? resultTo : null;
        if (targetToken == null) {
            Entry top;
            synchronized (SandboxLifecycle.class) {
                top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            }
            if (top == null) return;
            targetToken = top.token;
        }
        if (resultWho != null) {
            Intent data = new Intent("android.content.pm.action.REQUEST_PERMISSIONS");
            data.putExtra("android.content.pm.extra.REQUEST_PERMISSIONS_NAMES", perms);
            data.putExtra("android.content.pm.extra.REQUEST_PERMISSIONS_RESULTS", grants);
            SandboxTransactions.dispatchActivityResult(targetToken, resultWho, reqCode, Activity.RESULT_OK, data);
            return;
        }
        Activity act = SandboxTransactions.findActivityByToken(targetToken);
        if (act != null) {
            act.onRequestPermissionsResult(reqCode >= 0 ? reqCode : 0, perms, grants);
        }
    }
}
