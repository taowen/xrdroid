// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.AppComponentFactory;
import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ResolveInfo;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.os.Build;
import android.os.PatternMatcher;
import android.util.Log;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import org.xmlpull.v1.XmlPullParserException;

/** Manifest filters shared by package queries and component dispatch. */
final class XrIntentFilters {
    private static final String ANDROID = "http://schemas.android.com/apk/res/android";
    // Match quality orders the list but cannot break a resolver tie by itself.
    private static final Comparator<ResolveInfo> PREFERENCE =
            Comparator.comparingInt((ResolveInfo r) -> r.priority)
                    .thenComparingInt(r -> r.preferredOrder)
                    .thenComparing(r -> r.isDefault);
    static final Comparator<ResolveInfo> ORDER = PREFERENCE.thenComparingInt(r -> r.match).reversed();

    static ResolveInfo resolve(List<ResolveInfo> ordered) {
        if (ordered.isEmpty()) return null;
        ResolveInfo best = ordered.get(0);
        return ordered.size() == 1 || PREFERENCE.compare(best, ordered.get(1)) > 0 ? best : null;
    }

    private final Map<String, ActivityInfo> declarations = new LinkedHashMap<>();
    private volatile Map<String, ArrayList<IntentFilter>> filters = new LinkedHashMap<>();

    XrIntentFilters(ActivityInfo[] entries) {
        if (entries != null) for (ActivityInfo info : entries)
            if (info.enabled) declarations.put(info.name, info);
    }

    static void read(XrGuestContext context) {
        // The installed host and the import each contain AndroidManifest.xml.
        // Use only the archived resource table, not the merged app assets.
        ApplicationInfo info = new ApplicationInfo(context.archive.applicationInfo);
        info.sourceDir = info.publicSourceDir = context.getPackageCodePath();
        try {
            Resources resources = context.getBaseContext().getPackageManager().getResourcesForApplication(info);
            try (XmlResourceParser xml = resources.getAssets().openXmlResourceParser("AndroidManifest.xml")) {
                parse(resources, xml, info.packageName, context);
            }
        } catch (PackageManager.NameNotFoundException | IOException | XmlPullParserException e) {
            throw new IllegalStateException("Cannot read private component declarations", e);
        }
    }

    ActivityInfo declared(String name) { return declarations.get(name); }

    // PackageManager queries describe manifest components only. An explicit
    // component ignores filters, and multiple matching filters yield one result.
    ArrayList<ResolveInfo> query(Intent intent, String mime, long flags) {
        ArrayList<ResolveInfo> results = new ArrayList<>();
        if ((flags & PackageManager.MATCH_SYSTEM_ONLY) != 0) return results;
        if (intent.getComponent() != null) {
            ActivityInfo info = declared(intent.getComponent().getClassName());
            if (info != null) {
                ResolveInfo result = new ResolveInfo();
                result.activityInfo = info;
                results.add(result);
            }
            return results;
        }
        for (Map.Entry<String, ArrayList<IntentFilter>> entry : filters.entrySet()) {
            ResolveInfo best = null;
            for (IntentFilter filter : entry.getValue()) {
                boolean defaultFilter = filter.hasCategory(Intent.CATEGORY_DEFAULT);
                if ((flags & PackageManager.MATCH_DEFAULT_ONLY) != 0 && !defaultFilter) continue;
                int match = filter.match(intent.getAction(), mime, intent.getScheme(), intent.getData(),
                        intent.getCategories(), "XrGame");
                if (match < 0) continue;
                ResolveInfo candidate = new ResolveInfo();
                candidate.activityInfo = declarations.get(entry.getKey());
                candidate.match = match;
                candidate.priority = filter.getPriority();
                candidate.isDefault = defaultFilter;
                if (best != null && ORDER.compare(candidate, best) >= 0) continue;
                if ((flags & PackageManager.GET_RESOLVED_FILTER) != 0) candidate.filter = new IntentFilter(filter);
                best = candidate;
            }
            if (best != null) results.add(best);
        }
        results.sort(ORDER);
        return results;
    }

    void registerReceivers(Application app) {
        final String permission = "com.xrdroid.venture.permission.PRIVATE_BROADCAST";
        Map<String, ArrayList<IntentFilter>> registered = new LinkedHashMap<>();
        AppComponentFactory factory = new AppComponentFactory();
        int count = 0;
        for (Map.Entry<String, ArrayList<IntentFilter>> entry : filters.entrySet()) {
            ActivityInfo info = declarations.get(entry.getKey());
            try {
                BroadcastReceiver receiver = factory.instantiateReceiver(app.getClassLoader(), info.name, null);
                for (IntentFilter filter : entry.getValue()) {
                    if (Build.VERSION.SDK_INT >= 33) {
                        app.registerReceiver(receiver, filter, info.permission, null, Context.RECEIVER_NOT_EXPORTED);
                    } else {
                        // Older Android cannot enforce both a sender permission
                        // and non-exported delivery. Never relax either one.
                        if (info.permission != null) continue;
                        app.registerReceiver(receiver, filter, permission, null);
                    }
                    registered.computeIfAbsent(info.name, key -> new ArrayList<>()).add(filter);
                    count++;
                }
            } catch (ReflectiveOperationException | LinkageError | RuntimeException e) {
                Log.w("XrGame", "Unavailable private receiver " + info.name, e);
            }
        }
        filters = registered;
        Log.i("XrGame", "Private receiver filters registered=" + count + " declared=" + declarations.size());
    }

    private static void parse(Resources res, XmlResourceParser xml, String pkg, XrGuestContext context) throws IOException, XmlPullParserException {
        XrIntentFilters index = null;
        String component = null;
        IntentFilter filter = null;
        while (xml.next() != XmlResourceParser.END_DOCUMENT) {
            int depth = xml.getDepth();
            String tag = xml.getName();
            if (xml.getEventType() == XmlResourceParser.END_TAG) {
                if (depth == 4 && filter != null) {
                    if (filter.countActions() > 0)
                        index.filters.computeIfAbsent(component, key -> new ArrayList<>()).add(filter);
                    filter = null;
                }
                if (depth == 3) component = null;
                continue;
            }
            if (xml.getEventType() != XmlResourceParser.START_TAG) continue;
            if (depth == 1 && !pkg.equals(xml.getAttributeValue(null, "package")))
                throw new IOException("Unexpected private manifest package");
            if (depth == 3) {
                if ("receiver".equals(tag)) index = context.receivers;
                else if ("activity".equals(tag) || "activity-alias".equals(tag)) index = context.activities;
                else continue;
                String name = attribute(res, xml, "name");
                if (name == null) continue;
                if (name.startsWith(".")) name = pkg + name;
                else if (!name.contains(".")) name = pkg + "." + name;
                if (index.declarations.containsKey(name)) component = name;
            } else if (component != null && depth == 4 && "intent-filter".equals(tag)) {
                filter = new IntentFilter();
                filter.setPriority(xml.getAttributeIntValue(ANDROID, "priority", 0));
            } else if (filter != null && depth == 5) {
                try {
                    if ("action".equals(tag)) filter.addAction(attribute(res, xml, "name"));
                    else if ("category".equals(tag)) filter.addCategory(attribute(res, xml, "name"));
                    else if ("data".equals(tag)) addData(filter, res, xml);
                    else filter = null; // never broaden a filter with unsupported constraints
                } catch (IntentFilter.MalformedMimeTypeException | IllegalArgumentException e) {
                    Log.w("XrGame", "Invalid private filter for " + component, e);
                    filter = null;
                }
            }
        }
    }

    private static String attribute(Resources res, XmlResourceParser xml, String name) {
        int id = xml.getAttributeResourceValue(ANDROID, name, 0);
        return id == 0 ? xml.getAttributeValue(ANDROID, name) : res.getString(id);
    }

    private static void addData(IntentFilter filter, Resources res, XmlResourceParser xml)
            throws IntentFilter.MalformedMimeTypeException {
        String scheme = attribute(res, xml, "scheme");
        String mime = attribute(res, xml, "mimeType");
        String host = attribute(res, xml, "host");
        if (scheme != null) filter.addDataScheme(scheme);
        if (mime != null) filter.addDataType(mime);
        if (host != null) filter.addDataAuthority(host, attribute(res, xml, "port"));
        if (attribute(res, xml, "mimeGroup") != null)
            throw new IllegalArgumentException("Manifest MIME groups require a package registration");
        addPatterns(filter, res, xml, "path");
        addPatterns(filter, res, xml, "ssp");
    }

    private static void addPatterns(IntentFilter filter, Resources res, XmlResourceParser xml, String key) {
        for (String suffix : new String[]{"", "Prefix", "Pattern", "AdvancedPattern", "Suffix"}) {
            String value = attribute(res, xml, key + suffix);
            if (value == null) continue;
            int kind;
            switch (suffix) {
                case "Prefix": kind = PatternMatcher.PATTERN_PREFIX; break;
                case "Pattern": kind = PatternMatcher.PATTERN_SIMPLE_GLOB; break;
                case "AdvancedPattern": kind = PatternMatcher.PATTERN_ADVANCED_GLOB; break;
                case "Suffix":
                    if (Build.VERSION.SDK_INT < 31) throw new IllegalArgumentException("Unsupported suffix");
                    kind = PatternMatcher.PATTERN_SUFFIX;
                    break;
                default: kind = PatternMatcher.PATTERN_LITERAL;
            }
            if ("path".equals(key)) filter.addDataPath(value, kind);
            else filter.addDataSchemeSpecificPart(value, kind);
        }
    }
}
