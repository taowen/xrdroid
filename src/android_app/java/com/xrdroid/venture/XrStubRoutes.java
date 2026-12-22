// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.os.ParcelFileDescriptor;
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
    private static final String STUB_RECEIVER = "com.sanbuff.stub.StubReceiverRcv";
    private static final int SLOTS = 10;

    private static final class Config {
        String pkg = "";
        String apk = "";
        String appClass = "";
        String libDir = "";
        String profile = "";
        String hostPkg = "";
        String process;
        String session;
        boolean valid() { return !pkg.isEmpty() && !apk.isEmpty(); }
    }

    private static final class Component {
        final String name, process;
        Component(String name, String process) { this.name = name; this.process = process; }
    }

    private static final Config config = new Config();
    private static PackageInfo archive;
    private static String archivePath;
    private static final Map<String, Integer> receiverSlots = new LinkedHashMap<>();

    static String sessionId() { return config.session; }
    static String processName() { return config.process; }
    static String hostPackage() { return config.hostPkg; }
    private static Map<String, ServiceInfo> services = new LinkedHashMap<>();
    private static Map<String, List<IntentFilter>> serviceFilters = new LinkedHashMap<>();
    private static Map<String, Component> receivers = new LinkedHashMap<>();
    private static Map<String, List<IntentFilter>> receiverFilters = new LinkedHashMap<>();

    private XrStubRoutes() {}

    static void setConfig(String pkg, String apk, String appClass, String libDir,
                          String profile, String hostPkg, String process, String session) {
        config.pkg = nonNull(pkg);
        config.apk = nonNull(apk);
        config.appClass = nonNull(appClass);
        config.libDir = nonNull(libDir);
        config.profile = nonNull(profile);
        config.hostPkg = nonNull(hostPkg);
        config.process = process;
        config.session = session;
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

    private static synchronized void ensureArchive(Context host) {
        if (archive != null && config.apk.equals(archivePath)) return;
        receiverSlots.clear();
        archivePath = config.apk;
        archive = null;
        services = new LinkedHashMap<>();
        receivers = new LinkedHashMap<>();
        serviceFilters = new LinkedHashMap<>();
        receiverFilters = new LinkedHashMap<>();
        if (!config.valid() || host == null) return;
        try {
            archive = host.getPackageManager().getPackageArchiveInfo(config.apk,
                    PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
                            | PackageManager.GET_ACTIVITIES | PackageManager.GET_PROVIDERS
                            | PackageManager.GET_META_DATA | PackageManager.MATCH_DISABLED_COMPONENTS);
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
            receivers.put(info.name, new Component(info.name, info.processName));
        }
        for (Component receiver : receivers.values())
            receiverSlots.putIfAbsent(receiver.process, receiverSlots.size() + 1);
        parseFilters(host);
    }

    static Resources loadResources(Context host, String apk, PackageInfo pkg) {
        ParcelFileDescriptor fd = null;
        try {
            fd = ParcelFileDescriptor.open(new File(apk), ParcelFileDescriptor.MODE_READ_ONLY);
            android.content.res.loader.ResourcesLoader loader =
                    new android.content.res.loader.ResourcesLoader();
            loader.addProvider(android.content.res.loader.ResourcesProvider.loadFromApk(fd));
            host.getResources().addLoaders(loader);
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
        } finally {
            if (fd != null) try { fd.close(); } catch (Throwable ignored) {}
        }
    }

    // Reads the target manifest intent-filters through the archive resources,
    // mirroring com.sanbuff.stub resolution for implicit service/broadcast intents.
    private static void parseFilters(Context host) {
        Resources resources = loadResources(host, config.apk, archive);
        if (resources == null) return;
        try (XmlResourceParser xml = resources.getAssets().openXmlResourceParser("AndroidManifest.xml")) {
            parseManifest(resources, xml);
        } catch (Throwable error) {
            Log.w(TAG, "Target manifest filter parse failed: " + error);
        }
    }

    private static void parseManifest(Resources res, XmlResourceParser xml) throws Exception {
        String pkg = archive.packageName;
        Map<String, List<IntentFilter>> index = null;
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
                if (filter != null && depth == outer + 2) {
                    if (filter.countActions() > 0 && component != null && index != null)
                        index.computeIfAbsent(component, k -> new ArrayList<>()).add(filter);
                    filter = null;
                } else if (depth == outer + 1) {
                    component = null;
                    index = null;
                }
                continue;
            }
            if (event != XmlResourceParser.START_TAG) continue;
            if ("application".equals(tag) && depth == 2) { outer = depth; continue; }
            if (outer == 0) continue;
            if (depth == outer + 1) {
                if ("receiver".equals(tag)) index = receiverFilters;
                else if ("service".equals(tag)) index = serviceFilters;
                else { component = null; index = null; continue; }
                String name = attr(res, xml, "name");
                component = name == null ? null : qualify(pkg, name);
            } else if (component != null && depth == outer + 2 && "intent-filter".equals(tag)) {
                filter = new IntentFilter();
                filter.setPriority(xml.getAttributeIntValue(ANDROID_NS, "priority", 0));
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

    private static String stubFor(String prefix, Map<String, Integer> slots, String process) {
        Integer slot = slots.get(process);
        if (slot == null || slot > SLOTS) {
            Log.e(TAG, "No " + prefix + " slot for process " + process);
            return null;
        }
        return prefix + slot;
    }

    private static String serviceStub(Context host, String process, boolean reserve) {
        int index = XrRuntime.serviceSlot(host.getNoBackupFilesDir().getPath(),
                config.session, process, SLOTS, reserve);
        if (index <= 0) {
            if (reserve) Log.e(TAG, "No available service process for " + process);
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
            routed.addFlags(source.getFlags() & ~Intent.FLAG_ACTIVITY_NEW_TASK);
        }
        routed.putExtra("TARGET_PACKAGE", config.pkg);
        routed.putExtra("TARGET_APK", config.apk);
        routed.putExtra("TARGET_APP_CLASS", config.appClass);
        routed.putExtra("TARGET_NATIVE_DIR", config.libDir);
        routed.putExtra("TARGET_PROFILE", config.profile);
        routed.putExtra("TARGET_SESSION", config.session);
        routed.putExtra(action, targetClass);
        if (stubClass.startsWith(STUB_SERVICE))
            XrProcessProviders.attach(routed, config.session);
        if (processName != null && !processName.isEmpty())
            routed.putExtra("TARGET_GUEST_PROCESS", processName);
        if (source != null) routed.putExtra("VDSK_ORIG_INTENT", source);
        return routed;
    }

    static ComponentName startService(Context host, Intent source, boolean foreground) {
        String service = resolveServiceClass(host, source);
        if (service == null) return null;
        String processName = guestProcess(service);
        String stub = serviceStub(host, guestProcess(service), true);
        if (stub == null) return null;
        Intent routed = buildStubIntent(stub, source, "TARGET_SERVICE_CLASS", service, processName);
        try {
            if (foreground && android.os.Build.VERSION.SDK_INT >= 26)
                host.startForegroundService(routed);
            else
                host.startService(routed);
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
        String stub = serviceStub(host, guestProcess(service), false);
        if (stub == null) return false;
        Intent routed = buildStubIntent(stub, source, "TARGET_SERVICE_CLASS", service, guestProcess(service));
        try {
            // Stopping the Android stub would also stop every sibling.
            routed.putExtra("XRDROID_STOP_SERVICE", true);
            boolean stopped = host.startService(routed) != null;
            Log.i(TAG, "Stub stopService " + service + " stopped=" + stopped);
            return stopped;
        } catch (RuntimeException error) {
            Log.w(TAG, "Stub stopService failed for " + service, error);
            return false;
        }
    }

    static boolean bindService(Context host, Intent source, android.content.ServiceConnection
            connection, int flags, java.util.concurrent.Executor executor) {
        return doBind(host, source, connection, flags, executor, null);
    }

    static boolean bindService(Context host, Intent source, android.content.ServiceConnection
            connection, Context.BindServiceFlags flags) {
        return doBind(host, source, connection, 0, null, flags);
    }

    static boolean bindService(Context host, Intent source, android.content.ServiceConnection
            connection, Context.BindServiceFlags flags, java.util.concurrent.Executor executor) {
        return doBind(host, source, connection, 0, executor, flags);
    }

    private static boolean doBind(Context host, Intent source, android.content.ServiceConnection
            connection, int flags, java.util.concurrent.Executor executor,
            Context.BindServiceFlags bindFlags) {
        String service = resolveServiceClass(host, source);
        if (service == null) return false;
        String stub = serviceStub(host, guestProcess(service), true);
        if (stub == null) return false;
        Intent routed = buildStubIntent(stub, source, "TARGET_SERVICE_CLASS",
                service, guestProcess(service));
        // Android caches onBind results by Intent.filterEquals, ignoring extras.
        // A sibling can keep the stub alive after this target is destroyed.
        // Do not let Android return the previous instance's cached Binder.
        routed.setIdentifier(service + ":" + java.util.UUID.randomUUID());
        try {
            if (bindFlags != null && executor != null)
                return host.bindService(routed, bindFlags, executor, connection);
            if (bindFlags != null)
                return host.bindService(routed, connection, bindFlags);
            if (executor != null)
                return host.bindService(routed, flags, executor, connection);
            return host.bindService(routed, connection, flags);
        } catch (RuntimeException error) {
            Log.w(TAG, "Stub bindService failed for " + service, error);
            return false;
        }
    }

    static int broadcast(Context host, Intent source) {
        if (source == null || !config.valid()) return 0;
        ensureArchive(host);
        List<Component> matched = new ArrayList<>();
        ComponentName component = source.getComponent();
        if (component != null) {
            if (!isGuestPackage(component.getPackageName())) return 0;
            String name = qualify(config.pkg, component.getClassName());
            Component receiver = receivers.get(name);
            if (receiver != null) matched.add(receiver);
        } else if (source.getPackage() != null && !isGuestPackage(source.getPackage())) {
            return 0;
        } else if (!receiverFilters.isEmpty()) {
            for (Map.Entry<String, List<IntentFilter>> entry : receiverFilters.entrySet()) {
                for (IntentFilter filter : entry.getValue()) {
                    if (matchFilter(host, source, filter) >= 0) {
                        Component receiver = receivers.get(entry.getKey());
                        if (receiver != null) matched.add(receiver);
                        break;
                    }
                }
            }
        }
        int count = 0;
        for (Component receiver : matched) {
            String stub = stubFor(STUB_RECEIVER, receiverSlots, receiver.process);
            if (stub == null) continue;
            Intent routed = buildStubIntent(stub, source, "TARGET_RECEIVER_CLASS",
                    receiver.name, receiver.process);
            try {
                host.sendBroadcast(routed);
                count++;
            } catch (RuntimeException error) {
                Log.w(TAG, "Stub broadcast failed for " + receiver.name, error);
            }
        }
        if (count > 0)
            Log.i(TAG, "Stub broadcast action=" + source.getAction() + " receivers=" + count);
        return count;
    }
}
