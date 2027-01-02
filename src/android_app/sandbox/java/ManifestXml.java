// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Pure-Java binary AndroidManifest.xml (AXML) parser and launcher activity selector.
 * Reads directly from the guest APK ZIP without going through PackageManager's
 * merged AssetManager/Resources cache, avoiding wrong-manifest and overlay issues
 * on Android 16 / PICO OS 6.4.0.
 */
final class ManifestXml {
    private ManifestXml() {}

    private static final int CHUNK_STRING_POOL = 0x0001;
    private static final int CHUNK_RESOURCE_MAP = 0x0180;
    private static final int CHUNK_START_ELEMENT = 0x0102;
    private static final int CHUNK_END_ELEMENT = 0x0103;
    private static final int CHUNK_AXML = 0x0003;

    private static final int TYPE_STRING = 0x03;
    private static final int TYPE_BOOLEAN = 0x12;

    private static final int ATTR_NAME = 0x01010003;
    private static final int ATTR_ENABLED = 0x0101000e;
    private static final int ATTR_EXPORTED = 0x01010010;
    private static final int ATTR_VALUE = 0x01010024;
    private static final int ATTR_TARGET_ACTIVITY = 0x01010202;
    private static final int ATTR_REQUIRED = 0x0101028e;

    private static final String ACTION_MAIN = "android.intent.action.MAIN";
    private static final String CATEGORY_LAUNCHER = "android.intent.category.LAUNCHER";
    private static final String CATEGORY_INFO = "android.intent.category.INFO";
    private static final String CATEGORY_LEANBACK = "android.intent.category.LEANBACK_LAUNCHER";
    private static final String CATEGORY_OCULUS_VR = "com.oculus.intent.category.VR";
    private static final String CATEGORY_PICO_VR = "com.picovr.intent.category.VR";
    private static final String CATEGORY_OPENXR_VR = "org.khronos.openxr.intent.category.IMMERSIVE_HMD";
    private static final String NATIVE_ACTIVITY = "android.app.NativeActivity";

    static final class IntentFilter {
        final Set<String> actions = new LinkedHashSet<>();
        final Set<String> categories = new LinkedHashSet<>();
    }

    static final class ActivityEntry {
        String name;
        boolean alias;
        String targetActivity;
        boolean enabled = true;
        Boolean exported;
        boolean hasNativeLibMeta;
        boolean hasVrMeta;
        boolean hasLayout;
        final List<IntentFilter> filters = new ArrayList<>();
        final Set<String> allActions = new LinkedHashSet<>();
        final Set<String> allCategories = new LinkedHashSet<>();
    }

    static final class ComponentEntry {
        String name;
        final List<IntentFilter> filters = new ArrayList<>();
        final Set<String> allActions = new LinkedHashSet<>();
        final Set<String> allCategories = new LinkedHashSet<>();
    }

    static final class ParsedManifest {
        String packageName;
        boolean usesHorizonOsSdk;
        boolean requiresHeadtracking;
        String vrApplicationMode;
        final List<ActivityEntry> activities = new ArrayList<>();
        final List<ComponentEntry> services = new ArrayList<>();
        final List<ComponentEntry> receivers = new ArrayList<>();
        final Set<String> usesLibraries = new LinkedHashSet<>();
    }

    static final class Selection {
        final String activityName;
        final String reason;

        Selection(String activityName, String reason) {
            this.activityName = activityName;
            this.reason = reason;
        }
    }

    private static final class Reader {
        final byte[] data;

        Reader(byte[] data) {
            this.data = data;
        }

        int u16(int at) throws IOException {
            if (at < 0 || at > data.length || data.length - at < 2) {
                throw new IOException("Truncated APK manifest");
            }
            return (data[at] & 0xff) | ((data[at + 1] & 0xff) << 8);
        }

        int u32(int at) throws IOException {
            return u16(at) | (u16(at + 2) << 16);
        }

        long u32Unsigned(int at) throws IOException {
            return u32(at) & 0xffffffffL;
        }
    }

    private static final class StringPool {
        final Reader reader;
        int stringsStart;
        int end;
        boolean utf8;
        int[] offsets = new int[0];

        StringPool(Reader reader) {
            this.reader = reader;
        }

        void load(int at, int headerSize, int chunkSize) throws IOException {
            if (headerSize < 28) {
                throw new IOException("Malformed APK manifest string pool header");
            }
            long count = reader.u32Unsigned(at + 8);
            long flags = reader.u32Unsigned(at + 16);
            long start = reader.u32Unsigned(at + 20);
            if (count > (chunkSize - headerSize) / 4L || start < headerSize + count * 4L || start > chunkSize) {
                throw new IOException("Malformed APK manifest string pool");
            }
            utf8 = (flags & 0x100L) != 0;
            stringsStart = at + (int) start;
            end = at + chunkSize;
            offsets = new int[(int) count];
            for (int i = 0; i < offsets.length; i++) {
                offsets[i] = reader.u32(at + headerSize + i * 4);
            }
        }

        String get(int index) throws IOException {
            if (index == -1) return null;
            if (index < 0 || index >= offsets.length) {
                throw new IOException("Invalid string index in APK manifest: " + index);
            }
            long rel = offsets[index] & 0xffffffffL;
            if (rel >= end - stringsStart) {
                throw new IOException("Invalid string offset in APK manifest");
            }
            int at = stringsStart + (int) rel;
            if (utf8) {
                int[] pos = {at};
                readUtf8Length(pos); // UTF-16 length prefix
                int byteLen = readUtf8Length(pos);
                if (byteLen > end - pos[0]) {
                    throw new IOException("Truncated UTF-8 string in APK manifest");
                }
                return new String(reader.data, pos[0], byteLen, StandardCharsets.UTF_8);
            }
            int charLen = reader.u16(at);
            at += 2;
            if ((charLen & 0x8000) != 0) {
                int low = reader.u16(at);
                at += 2;
                charLen = ((charLen & 0x7fff) << 16) | low;
            }
            if ((long) charLen * 2L > end - at) {
                throw new IOException("Truncated UTF-16 string in APK manifest");
            }
            char[] chars = new char[charLen];
            for (int i = 0; i < charLen; i++) {
                chars[i] = (char) reader.u16(at + i * 2);
            }
            return new String(chars);
        }

        private int readUtf8Length(int[] pos) throws IOException {
            if (pos[0] >= end) {
                throw new IOException("Truncated UTF-8 length in APK manifest");
            }
            int first = reader.data[pos[0]++] & 0xff;
            if ((first & 0x80) != 0) {
                if (pos[0] >= end) {
                    throw new IOException("Truncated UTF-8 length in APK manifest");
                }
                int second = reader.data[pos[0]++] & 0xff;
                return ((first & 0x7f) << 8) | second;
            }
            return first;
        }
    }

    static ParsedManifest parseApk(File apk) throws IOException {
        try (ZipFile zip = new ZipFile(apk)) {
            ZipEntry entry = zip.getEntry("AndroidManifest.xml");
            if (entry == null) {
                throw new IOException("Missing AndroidManifest.xml in " + apk.getName());
            }
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[16384];
            try (InputStream in = zip.getInputStream(entry)) {
                int n;
                while ((n = in.read(buf)) != -1) {
                    out.write(buf, 0, n);
                    if (out.size() > (16 << 20)) {
                        throw new IOException("AndroidManifest.xml is unexpectedly large");
                    }
                }
            }
            return parse(out.toByteArray());
        }
    }

    static ParsedManifest parse(byte[] xml) throws IOException {
        Reader r = new Reader(xml);
        int rootType = r.u16(0);
        int rootHeader = r.u16(2);
        long rootSize = r.u32Unsigned(4);
        if (rootType != CHUNK_AXML || rootHeader != 8 || rootSize > xml.length) {
            throw new IOException("APK has no binary AndroidManifest.xml");
        }
        int end = (int) rootSize;
        StringPool pool = new StringPool(r);
        boolean hasPool = false;
        int[] resourceIds = new int[0];

        ParsedManifest parsed = new ParsedManifest();
        List<String> tags = new ArrayList<>();
        ActivityEntry currentActivity = null;
        ComponentEntry currentComponent = null;
        String currentComponentTag = null;
        IntentFilter currentFilter = null;

        for (int at = 8; at < end; ) {
            int type = r.u16(at);
            int header = r.u16(at + 2);
            long sizeLong = r.u32Unsigned(at + 4);
            if (header < 8 || sizeLong < header || sizeLong > end - at) {
                throw new IOException("Malformed APK manifest chunk");
            }
            int size = (int) sizeLong;

            if (type == CHUNK_STRING_POOL && !hasPool) {
                pool.load(at, header, size);
                hasPool = true;
            } else if (type == CHUNK_RESOURCE_MAP) {
                int count = (size - header) / 4;
                resourceIds = new int[count];
                for (int i = 0; i < count; i++) {
                    resourceIds[i] = r.u32(at + header + i * 4);
                }
            } else if (type == CHUNK_START_ELEMENT) {
                if (!hasPool || size - header < 20) {
                    throw new IOException("Malformed start element in APK manifest");
                }
                int ext = at + header;
                String tag = pool.get(r.u32(ext + 4));
                String parent = tags.isEmpty() ? null : tags.get(tags.size() - 1);
                tags.add(tag == null ? "" : tag);
                int depth = tags.size();

                int attrStart = r.u16(ext + 8);
                int attrSize = r.u16(ext + 10);
                int attrCount = r.u16(ext + 12);
                if (attrStart < 20 || attrSize < 20 || attrStart > size - header
                        || (long) attrCount > (long) (size - header - attrStart) / attrSize) {
                    throw new IOException("Malformed element attributes in APK manifest");
                }

                boolean isManifest = depth == 1 && "manifest".equals(tag);
                boolean isUsesHorizonOsSdk = depth == 2 && "manifest".equals(parent)
                        && "uses-horizonos-sdk".equals(tag);
                boolean isUsesFeature = depth == 2 && "manifest".equals(parent)
                        && "uses-feature".equals(tag);
                boolean isAppMeta = depth == 3 && "application".equals(parent)
                        && "meta-data".equals(tag);
                boolean isActivity = depth == 3 && "application".equals(parent)
                        && ("activity".equals(tag) || "activity-alias".equals(tag));
                boolean isComponent = depth == 3 && "application".equals(parent)
                        && ("service".equals(tag) || "receiver".equals(tag));
                boolean isUsesLibrary = depth == 3 && "application".equals(parent)
                        && "uses-library".equals(tag);
                boolean isIntentFilter = depth == 4 && "intent-filter".equals(tag)
                        && ((currentActivity != null && ("activity".equals(parent) || "activity-alias".equals(parent)))
                            || (currentComponent != null && currentComponentTag != null && currentComponentTag.equals(parent)));
                boolean isFilterEntry = depth == 5 && currentFilter != null
                        && ("action".equals(tag) || "category".equals(tag));
                boolean isActivityMeta = depth == 4 && ("meta-data".equals(tag) || "property".equals(tag))
                        && currentActivity != null
                        && ("activity".equals(parent) || "activity-alias".equals(parent));
                boolean isActivityLayout = depth == 4 && "layout".equals(tag)
                        && currentActivity != null
                        && ("activity".equals(parent) || "activity-alias".equals(parent));

                if (isUsesHorizonOsSdk) {
                    parsed.usesHorizonOsSdk = true;
                } else if (isActivity) {
                    currentActivity = new ActivityEntry();
                    currentActivity.alias = "activity-alias".equals(tag);
                } else if (isActivityLayout) {
                    currentActivity.hasLayout = true;
                } else if (isComponent) {
                    currentComponent = new ComponentEntry();
                    currentComponentTag = tag;
                } else if (isIntentFilter) {
                    currentFilter = new IntentFilter();
                }

                String entryName = null;
                String entryValue = null;
                boolean featureRequired = true;
                for (int i = 0; i < attrCount; i++) {
                    int attr = ext + attrStart + i * attrSize;
                    int nameIdx = r.u32(attr + 4);
                    String attrName = pool.get(nameIdx);
                    int resId = (nameIdx >= 0 && nameIdx < resourceIds.length) ? resourceIds[nameIdx] : 0;
                    int rawVal = r.u32(attr + 8);
                    int dataType = xml[attr + 15] & 0xff;
                    int data = r.u32(attr + 16);

                    String textVal = rawVal != -1 ? pool.get(rawVal)
                            : (dataType == TYPE_STRING ? pool.get(data) : null);

                    if (isManifest && resId == 0 && "package".equals(attrName)) {
                        parsed.packageName = textVal;
                    } else if (isUsesFeature) {
                        if (resId == ATTR_NAME || (resId == 0 && "name".equals(attrName))) {
                            entryName = textVal;
                        } else if (resId == ATTR_REQUIRED || (resId == 0 && "required".equals(attrName))) {
                            featureRequired = parseBool(dataType, data, textVal, true);
                        }
                    } else if (isAppMeta) {
                        if (resId == ATTR_NAME || (resId == 0 && "name".equals(attrName))) {
                            entryName = textVal;
                        } else if (resId == ATTR_VALUE || (resId == 0 && "value".equals(attrName))) {
                            entryValue = textVal;
                        }
                    } else if (isActivity) {
                        if (resId == ATTR_NAME || (resId == 0 && "name".equals(attrName))) {
                            currentActivity.name = resolveClassName(parsed.packageName, textVal);
                        } else if (resId == ATTR_TARGET_ACTIVITY || (resId == 0 && "targetActivity".equals(attrName))) {
                            currentActivity.targetActivity = resolveClassName(parsed.packageName, textVal);
                        } else if (resId == ATTR_ENABLED || (resId == 0 && "enabled".equals(attrName))) {
                            currentActivity.enabled = parseBool(dataType, data, textVal, true);
                        } else if (resId == ATTR_EXPORTED || (resId == 0 && "exported".equals(attrName))) {
                            currentActivity.exported = parseBool(dataType, data, textVal, false);
                        }
                    } else if (isComponent) {
                        if (resId == ATTR_NAME || (resId == 0 && "name".equals(attrName))) {
                            currentComponent.name = resolveClassName(parsed.packageName, textVal);
                        }
                    } else if (isUsesLibrary) {
                        if ((resId == ATTR_NAME || (resId == 0 && "name".equals(attrName)))
                                && textVal != null && !textVal.isEmpty()) {
                            parsed.usesLibraries.add(textVal);
                        }
                    } else if (isFilterEntry) {
                        if (resId == ATTR_NAME || (resId == 0 && "name".equals(attrName))) {
                            entryName = textVal;
                        }
                    } else if (isActivityMeta) {
                        if (resId == ATTR_NAME || (resId == 0 && "name".equals(attrName))) {
                            entryName = textVal;
                        } else if (resId == ATTR_VALUE || (resId == 0 && "value".equals(attrName))) {
                            entryValue = textVal;
                        }
                    }
                }

                if (isUsesFeature && "android.hardware.vr.headtracking".equals(entryName) && featureRequired) {
                    parsed.requiresHeadtracking = true;
                } else if (isAppMeta && "com.samsung.android.vr.application.mode".equals(entryName)
                        && entryValue != null && !entryValue.isEmpty()) {
                    parsed.vrApplicationMode = entryValue;
                } else if (isFilterEntry && entryName != null && !entryName.isEmpty()) {
                    if ("action".equals(tag)) {
                        currentFilter.actions.add(entryName);
                        if (currentActivity != null) currentActivity.allActions.add(entryName);
                        if (currentComponent != null) currentComponent.allActions.add(entryName);
                    } else {
                        currentFilter.categories.add(entryName);
                        if (currentActivity != null) currentActivity.allCategories.add(entryName);
                        if (currentComponent != null) currentComponent.allCategories.add(entryName);
                    }
                } else if (isActivityMeta) {
                    if ("android.app.lib_name".equals(entryName)) {
                        currentActivity.hasNativeLibMeta = true;
                    } else if ("pvr.app.type".equals(entryName)
                            && "vr".equalsIgnoreCase(entryValue)) {
                        currentActivity.hasVrMeta = true;
                    } else if ("android.window.PROPERTY_XR_ACTIVITY_START_MODE".equals(entryName)
                            && entryValue != null
                            && entryValue.toUpperCase(Locale.ROOT).contains("FULL_SPACE")) {
                        currentActivity.hasVrMeta = true;
                    }
                }
            } else if (type == CHUNK_END_ELEMENT) {
                if (!tags.isEmpty()) {
                    String popped = tags.remove(tags.size() - 1);
                    if (tags.size() == 3 && "intent-filter".equals(popped) && currentFilter != null) {
                        if (currentActivity != null) {
                            currentActivity.filters.add(currentFilter);
                        } else if (currentComponent != null) {
                            currentComponent.filters.add(currentFilter);
                        }
                        currentFilter = null;
                    } else if (tags.size() == 2 && ("activity".equals(popped) || "activity-alias".equals(popped))
                            && currentActivity != null) {
                        parsed.activities.add(currentActivity);
                        currentActivity = null;
                        currentFilter = null;
                    } else if (tags.size() == 2 && currentComponent != null && currentComponentTag != null
                            && currentComponentTag.equals(popped)) {
                        if ("service".equals(popped)) parsed.services.add(currentComponent);
                        else parsed.receivers.add(currentComponent);
                        currentComponent = null;
                        currentComponentTag = null;
                        currentFilter = null;
                    }
                }
            }
            at += size;
        }
        return parsed;
    }

    private static boolean parseBool(int dataType, int data, String textVal, boolean fallback) {
        if (dataType == TYPE_BOOLEAN) return data != 0;
        if (textVal != null && !textVal.isEmpty()) return !"false".equalsIgnoreCase(textVal);
        return fallback;
    }

    private static String resolveClassName(String pkg, String name) {
        if (name == null || name.isEmpty()) return name;
        if (pkg == null || pkg.isEmpty()) return name;
        if (name.startsWith(".")) return pkg + name;
        if (name.indexOf('.') < 0) return pkg + "." + name;
        return name;
    }

    private static boolean isVrCategory(String cat) {
        return CATEGORY_OCULUS_VR.equals(cat)
                || CATEGORY_PICO_VR.equals(cat)
                || CATEGORY_OPENXR_VR.equals(cat);
    }

    private static boolean hasVrCategory(Set<String> cats) {
        for (String c : cats) {
            if (isVrCategory(c)) return true;
        }
        return false;
    }

    private static boolean hasInfoCategory(Set<String> cats) {
        return cats.contains(CATEGORY_INFO) || cats.contains(CATEGORY_LEANBACK);
    }

    private static boolean hasMainLikeName(String className) {
        String simple = className;
        int dot = simple.lastIndexOf('.');
        if (dot >= 0) simple = simple.substring(dot + 1);
        String lower = simple.toLowerCase(Locale.ROOT);
        return lower.contains("main") || lower.contains("unity")
                || lower.contains("game") || lower.contains("vr");
    }

    static Selection selectLauncher(ParsedManifest manifest, Set<String> enabledActivities,
                                    Set<String> exportedActivities) {
        Selection best = null;
        int bestRank = Integer.MAX_VALUE;
        String singleExported = null;
        int exportedCount = 0;

        for (ActivityEntry entry : manifest.activities) {
            if (!entry.enabled) continue;
            String target = (entry.alias && entry.targetActivity != null) ? entry.targetActivity : entry.name;
            if (target == null || target.isEmpty()) continue;
            if (enabledActivities != null && !enabledActivities.contains(target)) continue;

            boolean exported;
            if (entry.exported != null) {
                exported = entry.exported;
            } else if (exportedActivities != null) {
                exported = exportedActivities.contains(entry.name);
            } else {
                exported = !entry.filters.isEmpty();
            }

            if (exported && !target.startsWith("com.google.android.gms.")) {
                singleExported = target;
                exportedCount++;
            }

            boolean mainVrFilter = false;
            for (IntentFilter f : entry.filters) {
                if (f.actions.contains(ACTION_MAIN) && hasVrCategory(f.categories)) {
                    mainVrFilter = true;
                    break;
                }
            }
            boolean hasMain = entry.allActions.contains(ACTION_MAIN);
            boolean hasVr = hasVrCategory(entry.allCategories);
            boolean hasLauncher = entry.allCategories.contains(CATEGORY_LAUNCHER);
            boolean hasInfo = hasInfoCategory(entry.allCategories);

            int rank = Integer.MAX_VALUE;
            String reason = null;
            if (mainVrFilter) {
                rank = 1;
                reason = "main+vr-filter";
            } else if (hasMain && hasVr) {
                rank = 2;
                reason = "main+vr-activity";
            } else if (hasMain && hasLauncher) {
                rank = 3;
                reason = "main+launcher";
            } else if (hasMain && hasInfo) {
                rank = 4;
                reason = "main+info";
            } else if (hasVr) {
                rank = 5;
                reason = "vr-only";
            } else if (exported && hasMain && entry.hasNativeLibMeta) {
                rank = 6;
                reason = "exported-main-native";
            } else if (exported && hasMain && hasMainLikeName(target)) {
                rank = 7;
                reason = "exported-main-named";
            } else if (exported && hasMain) {
                rank = 8;
                reason = "exported-main";
            } else if (NATIVE_ACTIVITY.equals(target)) {
                rank = 9;
                reason = "native-activity";
            }

            if (rank < bestRank) {
                bestRank = rank;
                best = new Selection(target, reason);
            }
        }

        if (best == null && enabledActivities != null && enabledActivities.contains(NATIVE_ACTIVITY)) {
            return new Selection(NATIVE_ACTIVITY, "native-activity");
        }
        if (best == null && exportedCount == 1) {
            return new Selection(singleExported, "single-exported");
        }
        return best;
    }

    static String describe(ParsedManifest manifest) {
        StringBuilder sb = new StringBuilder();
        sb.append("package=").append(manifest.packageName).append(" activities=[");
        for (int i = 0; i < manifest.activities.size(); i++) {
            if (i > 0) sb.append("; ");
            ActivityEntry a = manifest.activities.get(i);
            sb.append(a.name);
            if (a.alias && a.targetActivity != null) sb.append("->").append(a.targetActivity);
            sb.append("(en=").append(a.enabled).append(",ex=").append(a.exported);
            if (!a.allActions.isEmpty()) sb.append(",act=").append(a.allActions);
            if (!a.allCategories.isEmpty()) sb.append(",cat=").append(a.allCategories);
            sb.append(')');
        }
        sb.append(']');
        return sb.toString();
    }
}
