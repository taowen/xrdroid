// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.PermissionInfo;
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

/**
 * Runtime permission resolution, REQUEST_PERMISSIONS / REQUEST_PERMISSIONS_VR
 * routing, and API 30+/33+ storage permission compatibility for sandboxed
 * guests. Split out of SandboxLifecycle.java.
 */
final class SandboxPermissions {
    private static final String TAG = "XRdroid";
    private static final int GUEST_PERM_REQUEST = 0x5659;

    private static String[] sPendingPerms;
    private static int[] sPendingPermResults;
    private static IBinder sPendingPermToken;
    private static String sPendingPermWho;
    private static int sPendingPermReqCode;

    private SandboxPermissions() {}

    static int requestFromBinder(String[] perms, IBinder resultTo,
                                 String resultWho, int reqCode) {
        StubActivity host = SandboxHostCoordinator.activeHost();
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
        synchronized (SandboxPermissions.class) {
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

    static void onHostResult(int requestCode, String[] perms, int[] grants) {
        if (requestCode != GUEST_PERM_REQUEST) return;
        String[] fullPerms;
        int[] fullResults;
        IBinder targetToken;
        String targetWho;
        int targetReq;
        synchronized (SandboxPermissions.class) {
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

    private static void deliverPermissionResult(IBinder resultTo, String resultWho, int reqCode,
                                                String[] perms, int[] grants) {
        IBinder targetToken = (resultTo != null && SandboxTransactions.findActivityByToken(resultTo) != null)
                ? resultTo : SandboxActivityStack.topToken();
        if (targetToken == null) return;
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
