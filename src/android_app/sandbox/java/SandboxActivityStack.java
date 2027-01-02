// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.os.IBinder;
import java.util.ArrayList;
import java.util.List;
import java.util.WeakHashMap;

/**
 * Self-synchronized virtual Activity stack and token-to-host association
 * registry modeled after sanbuff-cpp's VdActivityStateMgr / VdActSlot
 * (vdesk_activity_state.cpp).
 *
 * This is a pure leaf module: it never calls SandboxLifecycle,
 * SandboxHostCoordinator, Android IPC, or ClientTransaction helpers while
 * holding {@link #LOCK}.
 */
final class SandboxActivityStack {
    // Explicit slot lifecycle states matching VdActSlot::state in vdesk_activity_state.cpp.
    static final int STATE_CREATED = 0;
    static final int STATE_RESUMED = 1;
    static final int STATE_PAUSED = 3;
    static final int STATE_FINISHED = 4;

    static final class Entry {
        final IBinder token;
        final String className;
        final String taskAffinity;
        private IBinder callerToken;
        private String resultWho;
        private int requestCode;
        private int state;

        Entry(IBinder token, String className, String taskAffinity,
              IBinder callerToken, String resultWho, int reqCode, int state) {
            this.token = token;
            this.className = className;
            this.taskAffinity = taskAffinity != null ? taskAffinity : "";
            this.callerToken = callerToken;
            this.resultWho = resultWho;
            this.requestCode = reqCode;
            this.state = state;
        }
    }

    static final class FinishInfo {
        final String className;
        final IBinder callerToken;
        final String resultWho;
        final int requestCode;

        FinishInfo(String className, IBinder callerToken, String resultWho, int requestCode) {
            this.className = className;
            this.callerToken = callerToken;
            this.resultWho = resultWho;
            this.requestCode = requestCode;
        }
    }

    static final class LaunchPlan {
        final Entry reuseTarget;
        final Entry pauseTop;
        final List<Entry> toDestroy;

        LaunchPlan(Entry reuseTarget, Entry pauseTop, List<Entry> toDestroy) {
            this.reuseTarget = reuseTarget;
            this.pauseTop = pauseTop;
            this.toDestroy = toDestroy;
        }
    }

    private static final Object LOCK = new Object();
    private static final List<Entry> ENTRIES = new ArrayList<>();
    // Keep the original window association for late Binder calls during teardown.
    private static final WeakHashMap<IBinder, IBinder> KNOWN_TOKENS = new WeakHashMap<>();

    private SandboxActivityStack() {}

    static boolean isEmpty() {
        synchronized (LOCK) {
            return ENTRIES.isEmpty();
        }
    }

    static Entry top() {
        synchronized (LOCK) {
            return topLocked();
        }
    }

    static IBinder topToken() {
        synchronized (LOCK) {
            Entry top = topLocked();
            return top != null ? top.token : null;
        }
    }

    static Entry find(IBinder token) {
        synchronized (LOCK) {
            return findLocked(token);
        }
    }

    static IBinder hostTokenFor(IBinder token) {
        synchronized (LOCK) {
            return KNOWN_TOKENS.get(token);
        }
    }

    static boolean hasEntriesForHostToken(IBinder hostToken) {
        if (hostToken == null) return false;
        synchronized (LOCK) {
            for (Entry e : ENTRIES) {
                if (KNOWN_TOKENS.get(e.token) == hostToken) return true;
            }
            return false;
        }
    }

    static boolean isVirtualToken(IBinder token) {
        synchronized (LOCK) {
            return token != null && KNOWN_TOKENS.containsKey(token);
        }
    }

    static boolean isRootVirtualToken(IBinder token) {
        synchronized (LOCK) {
            return token != null && !ENTRIES.isEmpty() && ENTRIES.get(0).token == token;
        }
    }

    static boolean isTopVirtualToken(IBinder token) {
        synchronized (LOCK) {
            return token != null && !ENTRIES.isEmpty() && ENTRIES.get(ENTRIES.size() - 1).token == token;
        }
    }

    static String callingPackageForToken(IBinder token) {
        synchronized (LOCK) {
            Entry e = findLocked(token);
            if (e == null || e.callerToken == null || e.requestCode < 0) return null;
            return SandboxPackageStore.guestPackage();
        }
    }

    static ComponentName callingActivityForToken(IBinder token) {
        synchronized (LOCK) {
            Entry e = findLocked(token);
            if (e == null || e.callerToken == null || e.requestCode < 0) return null;
            Entry caller = findLocked(e.callerToken);
            String pkg = SandboxPackageStore.guestPackage();
            if (caller == null || pkg == null) return null;
            return new ComponentName(pkg, caller.className);
        }
    }

    static ComponentName activityClassForToken(IBinder token) {
        synchronized (LOCK) {
            Entry e = findLocked(token);
            String pkg = SandboxPackageStore.guestPackage();
            if (e == null || pkg == null) return null;
            return new ComponentName(pkg, e.className);
        }
    }

    static LaunchPlan planReuseOrClear(String className, boolean singleTop, boolean singleTask,
                                       boolean clearTop, boolean reorderToFront) {
        synchronized (LOCK) {
            List<Entry> toDestroy = new ArrayList<>();
            Entry reuseTarget = null;
            Entry pauseTop = null;
            if (!ENTRIES.isEmpty() && ENTRIES.get(ENTRIES.size() - 1).className.equals(className)
                    && (singleTop || singleTask)) {
                reuseTarget = ENTRIES.get(ENTRIES.size() - 1);
            } else if (clearTop) {
                int hit = findLastIndexByClassLocked(className);
                if (hit >= 0) {
                    for (int i = ENTRIES.size() - 1; i > hit; --i) {
                        toDestroy.add(ENTRIES.remove(i));
                    }
                    if (singleTask || singleTop) {
                        reuseTarget = ENTRIES.get(hit);
                    } else {
                        toDestroy.add(ENTRIES.remove(hit));
                    }
                }
            } else if (reorderToFront) {
                int hit = findLastIndexByClassLocked(className);
                if (hit >= 0) {
                    reuseTarget = ENTRIES.get(hit);
                    if (hit < ENTRIES.size() - 1) {
                        Entry curTop = ENTRIES.get(ENTRIES.size() - 1);
                        if (curTop.state != STATE_PAUSED) {
                            curTop.state = STATE_PAUSED;
                            pauseTop = curTop;
                        }
                        ENTRIES.remove(hit);
                        ENTRIES.add(reuseTarget);
                    }
                }
            }
            for (Entry removed : toDestroy) {
                removed.state = STATE_FINISHED;
                clearDanglingCallersLocked(removed.token);
            }
            return new LaunchPlan(reuseTarget, pauseTop, toDestroy);
        }
    }

    static Entry pushNew(IBinder token, IBinder hostToken, ActivityInfo info, int flags,
                         IBinder resultTo, String resultWho, int reqCode) {
        synchronized (LOCK) {
            KNOWN_TOKENS.put(token, hostToken);
            String affinity = (info.taskAffinity != null && !info.taskAffinity.isEmpty())
                    ? info.taskAffinity : info.packageName;
            Entry prevTop = topLocked();
            IBinder effCaller = resultTo;
            String effWho = resultWho;
            int effReq = reqCode;
            // Mirror vd_act_forward_slot_result in vdesk_activity_state.cpp.
            if ((flags & Intent.FLAG_ACTIVITY_FORWARD_RESULT) != 0) {
                Entry src = resultTo != null ? findLocked(resultTo) : prevTop;
                if (src != null && src.callerToken != null && src.requestCode >= 0) {
                    effCaller = src.callerToken;
                    effWho = src.resultWho;
                    effReq = src.requestCode;
                    src.callerToken = null;
                    src.resultWho = null;
                    src.requestCode = -1;
                }
            }
            ENTRIES.add(new Entry(token, info.name, affinity, effCaller, effWho, effReq, STATE_RESUMED));
            if (prevTop != null && prevTop.state != STATE_PAUSED) {
                prevTop.state = STATE_PAUSED;
                return prevTop;
            }
            return null;
        }
    }

    // Snapshot caller metadata and mark FINISHED atomically (mirrors FUN_00258878).
    static FinishInfo beginFinish(IBinder token) {
        synchronized (LOCK) {
            Entry e = findLocked(token);
            if (e == null) return null;
            FinishInfo info = new FinishInfo(e.className, e.callerToken, e.resultWho, e.requestCode);
            e.callerToken = null;
            e.resultWho = null;
            e.requestCode = -1;
            e.state = STATE_FINISHED;
            return info;
        }
    }

    static boolean markResumedIfPaused(IBinder token) {
        synchronized (LOCK) {
            Entry e = findLocked(token);
            if (e == null || e.state != STATE_PAUSED) return false;
            e.state = STATE_RESUMED;
            return true;
        }
    }

    static boolean markTopResumedIfPaused(IBinder expectedToken) {
        synchronized (LOCK) {
            Entry top = topLocked();
            if (top == null || top.token != expectedToken || top.state != STATE_PAUSED) return false;
            top.state = STATE_RESUMED;
            return true;
        }
    }

    static Entry markTopResumedIfPaused() {
        synchronized (LOCK) {
            Entry top = topLocked();
            if (top == null || top.state != STATE_PAUSED) return null;
            top.state = STATE_RESUMED;
            return top;
        }
    }

    static Entry markTopPaused() {
        synchronized (LOCK) {
            Entry top = topLocked();
            if (top == null) return null;
            if (top.state != STATE_FINISHED) {
                top.state = STATE_PAUSED;
            }
            return top;
        }
    }

    static boolean markStopped(IBinder token) {
        synchronized (LOCK) {
            Entry e = findLocked(token);
            if (e == null) return false;
            if (e.state != STATE_FINISHED) {
                e.state = STATE_PAUSED;
            }
            return true;
        }
    }

    static boolean removeByToken(IBinder token) {
        synchronized (LOCK) {
            for (int i = ENTRIES.size() - 1; i >= 0; --i) {
                if (ENTRIES.get(i).token == token) {
                    ENTRIES.remove(i);
                    clearDanglingCallersLocked(token);
                    return true;
                }
            }
            return false;
        }
    }

    static void removeForHostToken(IBinder hostToken, List<Entry> removed) {
        if (hostToken == null) return;
        synchronized (LOCK) {
            for (int i = ENTRIES.size() - 1; i >= 0; --i) {
                if (KNOWN_TOKENS.get(ENTRIES.get(i).token) == hostToken) {
                    Entry victim = ENTRIES.remove(i);
                    victim.state = STATE_FINISHED;
                    removed.add(victim);
                    clearDanglingCallersLocked(victim.token);
                }
            }
        }
    }

    static void drainAll(List<Entry> removed) {
        synchronized (LOCK) {
            for (int i = ENTRIES.size() - 1; i >= 0; --i) {
                Entry victim = ENTRIES.remove(i);
                victim.state = STATE_FINISHED;
                removed.add(victim);
            }
        }
    }

    static List<Entry> removeAffinity(IBinder token) {
        synchronized (LOCK) {
            int idx = -1;
            for (int i = ENTRIES.size() - 1; i >= 0; --i) {
                if (ENTRIES.get(i).token == token) {
                    idx = i;
                    break;
                }
            }
            if (idx < 0) return null;
            List<Entry> victims = new ArrayList<>();
            String aff = ENTRIES.get(idx).taskAffinity;
            for (int i = idx; i >= 0; --i) {
                Entry e = ENTRIES.get(i);
                if (!aff.equals(e.taskAffinity)) break;
                e.state = STATE_FINISHED;
                victims.add(ENTRIES.remove(i));
            }
            for (Entry victim : victims) {
                clearDanglingCallersLocked(victim.token);
            }
            return victims;
        }
    }

    static List<Entry> removeSubActivities(IBinder callerToken, String resultWho, int reqCode) {
        synchronized (LOCK) {
            if (findLocked(callerToken) == null) return null;
            List<Entry> victims = new ArrayList<>();
            for (int i = ENTRIES.size() - 1; i >= 0; --i) {
                Entry e = ENTRIES.get(i);
                boolean whoOk = (resultWho == null) ? (e.resultWho == null) : resultWho.equals(e.resultWho);
                if (e.callerToken == callerToken && e.requestCode == reqCode && whoOk) {
                    e.callerToken = null;
                    e.requestCode = -1;
                    e.state = STATE_FINISHED;
                    victims.add(ENTRIES.remove(i));
                }
            }
            for (Entry victim : victims) {
                clearDanglingCallersLocked(victim.token);
            }
            return victims;
        }
    }

    static void clear() {
        synchronized (LOCK) {
            ENTRIES.clear();
            KNOWN_TOKENS.clear();
        }
    }

    private static Entry topLocked() {
        return ENTRIES.isEmpty() ? null : ENTRIES.get(ENTRIES.size() - 1);
    }

    private static Entry findLocked(IBinder token) {
        for (Entry e : ENTRIES) {
            if (e.token == token) return e;
        }
        return null;
    }

    // Mirror FUN_00258a60: drop dangling parent/caller references when a slot is removed.
    private static void clearDanglingCallersLocked(IBinder removedToken) {
        for (Entry e : ENTRIES) {
            if (e.callerToken == removedToken) {
                e.callerToken = null;
                e.resultWho = null;
                e.requestCode = -1;
            }
        }
    }

    private static int findLastIndexByClassLocked(String className) {
        for (int i = ENTRIES.size() - 1; i >= 0; --i) {
            if (ENTRIES.get(i).className.equals(className)) return i;
        }
        return -1;
    }
}
