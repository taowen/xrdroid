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
import android.content.pm.ComponentInfo;
import android.content.pm.ServiceInfo;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.os.Build;
import android.os.PatternMatcher;
import android.util.Log;
import java.io.IOException;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import org.xmlpull.v1.XmlPullParserException;

/** Manifest filters shared by package queries and component dispatch. */
final class XrIntentFilters<T extends ComponentInfo> extends XrComponents<T> {
    private static final String ANDROID = "http://schemas.android.com/apk/res/android";
    static Intent target(Intent intent) {
        return intent.getComponent() == null && intent.getSelector() != null ? intent.getSelector() : intent;
    }

    // Each declaration contributes adjacent matches, all sharing its Framework
    // object. Distinct aliases always have distinct objects, even for one class.
    static void rank(ArrayList<ResolveInfo> results) {
        if (results.size() < 2) return;
        ResolveInfo[] matches = results.toArray(new ResolveInfo[0]);
        int[] components = new int[matches.length];
        ComponentInfo previous = null;
        for (int i = 0; i < matches.length; i++) {
            ResolveInfo match = matches[i];
            ComponentInfo current = match.activityInfo != null ? match.activityInfo : match.serviceInfo;
            components[i] = i > 0 && current == previous ? components[i - 1] : i;
            previous = current;
        }
        int[] order = XrRuntime.rankCandidates(matches, components);
        results.clear();
        for (int index : order) results.add(matches[index]);
    }

    static ResolveInfo resolve(List<ResolveInfo> ordered) {
        if (ordered.isEmpty()) return null;
        ResolveInfo best = ordered.get(0);
        return ordered.size() == 1 || XrRuntime.preferredActivity(best, ordered.get(1)) ? best : null;
    }

    private final Map<ComponentInfo, ArrayList<IntentFilter>> filters = new LinkedHashMap<>();

    XrIntentFilters(Kind kind, T[] entries) { super(kind, entries); }

    static void read(XrGuestContext context) {
        // XrGuestContext owns the archive-only table, including its manifest.
        Resources resources = context.getResources();
        try (XmlResourceParser xml = resources.getAssets().openXmlResourceParser("AndroidManifest.xml")) {
            parse(resources, xml, context.archive.packageName, context);
        } catch (IOException | XmlPullParserException e) {
            throw new IllegalStateException("Cannot read private component declarations", e);
        }
    }

    private static void setComponent(ResolveInfo result, ComponentInfo info) {
        if (info instanceof ServiceInfo) result.serviceInfo = (ServiceInfo) info;
        else result.activityInfo = (ActivityInfo) info;
    }

    // PackageManager queries describe manifest components only. An explicit
    // component ignores filters, and multiple matching filters yield one result.
    ArrayList<ResolveInfo> query(Intent intent, String mime, long flags) {
        ArrayList<ResolveInfo> results = new ArrayList<>();
        if ((flags & PackageManager.MATCH_SYSTEM_ONLY) != 0) return results;
        if (intent.getComponent() != null) {
            T info = lookup(intent.getComponent().getClassName(), flags);
            if (info != null) {
                ResolveInfo result = new ResolveInfo();
                setComponent(result, info);
                results.add(result);
            }
            return results;
        }
        for (Map.Entry<ComponentInfo, ArrayList<IntentFilter>> entry : filters.entrySet()) {
            ComponentInfo info = entry.getKey();
            if (!info.enabled && (flags & PackageManager.MATCH_DISABLED_COMPONENTS) == 0) continue;
            for (IntentFilter filter : entry.getValue()) {
                boolean defaultFilter = filter.hasCategory(Intent.CATEGORY_DEFAULT);
                if ((flags & PackageManager.MATCH_DEFAULT_ONLY) != 0 && !defaultFilter) continue;
                int match = filter.match(intent.getAction(), mime, intent.getScheme(), intent.getData(),
                        intent.getCategories(), "XrGame");
                if (match < 0) continue;
                ResolveInfo candidate = new ResolveInfo();
                setComponent(candidate, info);
                candidate.match = match;
                candidate.priority = filter.getPriority();
                candidate.isDefault = defaultFilter;
                if ((flags & PackageManager.GET_RESOLVED_FILTER) != 0) candidate.filter = new IntentFilter(filter);
                results.add(candidate);
            }
        }
        rank(results);
        return results;
    }

    static void registerReceivers(Application app, XrIntentFilters<ActivityInfo> receivers) {
        final String permission = "com.xrdroid.venture.permission.PRIVATE_BROADCAST";
        AppComponentFactory factory = new AppComponentFactory();
        int count = 0;
        for (Map.Entry<ComponentInfo, ArrayList<IntentFilter>> entry : receivers.filters.entrySet()) {
            ActivityInfo info = (ActivityInfo) entry.getKey();
            if (!info.enabled) continue;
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
                    count++;
                }
            } catch (ReflectiveOperationException | LinkageError | RuntimeException e) {
                Log.w("XrGame", "Unavailable private receiver " + info.name, e);
            }
        }
        Log.i("XrGame", "Private receiver filters registered=" + count);
    }

    private static void parse(Resources res, XmlResourceParser xml, String pkg, XrGuestContext context) throws IOException, XmlPullParserException {
        XrIntentFilters<?> index = null;
        ComponentInfo component = null;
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
                else if ("service".equals(tag)) index = context.services.filters;
                else if ("activity".equals(tag) || "activity-alias".equals(tag)) index = context.activities;
                else continue;
                String name = attribute(res, xml, "name");
                if (name == null) continue;
                if (name.startsWith(".")) name = pkg + name;
                else if (!name.contains(".")) name = pkg + "." + name;
                component = index.lookup(name, PackageManager.MATCH_DISABLED_COMPONENTS);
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
