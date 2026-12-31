// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/** A seekable ZIP view. Only the combined central directory is materialized.
 * The APK and OBB data ranges start on 16 KiB boundaries. */
final class AssetLayout implements java.io.Closeable {
    private final List<RandomAccessFile> inputs = new ArrayList<>();
    private final long[] starts, ends;
    private final long end;
    private final byte[] directory;

    private static ByteBuffer little(byte[] bytes) {
        return ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
    }

    private static void append(RandomAccessFile input, long base, ByteArrayOutputStream out,
                               Set<String> names) throws IOException {
        byte[] tail = new byte[(int)Math.min(input.length(), 65535 + 22)];
        input.seek(input.length() - tail.length);
        input.readFully(tail);
        ByteBuffer e = little(tail);
        int pos = tail.length - 22;
        while (pos >= 0 && (e.getInt(pos) != 0x06054b50 ||
                pos + 22 + (e.getShort(pos + 20) & 65535) != tail.length)) --pos;
        if (pos < 0 || e.getInt(pos + 4) != 0) throw new IOException("Unsupported ZIP footer");
        int count = e.getShort(pos + 10) & 65535;
        if (count == 65535 || count != (e.getShort(pos + 8) & 65535)) throw new IOException("Unsupported ZIP count");
        int size = e.getInt(pos + 12);
        if (size < 0 || size > 32 * 1024 * 1024) throw new IOException("Invalid ZIP directory size");
        byte[] bytes = new byte[size];
        long central = Integer.toUnsignedLong(e.getInt(pos + 16));
        if (central + size > input.length() - tail.length + pos) throw new IOException("Invalid ZIP bounds");
        input.seek(central);
        input.readFully(bytes);
        ByteBuffer d = little(bytes);
        for (int i = 0, p = 0; i < count; ++i) {
            if (p > size - 46 || d.getInt(p) != 0x02014b50) throw new IOException("Invalid directory");
            int n = d.getShort(p + 28) & 65535;
            int record = 46 + n + (d.getShort(p + 30) & 65535) + (d.getShort(p + 32) & 65535);
            if (record > size - p) throw new IOException("Truncated directory");
            String name = new String(bytes, p + 46, n, StandardCharsets.UTF_8);
            long offset = Integer.toUnsignedLong(d.getInt(p + 42));
            if (offset + 30 > central) throw new IOException("Invalid local header");
            if (name.startsWith("assets/") && names.add(name)) {
                if (names.size() >= 65535 || record > 32 * 1024 * 1024 - out.size())
                    throw new IOException("Combined asset directory too large");
                d.putInt(p + 42, (int)(base + offset));
                out.write(bytes, p, record);
            }
            p += record;
        }
    }

    AssetLayout(File apk, List<File> expansions) throws IOException {
        List<File> files = new ArrayList<>();
        files.add(apk);
        files.addAll(expansions);
        starts = new long[files.size()];
        ends = new long[files.size()];
        long cursor = 0;
        try {
            for (int i = 0; i < files.size(); ++i) {
                RandomAccessFile input = new RandomAccessFile(files.get(i), "r");
                inputs.add(input);
                starts[i] = (cursor + 16383L) & ~16383L;
                if (input.length() > 0xffffffffL - starts[i]) throw new IOException("ZIP64 required");
                ends[i] = cursor = starts[i] + input.length();
            }
            end = cursor;
            directory = buildDirectory();
        } catch (IOException | RuntimeException e) {
            close();
            throw e;
        }
    }

    private byte[] buildDirectory() throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        Set<String> names = new HashSet<>();
        // Match ResourcesLoader: later providers take priority over earlier ones.
        for (int i = inputs.size() - 1; i >= 0; --i)
            append(inputs.get(i), starts[i], out, names);
        if (!names.contains("assets/aa/settings.json") || !names.contains("assets/bin/Data/unity_app_guid"))
            throw new IOException("Missing Unity assets");
        if (names.size() >= 65535 || end + out.size() + 22 > 0xffffffffL)
            throw new IOException("ZIP64 required");
        byte[] footer = new byte[22];
        little(footer).putInt(0x06054b50).putInt(0).putShort((short)names.size())
                .putShort((short)names.size()).putInt(out.size()).putInt((int)end);
        out.write(footer);
        return out.toByteArray();
    }

    long size() { return end + directory.length; }
    int directorySize() { return directory.length; }

    synchronized int read(long offset, int size, byte[] data) throws IOException {
        if (offset < 0 || size < 0 || size > data.length) throw new IOException("Invalid read");
        int done = 0;
        for (int i = 0; i < inputs.size() && done < size; ++i) {
            if (offset >= ends[i]) continue;
            if (offset < starts[i]) {
                int pad = (int)Math.min(size - done, starts[i] - offset);
                java.util.Arrays.fill(data, done, done + pad, (byte)0);
                offset += pad;
                done += pad;
                if (done == size) return done;
            }
            int n = (int)Math.min(size - done, ends[i] - offset);
            RandomAccessFile input = inputs.get(i);
            input.seek(offset - starts[i]);
            input.readFully(data, done, n);
            offset += n;
            done += n;
        }
        if (done < size && offset < size()) {
            int n = (int)Math.min(size - done, size() - offset);
            System.arraycopy(directory, (int)(offset - end), data, done, n);
            done += n;
        }
        return done;
    }

    @Override public synchronized void close() {
        for (RandomAccessFile input : inputs) {
            try { input.close(); } catch (IOException ignored) {}
        }
    }
}
