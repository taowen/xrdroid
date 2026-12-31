// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.ConnectivityManager;
import android.net.InetAddresses;
import android.net.Network;
import android.os.SystemClock;
import android.util.Log;
import java.io.IOException;
import java.net.InetAddress;
import java.net.Socket;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLSession;
import javax.net.ssl.SSLSocketFactory;

/**
 * Ported from arctrl PhotonCdn.kt: selects Cloudflare edges for Photon's HLS
 * origin using persistent per-network EWMA throughput from real GET transfers.
 * Uses pure Android SDK TLS SNI pinning + HostnameVerifier with zero extra deps.
 */
final class PhotonCdn {
    static final String HOST = "spatial-feeds.interdime.io";
    static final String TAG = "XrCdn";
    private static final long DNS_REFRESH = 15 * 60_000L;
    private static final long RETRY_REFRESH = 30_000L;
    private static final long HISTORY_TTL = 24 * 60 * 60_000L;
    private static final double HALF_LIFE = 2 * 60 * 60_000.0;
    private static final long COOLDOWN = 60_000L;
    private static final int SAMPLE_INTERVAL = 6;
    private static final long MIN_SAMPLE_BYTES = 512L * 1024L;

    static final HostnameVerifier HOST_VERIFIER = new HostnameVerifier() {
        @Override public boolean verify(String hostname, SSLSession session) {
            return HttpsURLConnection.getDefaultHostnameVerifier().verify(HOST, session);
        }
    };

    /** Forces TLS SNI to spatial-feeds.interdime.io when connecting by numeric edge IP. */
    private static final class PinnedHostSslSocketFactory extends SSLSocketFactory {
        private final SSLSocketFactory delegate;

        PinnedHostSslSocketFactory(SSLSocketFactory delegate) {
            this.delegate = delegate;
        }

        @Override public String[] getDefaultCipherSuites() {
            return delegate.getDefaultCipherSuites();
        }

        @Override public String[] getSupportedCipherSuites() {
            return delegate.getSupportedCipherSuites();
        }

        @Override public Socket createSocket() throws IOException {
            return delegate.createSocket();
        }

        @Override public Socket createSocket(Socket s, String host, int port, boolean autoClose)
                throws IOException {
            return delegate.createSocket(s, HOST, port, autoClose);
        }

        @Override public Socket createSocket(String host, int port) throws IOException {
            return delegate.createSocket(host, port);
        }

        @Override public Socket createSocket(String host, int port, InetAddress localHost, int localPort)
                throws IOException {
            return delegate.createSocket(host, port, localHost, localPort);
        }

        @Override public Socket createSocket(InetAddress host, int port) throws IOException {
            return delegate.createSocket(host, port);
        }

        @Override public Socket createSocket(InetAddress address, int port, InetAddress localAddress, int localPort)
                throws IOException {
            return delegate.createSocket(address, port, localAddress, localPort);
        }
    }

    static final class Edge {
        final InetAddress ip;
        final String address;
        final SSLSocketFactory sslFactory;
        long kbps;
        long sampledAt;
        long retryAt;
        int inFlight;

        Edge(InetAddress ip) {
            this.ip = ip;
            this.address = ip.getHostAddress();
            this.sslFactory = new PinnedHostSslSocketFactory(HttpsURLConnection.getDefaultSSLSocketFactory());
        }

        double weight(long now) {
            if (kbps == 0L) return 0.0;
            return Math.pow(0.5, Math.max(0L, now - sampledAt) / HALF_LIFE);
        }

        double score(long now) {
            return kbps * weight(now);
        }
    }

    private final Context host;
    private final ConnectivityManager manager;
    private SharedPreferences history;
    private Set<String> answers = Collections.emptySet();
    private Network network;
    private long expires;
    private List<Edge> edges = Collections.emptyList();
    private Edge best;
    private int requests;
    private int rotation;

    PhotonCdn(Context host) {
        this.host = host;
        this.manager = host.getSystemService(ConnectivityManager.class);
    }

    private SharedPreferences prefs() {
        if (history == null) {
            history = host.getSharedPreferences("photon_media_route", Context.MODE_PRIVATE);
        }
        return history;
    }

    private void save() {
        Network current = network;
        if (current == null) return;
        SharedPreferences.Editor edit = prefs().edit().clear()
                .putLong("network", current.getNetworkHandle())
                .putStringSet("dns", new HashSet<>(answers))
                .putString("pool", joinAddresses(edges))
                .putString("winner", best != null ? best.address : null)
                .putInt("rotation", rotation)
                .putInt("requests", requests);
        for (Edge edge : edges) {
            edit.putLong(edge.address, edge.kbps)
                    .putLong("at." + edge.address, edge.sampledAt)
                    .putLong("retry." + edge.address, edge.retryAt);
        }
        edit.apply();
    }

    private static String joinAddresses(List<Edge> list) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < list.size(); ++i) {
            if (i > 0) sb.append(',');
            sb.append(list.get(i).address);
        }
        return sb.toString();
    }

    private static boolean hasOverlap(Set<String> saved, Set<String> current) {
        for (String ip : saved) {
            if (current.contains(ip)) return true;
        }
        return false;
    }

    private Edge findFastest(List<Edge> list, long now) {
        Edge winner = null;
        double bestScore = -1.0;
        for (Edge edge : list) {
            if (edge.retryAt > now) continue;
            double s = edge.score(now);
            if (winner == null || s > bestScore) {
                winner = edge;
                bestScore = s;
            }
        }
        return winner;
    }

    private void reset(Network active, long now) {
        edges = Collections.emptyList();
        best = null;
        network = active;
        expires = now + RETRY_REFRESH;
        List<InetAddress> dns = CloudflareEdges.resolve(active, HOST);
        if (dns.isEmpty() || manager.getActiveNetwork() != active) return;

        Set<String> nextAnswers = new HashSet<>();
        for (InetAddress ip : dns) {
            String text = ip.getHostAddress();
            if (text != null) nextAnswers.add(text);
        }
        answers = nextAnswers;

        SharedPreferences p = prefs();
        long timestamp = System.currentTimeMillis();
        Set<String> savedDns = p.getStringSet("dns", Collections.<String>emptySet());
        boolean sameNetwork = p.getLong("network", 0L) == active.getNetworkHandle()
                && savedDns != null && hasOverlap(savedDns, answers);

        List<InetAddress> saved = new ArrayList<>();
        if (sameNetwork) {
            String pool = p.getString("pool", "");
            if (pool != null && !pool.isEmpty()) {
                for (String token : pool.split(",")) {
                    if (InetAddresses.isNumericAddress(token)) {
                        saved.add(InetAddresses.parseNumericAddress(token));
                    }
                }
            }
        }
        List<InetAddress> samples = CloudflareEdges.sampleEdges();
        LinkedHashSet<InetAddress> merged = new LinkedHashSet<>();
        merged.addAll(dns);
        merged.addAll(saved);
        merged.addAll(samples);

        int limit = dns.size() + samples.size();
        Set<InetAddress> dnsSet = new HashSet<>(dns);
        Set<InetAddress> sampleSet = new HashSet<>(samples);
        List<Edge> nextEdges = new ArrayList<>(limit);
        int restored = 0;
        for (InetAddress ip : merged) {
            if (nextEdges.size() >= limit) break;
            Edge edge = new Edge(ip);
            if (sameNetwork) {
                long at = p.getLong("at." + edge.address, 0L);
                long age = timestamp - at;
                if (age >= 0L && age <= HISTORY_TTL) {
                    edge.sampledAt = at;
                    edge.kbps = p.getLong(edge.address, 0L);
                }
                long retry = p.getLong("retry." + edge.address, 0L);
                long remaining = retry - timestamp;
                if (remaining >= 1L && remaining <= COOLDOWN) {
                    edge.retryAt = retry;
                }
            }
            if (dnsSet.contains(ip) || sampleSet.contains(ip) || edge.kbps > 0L || edge.retryAt > 0L) {
                if (edge.kbps > 0L) restored++;
                nextEdges.add(edge);
            }
        }
        edges = nextEdges;

        String winner = p.getString("winner", null);
        Edge cached = null;
        if (winner != null) {
            for (Edge edge : edges) {
                if (winner.equals(edge.address) && edge.kbps > 0L && edge.retryAt == 0L) {
                    cached = edge;
                    break;
                }
            }
        }
        best = cached != null ? cached : findFastest(edges, timestamp);
        requests = sameNetwork ? p.getInt("requests", 0) : 0;
        rotation = sameNetwork ? p.getInt("rotation", 0) : 0;
        expires = now + DNS_REFRESH;
        Log.i(TAG, "Media routes=" + edges.size() + " first=" + (best != null ? best.ip : null)
                + " cached=" + (cached != null) + " restored=" + restored);
    }

    synchronized Edge acquire() {
        if (manager == null) return null;
        Network active = manager.getActiveNetwork();
        if (active == null || manager.getDefaultProxy() != null) return null;
        long now = SystemClock.elapsedRealtime();
        if (network != active || now >= expires) reset(active, now);

        long timestamp = System.currentTimeMillis();
        List<Edge> available = new ArrayList<>(edges.size());
        for (Edge edge : edges) {
            if (edge.retryAt <= timestamp) available.add(edge);
        }
        if (available.isEmpty()) return null;

        Edge primary = (best != null && available.contains(best)) ? best : findFastest(available, timestamp);
        if (primary == null) return null;

        requests = (requests + 1) % SAMPLE_INTERVAL;
        Edge candidate = null;
        if (requests == 0) {
            List<Edge> alternatives = new ArrayList<>();
            for (Edge edge : available) {
                if (edge != primary && edge.inFlight == 0) alternatives.add(edge);
            }
            if (!alternatives.isEmpty()) {
                int idx = Math.floorMod(rotation++, alternatives.size());
                candidate = alternatives.get(idx);
            }
        }
        Edge chosen = candidate != null ? candidate : primary;
        chosen.inFlight++;
        return chosen;
    }

    synchronized void finish(Edge edge, long bytes, long ms, boolean failed, String owner) {
        edge.inFlight--;
        if (!edges.contains(edge)) return;
        long now = System.currentTimeMillis();
        if (failed) {
            edge.retryAt = now + COOLDOWN;
            edge.kbps = 0L;
            Log.i(TAG, "Route " + edge.ip + " unavailable");
        } else {
            if (bytes < MIN_SAMPLE_BYTES || ms < 1L) return;
            long speed = bytes * 8L / ms;
            double oldWeight = 0.75 * edge.weight(now);
            edge.kbps = (long) (speed + (edge.kbps - speed) * oldWeight);
            edge.sampledAt = now;
            Log.d(TAG, "Media " + owner + " " + edge.address + " bytes=" + bytes + " ms=" + ms + " kbps=" + speed);
        }
        Edge fastest = findFastest(edges, now);
        Edge previous = best;
        if (previous == null || previous.retryAt > now
                || (fastest != null && fastest.score(now) > previous.score(now) * 1.1)) {
            best = fastest;
            Log.i(TAG, "Next media request prefers " + (best != null ? best.ip : null));
        }
        save();
    }
}
