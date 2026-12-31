// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.net.Network;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.UnknownHostException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.concurrent.ThreadLocalRandom;

/**
 * Ported from arctrl CloudflareEdges.kt: validates DNS answers against
 * Cloudflare IPv4 ranges and produces bounded candidate edge samples.
 */
final class CloudflareEdges {
    private CloudflareEdges() {}

    static boolean isCloudflareEdge(InetAddress ip) {
        if (!(ip instanceof Inet4Address)) return false;
        byte[] b = ip.getAddress();
        if (b == null || b.length != 4) return false;
        int a = b[0] & 0xff;
        int c = b[1] & 0xff;
        int d = b[2] & 0xff;
        if (a == 104) return c >= 16 && c <= 27;
        if (a == 172) return c >= 64 && c <= 71;
        if (a == 198) return c == 41 && d >= 128;
        return false;
    }

    static List<InetAddress> resolve(Network network, String host) {
        InetAddress[] raw;
        try {
            raw = network.getAllByName(host);
        } catch (UnknownHostException e) {
            return Collections.emptyList();
        }
        LinkedHashSet<InetAddress> unique = new LinkedHashSet<>();
        for (InetAddress addr : raw) {
            if (addr instanceof Inet4Address) unique.add(addr);
        }
        if (unique.isEmpty()) return Collections.emptyList();
        List<InetAddress> out = new ArrayList<>(Math.min(4, unique.size()));
        for (InetAddress addr : unique) {
            if (!isCloudflareEdge(addr)) return Collections.emptyList();
            if (out.size() < 4) out.add(addr);
        }
        return out;
    }

    private static InetAddress sample(int a, int b, int minThird) {
        ThreadLocalRandom rng = ThreadLocalRandom.current();
        int c = minThird + rng.nextInt(256 - minThird);
        int d = 1 + rng.nextInt(254);
        try {
            return InetAddress.getByAddress(new byte[]{(byte) a, (byte) b, (byte) c, (byte) d});
        } catch (UnknownHostException e) {
            throw new AssertionError(e);
        }
    }

    static List<InetAddress> sampleEdges() {
        int firstOctet2 = 16 + ThreadLocalRandom.current().nextInt(2);
        List<InetAddress> list = new ArrayList<>(6);
        list.add(sample(104, firstOctet2, 0));
        list.add(sample(104, 18, 0));
        list.add(sample(104, 20, 0));
        list.add(sample(172, 66, 0));
        list.add(sample(172, 67, 0));
        list.add(sample(198, 41, 128));
        return list;
    }
}
