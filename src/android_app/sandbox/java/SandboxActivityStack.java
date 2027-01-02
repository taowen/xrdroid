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
 * holding {@link #lock}.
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

    private final Object lock = new Object();
    private final List<Entry> entries = new ArrayList<>();
    // Keep the original window association for late Binder calls during teardown.
    private final WeakHashMap<IBinder, IBinder> knownTokens = new WeakHashMap<>();

    boolean isEmpty() {
        synchronized (lock) {
            return entries.isEmpty();
        }
    }

    Entry top() {
        synchronized (lock) {
            return topLocked();
        }
    }

    IBinder topToken() {
        synchronized (lock) {
            Entry top = topLocked();
            return top != null ? top.token : null;
        }
    }

    Entry find(IBinder token) {
        synchronized (lock) {
            return findLocked(token);
        }
    }

    IBinder hostTokenFor(IBinder token) {
        synchronized (lock) {
            return knownTokens.get(token);
        }
    }

    boolean hasEntriesForHostToken(IBinder hostToken) {
        if (hostToken == null) return false;
        synchronized (lock) {
            for (Entry e : entries) {
                if (knownTokens.get(e.token) == hostToken) return true;
            }
            return false;
        }
    }

    boolean isVirtualToken(IBinder token) {
        synchronized (lock) {
            return token != null && knownTokens.containsKey(token);
        }
    }

    boolean isRootVirtualToken(IBinder token) {
        synchronized (lock) {
            return token != null && !entries.isEmpty() && entries.get(0).token == token;
        }
    }

    boolean isTopVirtualToken(IBinder token) {
        synchronized (lock) {
            return token != null && !entries.isEmpty() && entries.get(entries.size() - 1).token == token;
        }
    }

    String callingPackageForToken(IBinder token) {
        synchronized (lock) {
            Entry e = findLocked(token);
            if (e == null || e.callerToken == null || e.requestCode < 0) return null;
            return SandboxPackageStore.guestPackage();
        }
    }

    ComponentName callingActivityForToken(IBinder token) {
        synchronized (lock) {
            Entry e = findLocked(token);
            if (e == null || e.callerToken == null || e.requestCode < 0) return null;
            Entry caller = findLocked(e.callerToken);
            String pkg = SandboxPackageStore.guestPackage();
            if (caller == null || pkg == null) return null;
            return new ComponentName(pkg, caller.className);
        }
    }

    ComponentName activityClassForToken(IBinder token) {
        synchronized (lock) {
            Entry e = findLocked(token);
            String pkg = SandboxPackageStore.guestPackage();
            if (e == null || pkg == null) return null;
            return new ComponentName(pkg, e.className);
        }
    }

    LaunchPlan planReuseOrClear(String className, boolean singleTop, boolean singleTask,
                                boolean clearTop, boolean reorderToFront) {
        synchronized (lock) {
            List<Entry> toDestroy = new ArrayList<>();
            Entry reuseTarget = null;
            Entry pauseTop = null;
            if (!entries.isEmpty() && entries.get(entries.size() - 1).className.equals(className)
                    && (singleTop || singleTask)) {
                reuseTarget = entries.get(entries.size() - 1);
            } else if (clearTop) {
                int hit = findLastIndexByClassLocked(className);
                if (hit >= 0) {
                    for (int i = entries.size() - 1; i > hit; --i) {
                        toDestroy.add(entries.remove(i));
                    }
                    if (singleTask || singleTop) {
                        reuseTarget = entries.get(hit);
                    } else {
                        toDestroy.add(entries.remove(hit));
                    }
                }
            } else if (reorderToFront) {
                int hit = findLastIndexByClassLocked(className);
                if (hit >= 0) {
                    reuseTarget = entries.get(hit);
                    if (hit < entries.size() - 1) {
                        Entry curTop = entries.get(entries.size() - 1);
                        if (curTop.state != STATE_PAUSED) {
                            curTop.state = STATE_PAUSED;
                            pauseTop = curTop;
                        }
                        entries.remove(hit);
                        entries.add(reuseTarget);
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

    Entry pushNew(IBinder token, IBinder hostToken, ActivityInfo info, int flags,
                  IBinder resultTo, String resultWho, int reqCode) {
        synchronized (lock) {
            knownTokens.put(token, hostToken);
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
            entries.add(new Entry(token, info.name, affinity, effCaller, effWho, effReq, STATE_RESUMED));
            if (prevTop != null && prevTop.state != STATE_PAUSED) {
                prevTop.state = STATE_PAUSED;
                return prevTop;
            }
            return null;
        }
    }

    // Snapshot caller metadata and mark FINISHED atomically (mirrors FUN_00258878).
    FinishInfo beginFinish(IBinder token) {
        synchronized (lock) {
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

    boolean markResumedIfPaused(IBinder token) {
        synchronized (lock) {
            Entry e = findLocked(token);
            if (e == null || e.state != STATE_PAUSED) return false;
            e.state = STATE_RESUMED;
            return true;
        }
    }

    boolean markTopResumedIfPaused(IBinder expectedToken) {
        synchronized (lock) {
            Entry top = topLocked();
            if (top == null || top.token != expectedToken || top.state != STATE_PAUSED) return false;
            top.state = STATE_RESUMED;
            return true;
        }
    }

    Entry markTopResumedIfPaused() {
        synchronized (lock) {
            Entry top = topLocked();
            if (top == null || top.state != STATE_PAUSED) return null;
            top.state = STATE_RESUMED;
            return top;
        }
    }

    Entry markTopPaused() {
        synchronized (lock) {
            Entry top = topLocked();
            if (top == null) return null;
            if (top.state != STATE_FINISHED) {
                top.state = STATE_PAUSED;
            }
            return top;
        }
    }

    boolean markStopped(IBinder token) {
        synchronized (lock) {
            Entry e = findLocked(token);
            if (e == null) return false;
            if (e.state != STATE_FINISHED) {
                e.state = STATE_PAUSED;
            }
            return true;
        }
    }

    boolean removeByToken(IBinder token) {
        synchronized (lock) {
            for (int i = entries.size() - 1; i >= 0; --i) {
                if (entries.get(i).token == token) {
                    entries.remove(i);
                    clearDanglingCallersLocked(token);
                    return true;
                }
            }
            return false;
        }
    }

    void removeForHostToken(IBinder hostToken, List<Entry> removed) {
        if (hostToken == null) return;
        synchronized (lock) {
            for (int i = entries.size() - 1; i >= 0; --i) {
                if (knownTokens.get(entries.get(i).token) == hostToken) {
                    Entry victim = entries.remove(i);
                    victim.state = STATE_FINISHED;
                    removed.add(victim);
                    clearDanglingCallersLocked(victim.token);
                }
            }
        }
    }

    void drainAll(List<Entry> removed) {
        synchronized (lock) {
            for (int i = entries.size() - 1; i >= 0; --i) {
                Entry victim = entries.remove(i);
                victim.state = STATE_FINISHED;
                removed.add(victim);
            }
        }
    }

    List<Entry> removeAffinity(IBinder token) {
        synchronized (lock) {
            int idx = -1;
            for (int i = entries.size() - 1; i >= 0; --i) {
                if (entries.get(i).token == token) {
                    idx = i;
                    break;
                }
            }
            if (idx < 0) return null;
            List<Entry> victims = new ArrayList<>();
            String aff = entries.get(idx).taskAffinity;
            for (int i = idx; i >= 0; --i) {
                Entry e = entries.get(i);
                if (!aff.equals(e.taskAffinity)) break;
                e.state = STATE_FINISHED;
                victims.add(entries.remove(i));
            }
            for (Entry victim : victims) {
                clearDanglingCallersLocked(victim.token);
            }
            return victims;
        }
    }

    List<Entry> removeSubActivities(IBinder callerToken, String resultWho, int reqCode) {
        synchronized (lock) {
            if (findLocked(callerToken) == null) return null;
            List<Entry> victims = new ArrayList<>();
            for (int i = entries.size() - 1; i >= 0; --i) {
                Entry e = entries.get(i);
                boolean whoOk = (resultWho == null) ? (e.resultWho == null) : resultWho.equals(e.resultWho);
                if (e.callerToken == callerToken && e.requestCode == reqCode && whoOk) {
                    e.callerToken = null;
                    e.requestCode = -1;
                    e.state = STATE_FINISHED;
                    victims.add(entries.remove(i));
                }
            }
            for (Entry victim : victims) {
                clearDanglingCallersLocked(victim.token);
            }
            return victims;
        }
    }

    void clear() {
        synchronized (lock) {
            entries.clear();
            knownTokens.clear();
        }
    }

    private Entry topLocked() {
        return entries.isEmpty() ? null : entries.get(entries.size() - 1);
    }

    private Entry findLocked(IBinder token) {
        for (Entry e : entries) {
            if (e.token == token) return e;
        }
        return null;
    }

    // Mirror FUN_00258a60: drop dangling parent/caller references when a slot is removed.
    private void clearDanglingCallersLocked(IBinder removedToken) {
        for (Entry e : entries) {
            if (e.callerToken == removedToken) {
                e.callerToken = null;
                e.resultWho = null;
                e.requestCode = -1;
            }
        }
    }

    private int findLastIndexByClassLocked(String className) {
        for (int i = entries.size() - 1; i >= 0; --i) {
            if (entries.get(i).className.equals(className)) return i;
        }
        return -1;
    }
}
