// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

public final class ManifestXmlTest {
    private static final int ATTR_NAME = 0x01010003;
    private static final int ATTR_ENABLED = 0x0101000e;
    private static final int ATTR_EXPORTED = 0x01010010;
    private static final int ATTR_TARGET_ACTIVITY = 0x01010202;

    private static final class AxmlBuilder {
        final boolean utf8;
        final List<String> strings = new ArrayList<>();
        final Map<String, Integer> stringIndex = new LinkedHashMap<>();
        final List<Integer> resourceMap = new ArrayList<>();
        final ByteArrayOutputStream body = new ByteArrayOutputStream();

        AxmlBuilder(boolean utf8) {
            this.utf8 = utf8;
        }

        int intern(String s) {
            if (s == null) return -1;
            Integer existing = stringIndex.get(s);
            if (existing != null) return existing;
            int idx = strings.size();
            strings.add(s);
            stringIndex.put(s, idx);
            return idx;
        }

        int internAttrName(String name, int resId) {
            // Ensure attribute name indices sit inside the resourceMap table when used.
            if (resId != 0) {
                Integer existing = stringIndex.get(name);
                if (existing != null && existing < resourceMap.size() && resourceMap.get(existing) == resId) {
                    return existing;
                }
                int idx = strings.size();
                strings.add(name);
                while (resourceMap.size() < idx) resourceMap.add(0);
                resourceMap.add(resId);
                return idx;
            }
            return intern(name);
        }

        void startTag(String name, Object[]... attrs) {
            int tagIdx = intern(name);
            ByteArrayOutputStream buf = new ByteArrayOutputStream();
            writeU16(buf, 0x0102); // RES_XML_START_ELEMENT_TYPE
            writeU16(buf, 16);
            int size = 16 + 20 + attrs.length * 20;
            writeU32(buf, size);
            writeU32(buf, 1); // line
            writeU32(buf, -1); // comment
            writeU32(buf, -1); // ns
            writeU32(buf, tagIdx);
            writeU16(buf, 20); // attributeStart
            writeU16(buf, 20); // attributeSize
            writeU16(buf, attrs.length);
            writeU16(buf, 0); // idIndex
            writeU16(buf, 0); // classIndex
            writeU16(buf, 0); // styleIndex
            for (Object[] a : attrs) {
                String attrName = (String) a[0];
                int resId = (Integer) a[1];
                Object value = a[2];
                int nameIdx = internAttrName(attrName, resId);
                writeU32(buf, resId != 0 ? intern("http://schemas.android.com/apk/res/android") : -1);
                writeU32(buf, nameIdx);
                if (value instanceof Boolean) {
                    writeU32(buf, -1); // rawValue
                    writeU16(buf, 8);
                    buf.write(0);
                    buf.write(0x12); // TYPE_INT_BOOLEAN
                    writeU32(buf, ((Boolean) value) ? -1 : 0);
                } else {
                    int valIdx = intern((String) value);
                    writeU32(buf, valIdx);
                    writeU16(buf, 8);
                    buf.write(0);
                    buf.write(0x03); // TYPE_STRING
                    writeU32(buf, valIdx);
                }
            }
            byte[] bytes = buf.toByteArray();
            body.write(bytes, 0, bytes.length);
        }

        void endTag(String name) {
            int tagIdx = intern(name);
            writeU16(body, 0x0103); // RES_XML_END_ELEMENT_TYPE
            writeU16(body, 16);
            writeU32(body, 24);
            writeU32(body, 1);
            writeU32(body, -1);
            writeU32(body, -1);
            writeU32(body, tagIdx);
        }

        byte[] build() {
            byte[] pool = buildStringPool();
            byte[] resMap = buildResourceMap();
            byte[] elements = body.toByteArray();
            int total = 8 + pool.length + resMap.length + elements.length;
            ByteArrayOutputStream out = new ByteArrayOutputStream(total);
            writeU16(out, 0x0003); // RES_XML_TYPE
            writeU16(out, 8);
            writeU32(out, total);
            out.write(pool, 0, pool.length);
            out.write(resMap, 0, resMap.length);
            out.write(elements, 0, elements.length);
            return out.toByteArray();
        }

        private byte[] buildStringPool() {
            ByteArrayOutputStream strData = new ByteArrayOutputStream();
            int[] offsets = new int[strings.size()];
            for (int i = 0; i < strings.size(); i++) {
                offsets[i] = strData.size();
                String s = strings.get(i);
                if (utf8) {
                    byte[] encoded = s.getBytes(StandardCharsets.UTF_8);
                    writeUtf8Len(strData, s.length());
                    writeUtf8Len(strData, encoded.length);
                    strData.write(encoded, 0, encoded.length);
                    strData.write(0);
                } else {
                    writeU16(strData, s.length());
                    for (int j = 0; j < s.length(); j++) writeU16(strData, s.charAt(j));
                    writeU16(strData, 0);
                }
            }
            while ((strData.size() & 3) != 0) strData.write(0);
            byte[] bytes = strData.toByteArray();
            int headerSize = 28;
            int stringsStart = headerSize + offsets.length * 4;
            int total = stringsStart + bytes.length;
            ByteArrayOutputStream out = new ByteArrayOutputStream(total);
            writeU16(out, 0x0001); // RES_STRING_POOL_TYPE
            writeU16(out, headerSize);
            writeU32(out, total);
            writeU32(out, offsets.length);
            writeU32(out, 0); // styleCount
            writeU32(out, utf8 ? 0x100 : 0);
            writeU32(out, stringsStart);
            writeU32(out, 0); // stylesStart
            for (int off : offsets) writeU32(out, off);
            out.write(bytes, 0, bytes.length);
            return out.toByteArray();
        }

        private byte[] buildResourceMap() {
            if (resourceMap.isEmpty()) return new byte[0];
            int total = 8 + resourceMap.size() * 4;
            ByteArrayOutputStream out = new ByteArrayOutputStream(total);
            writeU16(out, 0x0180);
            writeU16(out, 8);
            writeU32(out, total);
            for (int id : resourceMap) writeU32(out, id);
            return out.toByteArray();
        }

        private static void writeUtf8Len(ByteArrayOutputStream out, int len) {
            if (len < 0x80) {
                out.write(len);
            } else {
                out.write(0x80 | ((len >> 8) & 0x7f));
                out.write(len & 0xff);
            }
        }

        private static void writeU16(ByteArrayOutputStream out, int v) {
            out.write(v & 0xff);
            out.write((v >> 8) & 0xff);
        }

        private static void writeU32(ByteArrayOutputStream out, int v) {
            byte[] b = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array();
            out.write(b, 0, 4);
        }
    }

    private static void expect(boolean cond, String msg) {
        if (!cond) throw new AssertionError(msg);
    }

    private static void testUtf16VrOverLauncher() throws IOException {
        AxmlBuilder b = new AxmlBuilder(false);
        b.startTag("manifest", new Object[]{"package", 0, "com.example.vr"});
        b.startTag("application");
        b.startTag("activity", new Object[]{"name", ATTR_NAME, ".Launcher2D"});
        b.startTag("intent-filter");
        b.startTag("action", new Object[]{"name", ATTR_NAME, "android.intent.action.MAIN"});
        b.endTag("action");
        b.startTag("category", new Object[]{"name", ATTR_NAME, "android.intent.category.LAUNCHER"});
        b.endTag("category");
        b.endTag("intent-filter");
        b.endTag("activity");
        b.startTag("activity", new Object[]{"name", ATTR_NAME, ".VrGame"});
        b.startTag("intent-filter");
        b.startTag("action", new Object[]{"name", ATTR_NAME, "android.intent.action.MAIN"});
        b.endTag("action");
        b.startTag("category", new Object[]{"name", ATTR_NAME, "com.oculus.intent.category.VR"});
        b.endTag("category");
        b.endTag("intent-filter");
        b.endTag("activity");
        b.endTag("application");
        b.endTag("manifest");

        ManifestXml.ParsedManifest m = ManifestXml.parse(b.build());
        expect("com.example.vr".equals(m.packageName), "package mismatch: " + m.packageName);
        ManifestXml.Selection sel = ManifestXml.selectLauncher(m,
                new HashSet<>(Arrays.asList("com.example.vr.Launcher2D", "com.example.vr.VrGame")),
                new HashSet<>(Arrays.asList("com.example.vr.Launcher2D", "com.example.vr.VrGame")));
        expect(sel != null && "com.example.vr.VrGame".equals(sel.activityName), "expected VrGame, got " + (sel == null ? "null" : sel.activityName));
    }

    private static void testUtf8FourXvrStyleInfo() throws IOException {
        AxmlBuilder b = new AxmlBuilder(true);
        b.startTag("manifest", new Object[]{"package", 0, "cn.vr4p.oculus4xvrplayerov"});
        b.startTag("application");
        b.startTag("activity",
                new Object[]{"name", ATTR_NAME, ".V4FileLoadActivity"},
                new Object[]{"exported", ATTR_EXPORTED, true});
        b.startTag("intent-filter");
        b.startTag("action", new Object[]{"name", ATTR_NAME, "android.intent.action.VIEW"});
        b.endTag("action");
        b.startTag("action", new Object[]{"name", ATTR_NAME, "android.intent.action.MAIN"});
        b.endTag("action");
        b.endTag("intent-filter");
        b.endTag("activity");
        b.startTag("activity",
                new Object[]{"name", ATTR_NAME, ".Main4XActivity"},
                new Object[]{"exported", ATTR_EXPORTED, true});
        b.startTag("intent-filter");
        b.startTag("action", new Object[]{"name", ATTR_NAME, "android.intent.action.MAIN"});
        b.endTag("action");
        b.startTag("category", new Object[]{"name", ATTR_NAME, "android.intent.category.INFO"});
        b.endTag("category");
        b.endTag("intent-filter");
        b.endTag("activity");
        b.endTag("application");
        b.endTag("manifest");

        ManifestXml.ParsedManifest m = ManifestXml.parse(b.build());
        expect("cn.vr4p.oculus4xvrplayerov".equals(m.packageName), "4xvr package mismatch");
        Set<String> all = new HashSet<>(Arrays.asList(
                "cn.vr4p.oculus4xvrplayerov.V4FileLoadActivity",
                "cn.vr4p.oculus4xvrplayerov.Main4XActivity"));
        ManifestXml.Selection sel = ManifestXml.selectLauncher(m, all, all);
        expect(sel != null && "cn.vr4p.oculus4xvrplayerov.Main4XActivity".equals(sel.activityName),
                "expected Main4XActivity, got " + (sel == null ? "null" : sel.activityName));
    }

    private static void testActivityAliasAndShrunkResourceMap() throws IOException {
        AxmlBuilder b = new AxmlBuilder(true);
        b.startTag("manifest", new Object[]{"package", 0, "com.example.alias"});
        b.startTag("application");
        b.startTag("activity", new Object[]{"", ATTR_NAME, "RealActivity"});
        b.endTag("activity");
        b.startTag("activity-alias",
                new Object[]{"", ATTR_NAME, ".EntryAlias"},
                new Object[]{"", ATTR_ENABLED, true},
                new Object[]{"", ATTR_TARGET_ACTIVITY, ".RealActivity"});
        b.startTag("intent-filter");
        b.startTag("action", new Object[]{"", ATTR_NAME, "android.intent.action.MAIN"});
        b.endTag("action");
        b.startTag("category", new Object[]{"", ATTR_NAME, "android.intent.category.LAUNCHER"});
        b.endTag("category");
        b.endTag("intent-filter");
        b.endTag("activity-alias");
        b.endTag("application");
        b.endTag("manifest");

        ManifestXml.ParsedManifest m = ManifestXml.parse(b.build());
        Set<String> enabled = new HashSet<>(Arrays.asList("com.example.alias.RealActivity", "com.example.alias.EntryAlias"));
        ManifestXml.Selection sel = ManifestXml.selectLauncher(m, enabled, enabled);
        expect(sel != null && "com.example.alias.RealActivity".equals(sel.activityName),
                "expected RealActivity via alias, got " + (sel == null ? "null" : sel.activityName));
    }

    public static void main(String[] args) throws Exception {
        testUtf16VrOverLauncher();
        testUtf8FourXvrStyleInfo();
        testActivityAliasAndShrunkResourceMap();
        if (args.length > 0 && new File(args[0]).isFile()) {
            ManifestXml.ParsedManifest real = ManifestXml.parseApk(new File(args[0]));
            expect("com.xrdroid.venture".equals(real.packageName), "real APK package mismatch: " + real.packageName);
            Set<String> enabled = new HashSet<>();
            for (ManifestXml.ActivityEntry a : real.activities) enabled.add(a.name);
            ManifestXml.Selection sel = ManifestXml.selectLauncher(real, enabled, enabled);
            expect(sel != null && "com.xrdroid.venture.VentureActivity".equals(sel.activityName),
                    "expected VentureActivity, got " + (sel == null ? "null" : sel.activityName) + " " + ManifestXml.describe(real));
        }
    }
}
