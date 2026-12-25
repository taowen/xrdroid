// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.content.res.AssetManager;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.os.PatternMatcher;
import android.util.Log;
import java.io.File;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** Original Sanbuff stub routing for target service starts and broadcasts.
 *
 * The target package is not installed in the host package manager, so service
 * starts and broadcasts issued from target code are re-addressed to the
 * manifest-declared Sanbuff stub components:
 *   startService/startForegroundService/stopService/bindService
 *       -> com.sanbuff.stub.StubServiceSvcN (:svcstubN)
 *   sendBroadcast/sendOrderedBroadcast
 *       -> com.sanbuff.stub.StubReceiverRcvN (:rcvstubN)
 * The original payload is preserved in VDSK_ORIG_INTENT next to the same
 * TARGET_* extras StubActivity uses, so the stub side has one launch contract. */
final class XrStubRoutes {
    private static final String TAG = "XrGame";
    private static final String ANDROID_NS = "http://schemas.android.com/apk/res/android";
    private static final String STUB_SERVICE = "com.sanbuff.stub.StubServiceSvc";
    static final String PANEL_SERVICE = "com.sanbuff.stub.StubService$Panel";
    static final String PANEL_RECEIVER = "com.sanbuff.stub.StubReceiverBase$Panel";
    static final String SERVICE_RECEIVER = "com.sanbuff.stub.StubReceiverSvc";
    static final String STUB_RECEIVER = "com.sanbuff.stub.StubReceiverRcv";
    private static final int SLOTS = 10;
    private static volatile PanelMailbox panelMailbox;

    // Let Android deliver local mail to an existing instance. Sending it
    // through a manifest class lookup in ActivityThread would mix
    // host component creation with guest receiver dispatch.
    private static final class PanelMailbox extends android.content.BroadcastReceiver {
        final Context owner;
        final String action;
        final ComponentName panel;

        PanelMailbox(Context owner, int slot) {
            this.owner = owner;
            action = config.hostPkg + ".PANEL_MAIL/" + config.session + "/" + slot;
            panel = new ComponentName(config.hostPkg, PANEL_RECEIVER + slot);
        }

        @Override public void onReceive(Context context, Intent envelope) {
            if (this != panelMailbox || !action.equals(envelope.getAction()) || isOrderedBroadcast()) return;
            Intent request = new Intent(envelope).setComponent(panel);
            if (XrStubRuntime.receive(context, request, this))
                Log.i(TAG, "Local panel receiver scheduled " + panel.getClassName());
        }
    }

    // Only the cold Application transaction registers or retires this instance.
    static void registerPanelMailbox(Context application, int slot) {
        PanelMailbox mailbox = new PanelMailbox(application, slot);
        application.registerReceiver(mailbox, new IntentFilter(mailbox.action), Context.RECEIVER_NOT_EXPORTED);
        panelMailbox = mailbox;
    }

    static void discardPanelMailbox() {
        PanelMailbox mailbox = panelMailbox;
        panelMailbox = null;
        if (mailbox != null) mailbox.owner.unregisterReceiver(mailbox);
    }

    private static final class Config {
        String pkg = "";
        String apk = "";
        String appClass = "";
        String libDir = "";
        String profile = "";
        String hostPkg = "";
        String process;
        String session;
        String imageId;
        boolean valid() { return !pkg.isEmpty() && !apk.isEmpty(); }
    }

    private static final class Component {
        final String name, process;
        Component(String name, String process) { this.name = name; this.process = process; }
    }

    private static final Config config = new Config();
    private static volatile boolean routeWebView;

    static void enableRendererRoute(boolean enabled) { routeWebView = enabled; }

    static Intent rendererTarget(Intent source, long flags) {
        if (!routeWebView || !config.valid() || (flags & 0x80000000L) == 0) return null;
        ComponentName child = source.getComponent();
        if (child == null) return null;
        int slot = XrRuntime.rendererSlot(child.getClassName());
        if (slot < 0) return null;
        PackageInfo provider = android.webkit.WebView.getCurrentWebViewPackage();
        if (provider == null || !child.getPackageName().equals(provider.packageName)) return null;
        Log.i("XrGame", "WebView route slot=" + slot + " package=" + config.pkg);
        return new Intent(source).setPackage(config.hostPkg)
                .setClassName(config.hostPkg, "com.sanbuff.stub.WebViewRendererStub" + slot)
                .putExtra("TARGET_PACKAGE", config.pkg).putExtra("TARGET_PROFILE", config.profile)
                .putExtra("TARGET_WV_SERVICE", child.getClassName());
    }
    private static PackageInfo archive;
    private static String archivePath;

    static String sessionId() { return config.session; }
    static String observerAction() {
        return sessionAction("PRIVATE_CHANGE");
    }
    static String sessionAction(String event) {
        if (!config.valid() || config.hostPkg.isEmpty() || config.session == null
                || config.session.isEmpty()) return null;
        return config.hostPkg + "." + event + "/" + config.pkg + "/" + config.profile + "/" + config.session;
    }
    static boolean ownsPanelLaunch(Context host, int slot, String pkg, String apk, String libDir,
                                   String application, String profile, String session) {
        if (!config.valid() || !config.pkg.equals(pkg) || !config.apk.equals(apk)
                || !config.libDir.equals(libDir) || !config.appClass.equals(application)
                || !config.profile.equals(profile) || !config.session.equals(session)) return false;
        return XrRuntime.panelOwnerPid(host.getFilesDir().getPath(), session, pkg,
                profile, slot, null, null) == android.os.Process.myPid();
    }
    static String processName() { return config.process; }
    static String hostPackage() { return config.hostPkg; }
    static String profile() { return config.profile; }
    private static Map<String, ServiceInfo> services = new LinkedHashMap<>();
    private static Map<String, ComponentName> activityActions = new LinkedHashMap<>();
    private static Map<String, List<IntentFilter>> serviceFilters = new LinkedHashMap<>();
    private static final Map<String, String[][]> processFilters = new LinkedHashMap<>();
    private static Map<String, Component> receivers = new LinkedHashMap<>();
    private static Map<String, List<IntentFilter>> receiverFilters = new LinkedHashMap<>();

    private XrStubRoutes() {}

    static void setConfig(String pkg, String apk, String appClass, String libDir,
                          String profile, String hostPkg, String process, String session, String imageId) {
        routeWebView = false;
        config.pkg = nonNull(pkg);
        config.apk = nonNull(apk);
        config.appClass = nonNull(appClass);
        config.libDir = nonNull(libDir);
        config.profile = nonNull(profile);
        config.hostPkg = nonNull(hostPkg);
        config.process = process;
        config.session = session;
        config.imageId = imageId;
    }

    private static String nonNull(String value) { return value == null ? "" : value; }

    static boolean isGuestTarget(Intent intent) {
        if (intent == null || !config.valid()) return false;
        ComponentName component = intent.getComponent();
        if (component != null) return isGuestPackage(component.getPackageName());
        return isGuestPackage(intent.getPackage());
    }

    private static boolean isGuestPackage(String pkg) {
        return pkg != null && !pkg.isEmpty() && pkg.equals(config.pkg);
    }

    private static String qualify(String pkg, String name) {
        if (name.startsWith(".")) return pkg + name;
        if (!name.contains(".")) return pkg + "." + name;
        return name;
    }

    private static void ensureArchive(Context host) {
        ensureArchive(host, config.apk);
    }

    private static synchronized void ensureArchive(Context host, String apk) {
        if (archive != null && apk.equals(archivePath)) return;
        archivePath = apk;
        archive = null;
        services = new LinkedHashMap<>();
        processFilters.clear();
        receivers = new LinkedHashMap<>();
        serviceFilters = new LinkedHashMap<>();
        activityActions = new LinkedHashMap<>();
        receiverFilters = new LinkedHashMap<>();
        if (apk.isEmpty() || host == null) return;
        try {
            archive = host.getPackageManager().getPackageArchiveInfo(apk,
                    PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
                            | PackageManager.GET_ACTIVITIES | PackageManager.GET_PROVIDERS
                            | PackageManager.GET_META_DATA | PackageManager.GET_PERMISSIONS
                            | PackageManager.MATCH_DISABLED_COMPONENTS);
        } catch (RuntimeException error) {
            Log.w(TAG, "Cannot parse target archive", error);
        }
        if (archive == null) return;
        if (archive.services != null) for (ServiceInfo info : archive.services) {
            if (info == null || info.name == null || !info.enabled) continue;
            services.put(info.name, info);
        }
        if (archive.receivers != null) for (android.content.pm.ActivityInfo info : archive.receivers) {
            if (info == null || info.name == null || !info.enabled) continue;
            String process = info.processName;
            if (process == null || process.isEmpty()) process = archive.applicationInfo.processName;
            receivers.put(info.name, new Component(info.name,
                    process == null || process.isEmpty() ? archive.packageName : process));
        }
        parseFilters(host, apk);
    }

    // Both packages can use 0x7f resource IDs. NC1 runs before the stub's
    // theme is applied, so never add guest loaders to the host Resources.
    private static Resources loadResources(Context host, String apk, PackageInfo pkg) {
        try {
            android.content.pm.ApplicationInfo info =
                    new android.content.pm.ApplicationInfo(pkg.applicationInfo);
            info.sourceDir = info.publicSourceDir = apk;
            if (android.os.Build.VERSION.SDK_INT >= 31)
                return host.getPackageManager().getResourcesForApplication(info,
                        host.getResources().getConfiguration());
            return host.getPackageManager().getResourcesForApplication(info);
        } catch (Throwable error) {
            Log.w(TAG, "Target resources unavailable: " + error);
            return null;
        }
    }

    // AssetManager also contains framework and runtime-added APKs. A
    // name-only lookup can select a different AndroidManifest.xml.
    private static int archiveCookie(AssetManager assets, String path) {
        try {
            return (Integer) AssetManager.class.getMethod("findCookieForPath", String.class)
                    .invoke(assets, path);
        } catch (ReflectiveOperationException | SecurityException unavailable) {
            return 0;
        }
    }

    private static void parseFilters(Context host, String apk) {
        Resources resources = loadResources(host, apk, archive);
        if (resources == null) return;
        AssetManager assets = resources.getAssets();
        int cookie = archiveCookie(assets, apk);
        try (XmlResourceParser xml = assets.openXmlResourceParser(cookie, "AndroidManifest.xml")) {
            parseManifest(resources, xml);
        } catch (Throwable error) {
            Log.w(TAG, "Target manifest filter parse failed: " + error);
        }
    }

    private static void parseManifest(Resources res, XmlResourceParser xml) throws Exception {
        String pkg = archive.packageName;
        Map<String, List<IntentFilter>> index = null;
        ComponentName activity = null;
        int activityRows = 0, actionCount = 0;
        String component = null;
        IntentFilter filter = null;
        int outer = 0;
        while (true) {
            int event = xml.next();
            if (event == XmlResourceParser.END_DOCUMENT) break;
            int depth = xml.getDepth();
            String tag = xml.getName();
            if (event == XmlResourceParser.END_TAG) {
                if (depth == outer) break;
                if (depth == outer + 2) activity = null;
                if (filter != null && depth == outer + 2) {
                    if (filter.countActions() > 0 && component != null && index != null)
                        index.computeIfAbsent(component, k -> new ArrayList<>()).add(filter);
                    filter = null;
                } else if (depth == outer + 1) {
                    activity = null;
                    component = null;
                    index = null;
                }
                continue;
            }
            if (event != XmlResourceParser.START_TAG) continue;
            if (depth == 1 && (!"manifest".equals(tag)
                    || !pkg.equals(xml.getAttributeValue(null, "package")))) {
                Log.w(TAG, "Unexpected manifest package=" + xml.getAttributeValue(null, "package")
                        + " expected=" + pkg);
                return;
            }
            if ("application".equals(tag) && depth == 2) { outer = depth; continue; }
            if (outer == 0) continue;
            if (depth == outer + 1) {
                if ("receiver".equals(tag)) index = receiverFilters;
                else if ("activity".equals(tag) || "activity-alias".equals(tag)) index = null;
                else if ("service".equals(tag)) index = serviceFilters;
                else { component = null; index = null; continue; }
                String name = attr(res, xml, "name");
                component = name == null ? null : qualify(pkg, name);
                actionCount = 0;
            } else if (component != null && depth == outer + 2 && "intent-filter".equals(tag)) {
                if (index == null) {
                    activity = new ComponentName(pkg, component);
                    continue;
                }
                filter = new IntentFilter();
                filter.setPriority(xml.getAttributeIntValue(ANDROID_NS, "priority", 0));
            } else if (activity != null && depth == outer + 3 && "action".equals(tag)) {
                // 0x19d310 keeps MAIN for launcher discovery only. 0x18041c
                // bounds the rows and actions before 0x17e8ec's first match.
                String action = attr(res, xml, "name");
                if (action == null || action.isEmpty() || Intent.ACTION_MAIN.equals(action)) continue;
                if (actionCount++ == 0) activityRows++;
                if (activityRows <= 512 && actionCount <= 16)
                    activityActions.putIfAbsent(action, activity);
            } else if (filter != null && depth == outer + 3) {
                if ("action".equals(tag)) {
                    String action = attr(res, xml, "name");
                    if (action != null) filter.addAction(action);
                } else if ("category".equals(tag)) {
                    String category = attr(res, xml, "name");
                    if (category != null) filter.addCategory(category);
                } else if ("data".equals(tag)) {
                    String scheme = attr(res, xml, "scheme");
                    String mime = attr(res, xml, "mimeType");
                    String hostName = attr(res, xml, "host");
                    String port = attr(res, xml, "port");
                    String path = attr(res, xml, "path");
                    String pathPrefix = attr(res, xml, "pathPrefix");
                    String pathPattern = attr(res, xml, "pathPattern");
                    if (scheme != null) filter.addDataScheme(scheme);
                    if (mime != null) try { filter.addDataType(mime); } catch (Throwable ignored) {}
                    if (hostName != null) filter.addDataAuthority(hostName, port);
                    if (path != null) filter.addDataPath(path, PatternMatcher.PATTERN_LITERAL);
                    if (pathPrefix != null) filter.addDataPath(pathPrefix, PatternMatcher.PATTERN_PREFIX);
                    if (pathPattern != null) filter.addDataPath(pathPattern, PatternMatcher.PATTERN_SIMPLE_GLOB);
                }
            }
        }
    }

    private static String attr(Resources res, XmlResourceParser xml, String name) {
        int id = xml.getAttributeResourceValue(ANDROID_NS, name, 0);
        return id == 0 ? xml.getAttributeValue(ANDROID_NS, name) : res.getString(id);
    }

    private static int matchFilter(Context host, Intent intent, IntentFilter filter) {
        try {
            String type = intent.resolveTypeIfNeeded(host.getContentResolver());
            return filter.match(intent.getAction(), type, intent.getScheme(),
                    intent.getData(), intent.getCategories(), TAG);
        } catch (RuntimeException error) {
            return -1;
        }
    }

    private static String matchFilter(Context host, Intent intent,
                                      Map<String, List<IntentFilter>> table) {
        if (table == null || table.isEmpty() || intent == null) return null;
        String best = null;
        int bestScore = Integer.MIN_VALUE;
        for (Map.Entry<String, List<IntentFilter>> entry : table.entrySet()) {
            for (IntentFilter filter : entry.getValue()) {
                int match = matchFilter(host, intent, filter);
                if (match < 0) continue;
                int score = filter.getPriority() + match;
                if (score > bestScore) { bestScore = score; best = entry.getKey(); }
            }
        }
        return best;
    }

    private static String resolveServiceClass(Context host, Intent source) {
        if (source == null) return null;
        ComponentName component = source.getComponent();
        if (component != null) {
            if (!isGuestPackage(component.getPackageName())) return null;
            ensureArchive(host);
            String name = qualify(config.pkg, component.getClassName());
            return services.containsKey(name) ? name : null;
        }
        ensureArchive(host);
        if (source.getPackage() != null && !isGuestPackage(source.getPackage())) return null;
        String found = matchFilter(host, source, serviceFilters);
        return services.containsKey(found) ? found : null;
    }

    // Snapshot only the selected process. NC1 runs before the first component
    // Intent, so it cannot consult the worker's guest Application yet.
    private static synchronized String[][] processReceivers(Context host, String process) {
        ensureArchive(host);
        return receiverRows(process);
    }

    static final String ACTIVITY = "com.sanbuff.stub.StubActivityAct";

    // Metadata can be refreshed when the verified envelope arrives. No
    // package-manager endpoint is installed or replaced at this point.
    static synchronized boolean selectArchive(Context host, String pkg, String apk) {
        ensureArchive(host, apk);
        if (archive == null || !pkg.equals(archive.packageName)) return false;
        return XrArchivePackages.selectArchive(new XrArchivePackages.Snapshot(
                archive, host.getOpPackageName(), activityActions, serviceFilters, receiverFilters), apk);
    }

    static synchronized XrArchivePackages.Snapshot packageSnapshot(Context host, PackageInfo info, String apk) {
        ensureArchive(host, apk);
        if (archive == null || !archive.packageName.equals(info.packageName))
            throw new IllegalStateException("Missing manifest for " + info.packageName);
        return new XrArchivePackages.Snapshot(info, host.getOpPackageName(),
                activityActions, serviceFilters, receiverFilters);
    }

    // NC1 precedes the component Intent. A worker owns its reservation
    // even after the library has selected another session of the same app.
    private static synchronized String[][] startupReceivers(Context host, String pkg, int panel,
                                                           String workerSession)
            throws java.io.IOException, PackageManager.NameNotFoundException {
        XrRuntime.Session session = XrRuntime.selected(host);
        if (panel == 0 && (session == null || !session.id.equals(workerSession))) {
            Log.i(TAG, "nativeExc(1) deferred worker archive after reselection");
            return null;
        }
        if (session == null || !pkg.equals(session.pkg)
                || (panel > 0 && !(ACTIVITY + panel).equals(session.root))) return null;
        File root = new File(host.getFilesDir(), "xrdroid/" + pkg);
        File apk = new File(root, ".runtime/game.apk");
        if (!apk.isFile()) return null;
        XrComponentFactory.pinGame(root.getPath(), session.imageId);
        if (!selectArchive(host, pkg, apk.getPath())) return null;
        PackageInfo resolved = host.getPackageManager().getPackageInfo(pkg, PackageManager.GET_RECEIVERS);
        if (!pkg.equals(resolved.packageName)) throw new IllegalStateException("NC1 package mismatch");
        String[][] rows = panel > 0 ? receiverRows(pkg) : null;
        Log.i(TAG, "nativeExc(1) archive lookup package=" + pkg + " panel=" + panel
                + " receivers=" + receivers.size() + " filters=" + receiverFilters.size()
                + " rows=" + (rows == null ? -1 : rows.length));
        return rows;
    }

    private static String[][] receiverRows(String process) {
        if (archive == null || archive.receivers == null) return null;
        String[][] cached = processFilters.get(process);
        if (cached != null) return cached;
        List<String[]> rows = new ArrayList<>();
        for (android.content.pm.ActivityInfo info : archive.receivers) {
            if (info == null || !info.enabled) continue;
            Component component = receivers.get(info.name);
            if (component == null || !component.process.equals(process)) continue;
            List<IntentFilter> filters = receiverFilters.get(component.name);
            if (filters == null) continue;
            java.util.LinkedHashSet<String> actions = new java.util.LinkedHashSet<>();
            for (IntentFilter filter : filters)
                for (int i = 0; i < filter.countActions(); ++i) actions.add(filter.getAction(i));
            if (actions.isEmpty()) continue;
            List<String> row = new ArrayList<>();
            row.add(component.name);
            row.add(nonNull(info.permission));
            row.addAll(actions);
            rows.add(row.toArray(new String[0]));
        }
        String[][] snapshot = rows.toArray(new String[0][]);
        processFilters.put(process, snapshot);
        return snapshot;
    }

    private static final class ReceiverDestination {
        final String stub;
        final long worker;

        ReceiverDestination(Context host, Component receiver) {
            int panel = livePanelSlot(host, receiver.process);
            worker = panel == 0 ? activeReceiverWorker(host, receiver.process) : 0;
            stub = panel != 0 ? PANEL_RECEIVER + panel : worker != 0 ? SERVICE_RECEIVER + (int) worker
                    : reserveReceiver(host, receiver);
        }
    }

    private static String reserveReceiver(Context host, Component receiver) {
        int slot = XrRuntime.receiverSlot(host.getFilesDir().getPath(),
                config.session, config.pkg, config.profile, receiver.process, receiver.name, 0,
                processReceivers(host, receiver.process));
        if (slot <= 0 || slot > SLOTS) {
            Log.e(TAG, "No receiver slot for process " + receiver.process);
            return null;
        }
        Log.i(TAG, "Receiver selected dedicated slot=" + slot);
        return STUB_RECEIVER + slot;
    }

    static String registeredServiceForWorker(String hostPackage, String worker) {
        String prefix = hostPackage + ":svcstub";
        if (worker == null || !worker.startsWith(prefix)) return null;
        for (int index = 1; index <= SLOTS; ++index) {
            if (worker.equals(prefix + index)) return STUB_SERVICE + index;
        }
        return null;
    }

    private static int selectedPanelSlot(XrRuntime.Session current) {
        if (current == null || !current.id.equals(config.session) || !current.pkg.equals(config.pkg)
                || !current.profile.equals(config.profile) || !current.root.startsWith(ACTIVITY)) return 0;
        try {
            int slot = Integer.parseInt(current.root.substring(ACTIVITY.length()));
            return slot > 0 && slot <= SLOTS ? slot : 0;
        } catch (NumberFormatException error) {
            return 0;
        }
    }

    // One live main Application must own all its declared components.
    private static int livePanelSlot(Context host, String process) {
        if (!config.pkg.equals(process)) return 0;
        return XrRuntime.panelOwnerSlot(host.getFilesDir().getPath(),
                config.session, config.pkg, config.profile);
    }

    private static String panelService(Context host, String service) {
        ServiceInfo info = services.get(service);
        if (info == null || (info.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) != 0) return null;
        int slot = livePanelSlot(host, guestProcess(service));
        return slot > 0 ? PANEL_SERVICE + slot : null;
    }

    static boolean ownsPanelRequest(Context host, Intent request, int slot, boolean service) {
        if (request == null || !config.valid() || !config.pkg.equals(config.process)
                || !config.session.equals(request.getStringExtra("TARGET_SESSION"))
                || !config.pkg.equals(request.getStringExtra("TARGET_PACKAGE"))
                || !config.apk.equals(request.getStringExtra("TARGET_APK"))
                || !config.profile.equals(request.getStringExtra("TARGET_PROFILE"))
                || !config.pkg.equals(request.getStringExtra("TARGET_GUEST_PROCESS"))) return false;
        if (service) {
            String name = PANEL_SERVICE + slot;
            return name.equals(host.getClass().getName())
                    && name.equals(panelService(host, request.getStringExtra("TARGET_SERVICE_CLASS")));
        }
        Component target = receivers.get(request.getStringExtra("TARGET_RECEIVER_CLASS"));
        return target != null && slot == livePanelSlot(host, target.process);
    }

    static boolean serviceActive(Context host, String service) {
        if (host == null || service == null || service.isEmpty()) return false;
        return XrRuntime.serviceActive(host.getFilesDir().getPath(), service);
    }

    private static Intent bindingTarget(Context host, Intent source, String service, String process,
                                        String isolation, boolean isolated) {
        if (process == null || process.isEmpty()) process = config.pkg;
        String isolationKey = isolation;
        // A non-isolated service in the caller's own virtual process runs in
        // the current worker. Reuse its slot and the isolation lease that
        // worker was prepared with instead of reserving an undeclared slot.
        if (isolationKey == null && !isolated && XrRuntime.stubProcessSlot() > 0
                && process.equals(config.process))
            isolationKey = XrStubRuntime.serviceIsolation();
        String stub = serviceStub(host, service, process, isolationKey, isolated);
        if (stub == null) return null;
        Intent target = buildStubIntent(stub, source, "TARGET_SERVICE_CLASS", service, process);
        if (isolationKey != null) target.putExtra("XR_SERVICE_ISOLATION", isolationKey);
        target.setIdentifier(service + ":" + java.util.UUID.randomUUID());
        return target;
    }

    private static String serviceStub(Context host, String service) {
        ServiceInfo info = services.get(service);
        return info == null ? null : serviceStub(host, service, guestProcess(service), null,
                (info.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) != 0);
    }

    private static String serviceStub(Context host, String service, String process, String isolation,
                                      boolean isolated) {
        int panel = isolation == null && !isolated ? livePanelSlot(host, process) : 0;
        if (panel > 0) return PANEL_SERVICE + panel;
        int index = XrRuntime.reserveServiceSlot(host.getFilesDir().getPath(),
                config.session, config.pkg, config.profile, process, service, SLOTS, true,
                isolation == null ? processReceivers(host, process) : null, isolation);
        if (index <= 0) {
            Log.e(TAG, "No available service process for " + service);
            return null;
        }
        return STUB_SERVICE + index;
    }

    private static String guestProcess(String service) {
        ServiceInfo info = services.get(service);
        if (info != null && info.processName != null && !info.processName.isEmpty())
            return info.processName;
        return config.pkg;
    }

    private static Intent buildStubIntent(String stubClass, Intent source, String action,
                                          String targetClass, String processName) {
        Intent routed = new Intent();
        routed.setComponent(new ComponentName(config.hostPkg, stubClass));
        if (source != null) {
            routed.setAction(source.getAction());
            routed.setDataAndType(source.getData(), source.getType());
            if (source.getCategories() != null)
                for (String category : source.getCategories()) routed.addCategory(category);
            // FLAG_RECEIVER_FOREGROUND shares its bit with FLAG_ACTIVITY_NEW_TASK.
            routed.addFlags("TARGET_RECEIVER_CLASS".equals(action) ? source.getFlags()
                    : source.getFlags() & ~Intent.FLAG_ACTIVITY_NEW_TASK);
        }
        routed.putExtra("TARGET_PACKAGE", config.pkg);
        routed.putExtra("TARGET_APK", config.apk);
        routed.putExtra("TARGET_APP_CLASS", config.appClass);
        routed.putExtra("TARGET_NATIVE_DIR", config.libDir);
        routed.putExtra("TARGET_PROFILE", config.profile);
        routed.putExtra("TARGET_SESSION", config.session);
        if (config.imageId != null) routed.putExtra("TARGET_IMAGE_ID", config.imageId);
        routed.putExtra(action, targetClass);
        boolean toPanel = stubClass.startsWith(PANEL_SERVICE) || stubClass.startsWith(PANEL_RECEIVER);
        if ((toPanel && !XrStubRuntime.inPanelProcess())
                || stubClass.startsWith(STUB_SERVICE) || stubClass.startsWith(STUB_RECEIVER)
                || stubClass.startsWith(SERVICE_RECEIVER))
            XrProcessProviders.attachDeliver(routed, config.session, toPanel);
        if (processName != null && !processName.isEmpty())
            routed.putExtra("TARGET_GUEST_PROCESS", processName);
        if (source != null) routed.putExtra("VDSK_ORIG_INTENT", source);
        return routed;
    }

    static ComponentName startService(Context host, Intent source, boolean foreground) {
        String service = resolveServiceClass(host, source);
        if (service == null) return null;
        String processName = guestProcess(service);
        String stub = serviceStub(host, service);
        if (stub == null) return null;
        Intent routed = buildStubIntent(stub, source, "TARGET_SERVICE_CLASS", service, processName);
        try {
            ComponentName accepted = foreground && android.os.Build.VERSION.SDK_INT >= 26
                    ? host.startForegroundService(routed) : host.startService(routed);
            if (accepted == null) {
                Log.w(TAG, "Stub startService returned null for " + service);
                return null;
            }
            Log.i(TAG, "Stub startService " + service + " -> " + stub + " process=" + processName);
        } catch (RuntimeException error) {
            Log.w(TAG, "Stub startService failed for " + service, error);
            return null;
        }
        ComponentName original = source.getComponent();
        return original != null ? original : new ComponentName(config.pkg, service);
    }

    static boolean stopService(Context host, Intent source) {
        String service = resolveServiceClass(host, source);
        if (service == null) return false;
        String stub = panelService(host, service);
        if (stub == null) {
            // 0x1981c8 no longer carries a stop envelope; the running worker
            // consumes the pool stop notification on its monitor thread.
            int slot = XrRuntime.requestServiceStop(host.getFilesDir().getPath(),
                    config.session, config.pkg, config.profile, guestProcess(service), service, SLOTS);
            if (slot == -1) return true;
            if (slot == 0) {
                Log.i(TAG, "Stub stopService " + service + " not running");
                return false;
            }
            // A slot with one guest service maps its started state directly
            // onto the numbered Android stub; shared slots use the pool stop.
            try {
                boolean stopped = host.stopService(new Intent().setClassName(
                        config.hostPkg, STUB_SERVICE + slot));
                Log.i(TAG, "Stub stopService " + service + " slot=" + slot
                        + " stopped=" + stopped);
                return stopped;
            } catch (RuntimeException error) {
                Log.w(TAG, "Stub stopService failed for " + service, error);
                return false;
            }
        }
        Intent routed = buildStubIntent(stub, source, "TARGET_SERVICE_CLASS", service, guestProcess(service));
        try {
            // Panel services live in the host process; stop via the same
            // stub start path only for that in-process registration.
            boolean stopped = host.startService(routed) != null;
            Log.i(TAG, "Stub stopService " + service + " stopped=" + stopped);
            return stopped;
        } catch (RuntimeException error) {
            Log.w(TAG, "Stub stopService failed for " + service, error);
            return false;
        }
    }

    // Deferred binds and ordered broadcasts outlive the sending call.
    // Parcel once before dispatch so later hops cannot see caller mutations.
    // Keep guest Parcelables opaque until the recipient supplies its loader.
    static Intent snapshotIntent(Intent source) {
        android.os.Parcel parcel = android.os.Parcel.obtain();
        try {
            source.writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            return Intent.CREATOR.createFromParcel(parcel);
        } finally {
            parcel.recycle();
        }
    }

    // Host-side lifecycle fixture only. Guest binds enter the IAM transaction endpoint.
    static boolean bindService(Context host, Intent source, android.content.ServiceConnection connection,
                               int flags, java.util.concurrent.Executor executor) {
        String service = resolveServiceClass(host, source);
        ServiceInfo info = services.get(service);
        if (info == null) return false;
        Intent routed = bindingTarget(host, snapshotIntent(source), service, info.processName, null,
                (info.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) != 0);
        if (routed == null) return false;
        XrServiceConnection registration = new XrServiceConnection(host, connection, config.pkg, service);
        boolean accepted = false;
        try {
            accepted = executor == null ? host.bindService(routed, registration, flags)
                    : host.bindService(routed, flags, executor, registration);
            return accepted;
        } finally {
            registration.complete(accepted);
        }
    }

    // A live service lease is insufficient on systems that defer a cached
    // process's entire broadcast queue. Choose one destination before send.
    private static long activeReceiverWorker(Context host, String process) {
        long worker = XrRuntime.receiverWorker(host.getFilesDir().getPath(),
                config.session, config.pkg, config.profile, process, null, null);
        if (worker == 0) return 0;
        try {
            ActivityManager manager = host.getSystemService(ActivityManager.class);
            List<ActivityManager.RunningAppProcessInfo> running =
                    manager == null ? null : manager.getRunningAppProcesses();
            if (running == null) return 0;
            String name = config.hostPkg + ":svcstub" + (int) worker;
            for (ActivityManager.RunningAppProcessInfo info : running) {
                if (info.pid != (int) (worker >>> 32) || info.uid != android.os.Process.myUid()
                        || !name.equals(info.processName)) continue;
                // Unbinding the last client can demote a started service
                // to IMPORTANCE_SERVICE without retiring its Application.
                if (info.importance <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE)
                    return worker;
                Log.i(TAG, "Receiver using dedicated slot for worker importance=" + info.importance);
                break;
            }
        } catch (RuntimeException error) {
            Log.w(TAG, "Cannot check receiver worker state");
        }
        return 0;
    }

    static synchronized boolean resolveReceiver(Context host, android.content.pm.ActivityInfo info,
            android.content.pm.ApplicationInfo app) {
        ensureArchive(host);
        Component component = receivers.get(info.name);
        if (component == null || !component.process.equals(app.processName)
                || !config.pkg.equals(app.packageName) || archive == null) return false;
        // The reference looks up optional fields in PackageInfo.activities.
        if (archive.activities != null) {
            for (android.content.pm.ActivityInfo activity : archive.activities) {
                if (!info.name.equals(activity.name)) continue;
                if (activity.theme != 0) info.theme = activity.theme;
                info.targetActivity = activity.targetActivity;
                info.screenOrientation = activity.screenOrientation;
                info.configChanges = activity.configChanges;
                break;
            }
        }
        return true;
    }

    // The host registration can outlive the original component. Recheck the
    // selected session. Use the lease rather than a changing importance
    // score so two registered processes agree on who delivers the event.
    static Intent processBroadcast(Context host, Intent source, String name, int slot, boolean service,
                                   boolean activity) {
        ensureArchive(host);
        Component receiver = receivers.get(name);
        List<IntentFilter> filters = receiverFilters.get(name);
        if (receiver == null || !receiver.process.equals(config.process) || filters == null
                || source.getComponent() != null || source.getAction() == null) return null;
        boolean matches = false;
        for (IntentFilter filter : filters)
            if (matchFilter(host, source, filter) >= 0) { matches = true; break; }
        if (!matches) return null;
        int panelSlot;
        try {
            XrRuntime.Session selected = XrRuntime.selected(host);
            if (selected == null || !selected.id.equals(config.session)
                    || !selected.pkg.equals(config.pkg) || !selected.profile.equals(config.profile))
                return null;
            panelSlot = selectedPanelSlot(selected);
        } catch (java.io.IOException unavailable) {
            return null;
        }
        String root = host.getFilesDir().getPath();
        int panel = panelSlot > 0 && receiver.process.equals(config.pkg)
                ? XrRuntime.panelOwnerPid(root, config.session, config.pkg, config.profile,
                        panelSlot, name, source.getAction()) : 0;
        if (activity != (panel != 0) || (activity && panel != android.os.Process.myPid())) return null;
        long worker = activity ? 0 : XrRuntime.receiverWorker(root,
                config.session, config.pkg, config.profile, receiver.process, name, source.getAction());
        if (service != (worker != 0) || (service && (int) worker != slot)) return null;
        Intent original = new Intent(source);
        if (config.hostPkg.equals(original.getPackage())) original.setPackage(config.pkg);
        String prefix = activity ? ACTIVITY : service ? SERVICE_RECEIVER : STUB_RECEIVER;
        Intent routed = buildStubIntent(prefix + slot,
                original, "TARGET_RECEIVER_CLASS", name, receiver.process);
        if (service) routed.putExtra("XR_RECEIVER_WORKER", worker);
        return routed;
    }

    // Android's final result dispatcher carries code, data and extras but
    // drops the abort bit. Only intermediate private hops get
    // a nonce. Keep guest Parcelable extras opaque across the relay.
    static final String ABORT_KEY = "XR_ORDERED_ABORT";
    static boolean restoreAbort(Intent sent, android.content.BroadcastReceiver relay) {
        if (sent.getComponent() == null) return false;
        return restoreAbort(sent.getStringExtra(ABORT_KEY), relay);
    }

    static boolean restoreAbort(String key, android.content.BroadcastReceiver relay) {
        String data = relay.getResultData();
        if (key == null || data == null || !data.startsWith(key)) return false;
        // The bare nonce represents null. A separator preserves empty strings.
        if (data.length() == key.length()) relay.setResultData(null);
        else if (data.charAt(key.length()) == ':') relay.setResultData(data.substring(key.length() + 1));
        else return false;
        return true;
    }

    // Keep one system ordered result for adjacent manifest receivers in
    // the same worker. A new system send would lose the abort bit.
    static List<Intent> broadcastTargets(Context host, Intent source, boolean ordered) {
        if (source == null || !config.valid()
                || (source.getFlags() & Intent.FLAG_RECEIVER_REGISTERED_ONLY) != 0)
            return java.util.Collections.emptyList();
        ensureArchive(host);
        List<Component> matched = new ArrayList<>();
        ComponentName component = source.getComponent();
        if (component != null) {
            if (!isGuestPackage(component.getPackageName())) return java.util.Collections.emptyList();
            String name = qualify(config.pkg, component.getClassName());
            Component receiver = receivers.get(name);
            if (receiver != null) matched.add(receiver);
        } else if (source.getPackage() != null && !isGuestPackage(source.getPackage())) {
            return java.util.Collections.emptyList();
        } else if (!receiverFilters.isEmpty()) {
            // A component can have multiple matching filters. Use its
            // highest matching priority once and keep manifest order on ties.
            Map<Component, Integer> priorities = new LinkedHashMap<>();
            for (Map.Entry<String, List<IntentFilter>> entry : receiverFilters.entrySet()) {
                Component receiver = receivers.get(entry.getKey());
                if (receiver == null) continue;
                for (IntentFilter filter : entry.getValue()) {
                    if (matchFilter(host, source, filter) >= 0)
                        priorities.merge(receiver, filter.getPriority(), Math::max);
                }
            }
            matched.addAll(priorities.keySet());
            matched.sort((a, b) -> Integer.compare(priorities.get(b), priorities.get(a)));
        }
        // Ordered callers already captured the payload used for final delivery.
        Intent payload = ordered ? source : new Intent(source);
        List<Intent> targets = new ArrayList<>();
        List<String> tail = new ArrayList<>();
        Intent head = null;
        // A process can change importance between two matching components.
        // Resolve once per process for this send, including failed reservations.
        Map<String, ReceiverDestination> destinations = new LinkedHashMap<>();
        ReceiverDestination previous = null;
        for (Component receiver : matched) {
            ReceiverDestination destination = destinations.computeIfAbsent(receiver.process,
                    ignored -> new ReceiverDestination(host, receiver));
            if (destination.stub == null) continue;
            if (ordered && destination == previous) {
                tail.add(receiver.name);
                continue;
            }
            if (!tail.isEmpty()) {
                head.putExtra("XR_ORDERED_RECEIVERS", tail.toArray(new String[0]));
                tail.clear();
            }
            Intent routed = buildStubIntent(destination.stub, payload, "TARGET_RECEIVER_CLASS",
                    receiver.name, receiver.process);
            // Preserve the manifest route for other processes, result chains
            // and URI/type routing that needs the original resolution data.
            PanelMailbox mailbox = panelMailbox;
            if (!ordered && mailbox != null && mailbox.panel.equals(routed.getComponent())
                    && source.getData() == null && source.getType() == null && source.getClipData() == null) {
                routed = new Intent(mailbox.action).setPackage(config.hostPkg).replaceExtras(routed)
                        .setFlags(routed.getFlags() | Intent.FLAG_RECEIVER_REGISTERED_ONLY);
            }
            if (destination.worker != 0) {
                routed.putExtra("XR_RECEIVER_WORKER", destination.worker);
                Log.i(TAG, "Receiver selected service worker slot=" + (int) destination.worker);
            }
            targets.add(routed);
            head = routed;
            previous = destination;
        }
        if (!tail.isEmpty()) head.putExtra("XR_ORDERED_RECEIVERS", tail.toArray(new String[0]));
        if (ordered && (source.getFlags() & Intent.FLAG_RECEIVER_NO_ABORT) == 0) {
            for (int i = 0; i + 1 < targets.size(); ++i)
                targets.get(i).putExtra(ABORT_KEY, java.util.UUID.randomUUID().toString());
        }
        return targets;
    }
}
