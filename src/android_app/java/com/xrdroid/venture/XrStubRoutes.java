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
import android.net.Uri;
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
    private static final String STUB_SERVICE = "com.sanbuff.stub.StubServiceSvc";
    private static final String STUB_RECEIVER = "com.sanbuff.stub.StubReceiverRcv";
    private static final int SLOTS = 10;

    static final class Config {
        String pkg = "";
        String apk = "";
        String appClass = "";
        String libDir = "";
        String profile = "";
        String hostPkg = "";
        boolean valid() { return pkg != null && !pkg.isEmpty() && apk != null && !apk.isEmpty(); }
    }

    static final class Component {
        final String name, process;
        Component(String name, String process) { this.name = name; this.process = process; }
    }

    private static final Config config = new Config();
    private static PackageInfo archive;
    private static String archivePath;
    private static Map<String, ServiceInfo> services;
    private static Map<String, List<IntentFilter>> serviceFilters;
    private static Map<String, Component> receivers;
    private static Map<String, List<IntentFilter>> receiverFilters;

    private XrStubRoutes() {}

    static void setConfig(String pkg, String apk, String appClass, String libDir,
                          String profile, String hostPkg) {
        config.pkg = pkg == null ? "" : pkg;
        config.apk = apk == null ? "" : apk;
        config.appClass = appClass == null ? "" : appClass;
        config.libDir = libDir == null ? "" : libDir;
        config.profile = profile == null ? "" : profile;
        config.hostPkg = hostPkg == null ? "" : hostPkg;
    }

    static Config config() { return config; }

    static boolean isGuestTarget(Intent intent) {
        if (intent == null || !config.valid()) return false;
        ComponentName component = intent.getComponent();
        if (component != null) return isGuestPackage(component.getPackageName());
        return isGuestPackage(intent.getPackage());
    }

    private static boolean isGuestPackage(String pkg) {
        return pkg != null && !pkg.isEmpty() && pkg.equals(config.pkg);
    }

    private static synchronized void ensureArchive(Context host) {
        if (archive != null && config.apk.equals(archivePath)) return;
        if (!config.valid() || host == null) return;
        try {
            archive = host.getPackageManager().getPackageArchiveInfo(config.apk,
                    PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
                            | PackageManager.GET_ACTIVITIES | PackageManager.GET_PROVIDERS
                            | PackageManager.GET_META_DATA | PackageManager.MATCH_DISABLED_COMPONENTS);
        } catch (RuntimeException error) {
            Log.w(TAG, "Cannot parse target archive", error);
        }
        archivePath = config.apk;
        services = new LinkedHashMap<>();
        receivers = new LinkedHashMap<>();
        serviceFilters = new LinkedHashMap<>();
        receiverFilters = new LinkedHashMap<>();
        if (archive != null) {
            if (archive.services != null) for (ServiceInfo info : archive.services) {
                if (info == null || info.name == null) continue;
                services.put(info.name, info);
            }
            if (archive.receivers != null) for (android.content.pm.ActivityInfo info : archive.receivers) {
                if (info == null || info.name == null) continue;
                receivers.put(info.name, new Component(info.name, info.processName));
            }
            parseFilters(host);
        }
    }

    static Resources loadResources(Context host, String apk, PackageInfo pkg) {
        ParcelFileDescriptor fd = null;
        try {
            fd = ParcelFileDescriptor.open(new File(apk), ParcelFileDescriptor.MODE_READ_ONLY);
            android.content.res.loader.ResourcesLoader loader =
                    new android.content.res.loader.ResourcesLoader();
            loader.addProvider(android.content.res.loader.ResourcesProvider.loadFromApk(fd));
            host.getResources().addLoaders(loader);
            android.content.pm.ApplicationInfo info = new android.content.pm.ApplicationInfo(pkg.applicationInfo);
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
            if ("manifest".equals(tag) && outer == 0) { outer = depth; continue; }
            if (depth == outer + 1) {
                if ("receiver".equals(tag)) index = receiverFilters;
                else if ("service".equals(tag)) index = serviceFilters;
                else { component = null; index = null; continue; }
                String name = attr(res, xml, "name");
                if (name == null) { component = null; continue; }
                if (name.startsWith(".")) name = pkg + name;
                else if (!name.contains(".")) name = pkg + "." + name;
                component = name;
            } else if (component != null && depth == outer + 2 && "intent-filter".equals(tag)) {
                filter = new IntentFilter();
                filter.setPriority(xml.getAttributeIntValue(
                        "http://schemas.android.com/apk/res/android", "priority", 0));
            } else if (filter != null && depth == outer + 3) {
                String and = "http://schemas.android.com/apk/res/android";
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
        String ns = "http://schemas.android.com/apk/res/android";
        int id = xml.getAttributeResourceValue(ns, name, 0);
        return id == 0 ? xml.getAttributeValue(ns, name) : res.getString(id);
    }

    private static String matchFilter(Context host, Intent intent,
                                      Map<String, List<IntentFilter>> table) {
        if (table == null || table.isEmpty() || intent == null) return null;
        String type = intent.resolveTypeIfNeeded(host.getContentResolver());
        String best = null;
        int bestScore = Integer.MIN_VALUE;
        for (Map.Entry<String, List<IntentFilter>> entry : table.entrySet()) {
            for (IntentFilter filter : entry.getValue()) {
                int match;
                try {
                    match = filter.match(intent.getAction(), type, intent.getScheme(),
                            intent.getData(), intent.getCategories(), TAG);
                } catch (RuntimeException error) { continue; }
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
            String name = component.getClassName();
            if (name.startsWith(".")) name = config.pkg + name;
            return name;
        }
        ensureArchive(host);
        if (source.getPackage() != null && !isGuestPackage(source.getPackage())) return null;
        String found = matchFilter(host, source, serviceFilters);
        if (found == null && source.getPackage() == null && services != null && services.size() == 1)
            found = services.keySet().iterator().next();
        return found;
    }

    private static int slotOf(String kind, String cls) {
        int h = (kind + ":" + cls).hashCode();
        return 1 + Math.floorMod(h, SLOTS);
    }

    static Intent buildStubIntent(String stubClass, Intent source, String action,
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
        routed.putExtra(action, targetClass);
        if (processName != null && !processName.isEmpty())
            routed.putExtra("TARGET_GUEST_PROCESS", processName);
        if (source != null) routed.putExtra("VDSK_ORIG_INTENT", source);
        return routed;
    }

    static ComponentName startService(Context host, Intent source, boolean foreground) {
        String service = resolveServiceClass(host, source);
        if (service == null) return null;
        String processName = config.pkg;
        if (services != null) {
            ServiceInfo info = services.get(service);
            if (info != null && info.processName != null && !info.processName.isEmpty())
                processName = info.processName;
        }
        String stub = STUB_SERVICE + slotOf("svc", service);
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
        if (original != null) return original;
        return new ComponentName(config.pkg, service);
    }

    static boolean stopService(Context host, Intent source) {
        String service = resolveServiceClass(host, source);
        if (service == null) return false;
        String stub = STUB_SERVICE + slotOf("svc", service);
        Intent routed = buildStubIntent(stub, source, "TARGET_SERVICE_CLASS", service, config.pkg);
        try {
            boolean stopped = host.stopService(routed);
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
            connection, android.content.Context.BindServiceFlags flags) {
        return doBind(host, source, connection, 0, null, flags);
    }

    private static boolean doBind(Context host, Intent source, android.content.ServiceConnection
            connection, int flags, java.util.concurrent.Executor executor,
            android.content.Context.BindServiceFlags bindFlags) {
        String service = resolveServiceClass(host, source);
        if (service == null) return false;
        String processName = config.pkg;
        if (services != null) {
            ServiceInfo info = services.get(service);
            if (info != null && info.processName != null && !info.processName.isEmpty())
                processName = info.processName;
        }
        String stub = STUB_SERVICE + slotOf("svc", service);
        Intent routed = buildStubIntent(stub, source, "TARGET_SERVICE_CLASS", service, processName);
        try {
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
            String name = component.getClassName();
            if (name.startsWith(".")) name = config.pkg + name;
            Component receiver = receivers == null ? null : receivers.get(name);
            matched.add(receiver != null ? receiver : new Component(name, config.pkg));
        } else if (source.getPackage() != null && !isGuestPackage(source.getPackage())) {
            return 0;
        } else if (receiverFilters != null) {
            String type = source.resolveTypeIfNeeded(host.getContentResolver());
            for (Map.Entry<String, List<IntentFilter>> entry : receiverFilters.entrySet()) {
                boolean hit = false;
                for (IntentFilter filter : entry.getValue()) {
                    int match;
                    try {
                        match = filter.match(source.getAction(), type, source.getScheme(),
                                source.getData(), source.getCategories(), TAG);
                    } catch (RuntimeException error) { match = -1; }
                    if (match >= 0) { hit = true; break; }
                }
                if (hit) {
                    Component receiver = receivers.get(entry.getKey());
                    if (receiver != null) matched.add(receiver);
                }
            }
        } else if (source.getPackage() != null && isGuestPackage(source.getPackage())) {
            // No filter information available: route the broadcast to a generic
            // stub receiver; the stub records it like the original stub does.
            matched.add(new Component("", config.pkg));
        }
        int count = 0;
        for (Component receiver : matched) {
            String stub = STUB_RECEIVER + slotOf("rcv", receiver.name);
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
