// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import javax.net.ssl.HttpsURLConnection;

/**
 * Ported from arctrl PhotonMedia.kt + PhotonUpstream.kt: attaches beneath
 * Photon's Media3 CacheDataSource so cache hits and keys stay unchanged while
 * real HTTPS GETs to spatial-feeds.interdime.io use PhotonCdn edge selection.
 */
final class PhotonMedia {
    private static final String PHOTON_PKG = "com.interdime.photon";
    private static final String[] TARGET_FIELDS = {"playerA", "playerB", "preloadManager"};
    private static final int CONNECT_TIMEOUT_MS = 3000;
    private static final int READ_TIMEOUT_MS = 8000;
    private static final int HTTP_METHOD_GET = 1;
    private static final int FLAG_ALLOW_GZIP = 1;
    private static final long LENGTH_UNSET = -1L;

    private PhotonMedia() {}

    static void attachIfNeeded(Context host, String guestPkg, ClassLoader guestLoader) {
        if (!PHOTON_PKG.equals(guestPkg) || host == null || guestLoader == null) return;
        final Handler main = new Handler(Looper.getMainLooper());
        try {
            Class<?> api = guestLoader.loadClass("com.interdime.myplayer.PlayerAPI");
            final Field instanceField = api.getDeclaredField("instance");
            instanceField.setAccessible(true);
            final Field[] targets = new Field[TARGET_FIELDS.length];
            for (int i = 0; i < TARGET_FIELDS.length; ++i) {
                Field f = api.getDeclaredField(TARGET_FIELDS[i]);
                f.setAccessible(true);
                targets[i] = f;
            }
            final UpstreamBridge bridge = new UpstreamBridge(guestLoader, new PhotonCdn(host));
            final Set<Object> installed = Collections.newSetFromMap(new IdentityHashMap<Object, Boolean>());
            scheduleAttach(main, instanceField, targets, bridge, installed, 0);
        } catch (Throwable t) {
            Log.w(PhotonCdn.TAG, "Using original Photon network stack: " + t);
        }
    }

    private static void scheduleAttach(final Handler main, final Field instanceField,
                                       final Field[] targets, final UpstreamBridge bridge,
                                       final Set<Object> installed, final int attempt) {
        try {
            Object owner = instanceField.get(null);
            int ready = 0;
            if (owner != null) {
                for (int i = 0; i < targets.length; ++i) {
                    Object player = targets[i].get(owner);
                    if (player == null) continue;
                    ready++;
                    if (!installed.add(player)) continue;
                    String name = TARGET_FIELDS[i];
                    try {
                        Object mediaFactory = getFieldValue(player, "mediaSourceFactory");
                        Object dataFactory = getFieldValue(mediaFactory, "dataSourceFactory");
                        bridge.install(dataFactory, name);
                        Log.i(PhotonCdn.TAG, "Media upstream ready: " + name);
                    } catch (Throwable t) {
                        Log.w(PhotonCdn.TAG, "Original upstream for " + name + ": " + t);
                    }
                }
            }
            if (ready < targets.length && attempt < 200) {
                main.postDelayed(new Runnable() {
                    @Override public void run() {
                        scheduleAttach(main, instanceField, targets, bridge, installed, attempt + 1);
                    }
                }, 100);
            }
        } catch (Throwable t) {
            Log.w(PhotonCdn.TAG, "Cannot attach Photon media sources: " + t);
        }
    }

    private static Object getFieldValue(Object target, String name) throws ReflectiveOperationException {
        for (Class<?> c = target.getClass(); c != null; c = c.getSuperclass()) {
            try {
                Field f = c.getDeclaredField(name);
                f.setAccessible(true);
                Object value = f.get(target);
                if (value == null) throw new NullPointerException(target.getClass().getName() + "." + name);
                return value;
            } catch (NoSuchFieldException ignored) {
            }
        }
        throw new NoSuchFieldException(target.getClass().getName() + "." + name);
    }

    private static Object forward(Method method, Object target, Object[] args) throws Throwable {
        try {
            return args == null ? method.invoke(target) : method.invoke(target, args);
        } catch (InvocationTargetException e) {
            throw e.getTargetException();
        }
    }

    private static boolean isCancelled(IOException error) {
        Throwable cur = error;
        Set<Throwable> seen = new HashSet<>();
        while (cur != null && seen.add(cur)) {
            if (cur instanceof InterruptedException
                    || (cur instanceof InterruptedIOException && !(cur instanceof SocketTimeoutException))) {
                return true;
            }
            cur = cur.getCause();
        }
        return Thread.currentThread().isInterrupted();
    }

    private static final class UpstreamBridge {
        private final ClassLoader loader;
        private final PhotonCdn routes;
        private final Class<?> factoryClass;
        private final Class<?> sourceClass;
        private final Class<?> defaultHttpFactoryClass;
        private final Class<?> baseClass;
        private final Field upstreamField;
        private final Field uriField;
        private final Field httpMethodField;
        private final Field headersField;
        private final Field positionField;
        private final Field lengthField;
        private final Field flagsField;
        private final Method transferInitializing;
        private final Method transferStarted;
        private final Method bytesTransferred;
        private final Method transferEnded;
        private final Set<Object> installed = Collections.newSetFromMap(new IdentityHashMap<Object, Boolean>());

        UpstreamBridge(ClassLoader loader, PhotonCdn routes) throws ReflectiveOperationException {
            this.loader = loader;
            this.routes = routes;
            this.factoryClass = loader.loadClass("androidx.media3.datasource.DataSource$Factory");
            this.sourceClass = loader.loadClass("androidx.media3.datasource.DataSource");
            this.defaultHttpFactoryClass = loader.loadClass("androidx.media3.datasource.DefaultHttpDataSource$Factory");
            this.baseClass = loader.loadClass("androidx.media3.datasource.BaseDataSource");
            Class<?> cacheFactory = loader.loadClass("androidx.media3.datasource.cache.CacheDataSource$Factory");
            this.upstreamField = cacheFactory.getDeclaredField("upstreamDataSourceFactory");
            this.upstreamField.setAccessible(true);
            Class<?> spec = loader.loadClass("androidx.media3.datasource.DataSpec");
            this.uriField = spec.getField("uri");
            this.httpMethodField = spec.getField("httpMethod");
            this.headersField = spec.getField("httpRequestHeaders");
            this.positionField = spec.getField("position");
            this.lengthField = spec.getField("length");
            this.flagsField = spec.getField("flags");
            this.transferInitializing = baseClass.getDeclaredMethod("transferInitializing", spec);
            this.transferInitializing.setAccessible(true);
            this.transferStarted = baseClass.getDeclaredMethod("transferStarted", spec);
            this.transferStarted.setAccessible(true);
            this.bytesTransferred = baseClass.getDeclaredMethod("bytesTransferred", int.class);
            this.bytesTransferred.setAccessible(true);
            this.transferEnded = baseClass.getDeclaredMethod("transferEnded");
            this.transferEnded.setAccessible(true);
        }

        void install(Object cacheFactory, final String owner) throws ReflectiveOperationException {
            if (installed.contains(cacheFactory)) return;
            final Object original = upstreamField.get(cacheFactory);
            if (!defaultHttpFactoryClass.isInstance(original)) {
                throw new IllegalStateException("Unexpected upstream factory: " + original);
            }
            Object wrapper = Proxy.newProxyInstance(loader, new Class<?>[]{factoryClass}, new InvocationHandler() {
                @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
                    Object delegate = forward(method, original, args);
                    if (!"createDataSource".equals(method.getName()) || !baseClass.isInstance(delegate)) {
                        return delegate;
                    }
                    return Proxy.newProxyInstance(loader, new Class<?>[]{sourceClass},
                            new PinnedRequest(delegate, owner));
                }
            });
            upstreamField.set(cacheFactory, wrapper);
            installed.add(cacheFactory);
        }

        private final class PinnedRequest implements InvocationHandler {
            private final Object original;
            private final String owner;
            private HttpsURLConnection conn;
            private InputStream stream;
            private Uri targetUri;
            private Object guestSpec;
            private PhotonCdn.Edge edge;
            private long bytesToRead = LENGTH_UNSET;
            private long bytesRead;
            private long start;
            private boolean opened;
            private boolean failed;
            private Map<String, List<String>> responseHeaders = Collections.emptyMap();

            PinnedRequest(Object original, String owner) {
                this.original = original;
                this.owner = owner;
            }

            @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
                String name = method.getName();
                if ("equals".equals(name)) return Boolean.valueOf(proxy == (args != null && args.length > 0 ? args[0] : null));
                if ("hashCode".equals(name)) return Integer.valueOf(System.identityHashCode(proxy));
                if ("open".equals(name) && args != null && args.length == 1) {
                    Long length = open(args[0]);
                    if (length != null) return length;
                    return forward(method, original, args);
                }
                if (conn != null) {
                    if ("getUri".equals(name)) return targetUri;
                    if ("getResponseHeaders".equals(name)) return responseHeaders;
                    if ("read".equals(name) && args != null && args.length == 3) {
                        return Integer.valueOf(read((byte[]) args[0],
                                ((Integer) args[1]).intValue(), ((Integer) args[2]).intValue()));
                    }
                    if ("close".equals(name)) {
                        close();
                        return null;
                    }
                }
                return forward(method, original, args);
            }

            @SuppressWarnings("unchecked")
            private Long open(Object input) throws Throwable {
                Uri target = (Uri) uriField.get(input);
                if (target == null || !"https".equalsIgnoreCase(target.getScheme())
                        || !PhotonCdn.HOST.equalsIgnoreCase(target.getHost())) return null;
                int port = target.getPort();
                if (port != -1 && port != 443) return null;
                if (httpMethodField.getInt(input) != HTTP_METHOD_GET) return null;

                PhotonCdn.Edge selected;
                try {
                    selected = routes.acquire();
                } catch (Throwable t) {
                    Log.d(PhotonCdn.TAG, "Using system route: " + t.getClass().getSimpleName());
                    return null;
                }
                if (selected == null) return null;

                String rawPath = target.getEncodedPath();
                if (rawPath == null || rawPath.isEmpty()) rawPath = "/";
                String rawQuery = target.getEncodedQuery();
                String file = rawQuery != null && !rawQuery.isEmpty() ? rawPath + "?" + rawQuery : rawPath;
                long position = positionField.getLong(input);
                long specLength = lengthField.getLong(input);
                int flags = flagsField.getInt(input);
                Map<String, String> headers = (Map<String, String>) headersField.get(input);

                edge = selected;
                targetUri = target;
                guestSpec = input;
                bytesRead = 0L;
                bytesToRead = LENGTH_UNSET;
                opened = false;
                failed = false;
                start = SystemClock.elapsedRealtime();

                try {
                    transferInitializing.invoke(original, input);
                    URL url = new URL("https", selected.address, 443, file);
                    HttpsURLConnection c = (HttpsURLConnection) url.openConnection();
                    conn = c;
                    c.setSSLSocketFactory(selected.sslFactory);
                    c.setHostnameVerifier(PhotonCdn.HOST_VERIFIER);
                    c.setConnectTimeout(CONNECT_TIMEOUT_MS);
                    c.setReadTimeout(READ_TIMEOUT_MS);
                    c.setInstanceFollowRedirects(false);
                    c.setUseCaches(false);
                    c.setRequestMethod("GET");
                    c.setRequestProperty("Host", PhotonCdn.HOST);
                    if (headers != null) {
                        for (Map.Entry<String, String> entry : headers.entrySet()) {
                            String k = entry.getKey();
                            if (k != null && !"Host".equalsIgnoreCase(k)) {
                                c.setRequestProperty(k, entry.getValue());
                            }
                        }
                    }
                    if ((flags & FLAG_ALLOW_GZIP) == 0) {
                        c.setRequestProperty("Accept-Encoding", "identity");
                    }
                    if (position > 0L || specLength != LENGTH_UNSET) {
                        String range = specLength != LENGTH_UNSET
                                ? "bytes=" + position + "-" + (position + specLength - 1L)
                                : "bytes=" + position + "-";
                        c.setRequestProperty("Range", range);
                    }
                    c.connect();
                    int code = c.getResponseCode();
                    if (code < 200 || code >= 300) {
                        throw new IOException("HTTP " + code);
                    }
                    Map<String, List<String>> rawHeaders = c.getHeaderFields();
                    if (rawHeaders != null && !rawHeaders.isEmpty()) {
                        Map<String, List<String>> filtered = new HashMap<>();
                        for (Map.Entry<String, List<String>> entry : rawHeaders.entrySet()) {
                            if (entry.getKey() != null) filtered.put(entry.getKey(), entry.getValue());
                        }
                        responseHeaders = Collections.unmodifiableMap(filtered);
                    }
                    InputStream in = c.getInputStream();
                    stream = in;
                    long skip = (position > 0L && code == 200) ? position : 0L;
                    if (skip > 0L) skipFully(in, skip);
                    if (specLength != LENGTH_UNSET) {
                        bytesToRead = specLength;
                    } else {
                        long contentLength = c.getContentLengthLong();
                        bytesToRead = contentLength >= 0L ? Math.max(0L, contentLength - skip) : LENGTH_UNSET;
                    }
                    opened = true;
                    transferStarted.invoke(original, input);
                    return Long.valueOf(bytesToRead);
                } catch (IOException e) {
                    if (isCancelled(e)) {
                        bytesRead = 0L;
                        close();
                        throw e;
                    }
                    Throwable cause = e.getCause();
                    Log.d(PhotonCdn.TAG, "Retry via original source: " + e.getClass().getSimpleName()
                            + " msg=" + e.getMessage()
                            + (cause != null ? " cause=" + cause.getClass().getSimpleName() : ""));
                    failed = true;
                    close();
                    return null;
                }
            }

            private void skipFully(InputStream in, long count) throws IOException {
                byte[] scratch = new byte[4096];
                long remaining = count;
                while (remaining > 0L) {
                    int want = (int) Math.min(scratch.length, remaining);
                    int n = in.read(scratch, 0, want);
                    if (n == -1) throw new EOFException("Unexpected EOF while skipping");
                    remaining -= n;
                }
            }

            private int read(byte[] buffer, int offset, int readLength) throws IOException {
                if (readLength == 0) return 0;
                if (bytesToRead != LENGTH_UNSET) {
                    long remaining = bytesToRead - bytesRead;
                    if (remaining <= 0L) return -1;
                    readLength = (int) Math.min(readLength, remaining);
                }
                int n;
                try {
                    n = stream.read(buffer, offset, readLength);
                } catch (IOException e) {
                    if (isCancelled(e)) {
                        bytesRead = 0L;
                        throw e;
                    }
                    failed = true;
                    throw e;
                }
                if (n == -1) {
                    if (bytesToRead != LENGTH_UNSET && bytesRead < bytesToRead) {
                        failed = true;
                        throw new EOFException("Truncated response");
                    }
                    return -1;
                }
                bytesRead += n;
                try {
                    bytesTransferred.invoke(original, Integer.valueOf(n));
                } catch (Throwable ignored) {
                }
                return n;
            }

            private void close() {
                InputStream s = stream;
                HttpsURLConnection c = conn;
                PhotonCdn.Edge finishedEdge = edge;
                boolean wasOpened = opened;
                boolean hadFailure = failed;
                boolean unread = bytesToRead != LENGTH_UNSET && bytesRead < bytesToRead;
                long elapsed = SystemClock.elapsedRealtime() - start;
                long transferred = bytesRead;

                stream = null;
                conn = null;
                edge = null;
                targetUri = null;
                guestSpec = null;
                opened = false;
                responseHeaders = Collections.emptyMap();

                try {
                    if (s != null) {
                        try {
                            s.close();
                        } catch (IOException ignored) {
                        }
                    }
                    if (c != null && (hadFailure || unread)) {
                        c.disconnect();
                    }
                } finally {
                    if (wasOpened) {
                        try {
                            transferEnded.invoke(original);
                        } catch (Throwable ignored) {
                        }
                    }
                    if (finishedEdge != null) {
                        routes.finish(finishedEdge, transferred, elapsed, hadFailure, owner);
                    }
                }
            }
        }
    }
}
