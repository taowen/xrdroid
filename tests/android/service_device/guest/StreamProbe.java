// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.fixture;

import android.content.Context;
import android.content.Intent;
import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;

/** Device-only transport check. The payload and both TCP endpoints are local. */
final class StreamProbe {
    static void start(Context context) {
        new Thread(() -> {
            try {
                check();
                context.sendBroadcast(new Intent("com.xrdroid.fixture.PRIMARY_READY")
                        .setPackage("com.xrdroid.fixturehost")
                        .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND)
                        .putExtra("stream", android.os.Process.myPid()));
            } catch (IOException | RuntimeException error) {
                android.util.Log.e("XrServiceProbe", "Loopback stream failed", error);
            }
        }, "fixture-stream").start();
    }

    private static void check() throws IOException {
        InetAddress loopback = InetAddress.getLoopbackAddress();
        try (ServerSocket listener = new ServerSocket(0, 1, loopback);
             Socket reader = new Socket()) {
            listener.setSoTimeout(2000);
            reader.connect(new InetSocketAddress(loopback, listener.getLocalPort()), 2000);
            reader.setSoTimeout(2000);
            try (Socket writer = listener.accept()) {
                if (writer.getPort() != reader.getLocalPort()) throw new IOException("unexpected peer");
                writer.setTcpNoDelay(true);
                InputStream input = new BufferedInputStream(reader.getInputStream(), 257);
                java.io.OutputStream output = writer.getOutputStream();
                for (int size : new int[]{10, 4097, 255, 0}) {
                    byte[] header = (Integer.toHexString(size) + "\r\n").getBytes(StandardCharsets.US_ASCII);
                    // Force a read boundary within the header, independent of TCP coalescing.
                    output.write(header[0]);
                    int first = input.read();
                    output.write(header, 1, header.length - 1);
                    int length = Character.digit(first, 16);
                    if (length < 0) throw new IOException("invalid initial digit");
                    for (int i = 1; i < header.length - 2; i++) {
                        int digit = Character.digit(input.read(), 16);
                        if (digit < 0) throw new IOException("invalid length digit");
                        length = length * 16 + digit;
                    }
                    if (length != size || input.read() != '\r' || input.read() != '\n')
                        throw new IOException("incorrect frame header");
                    byte[] data = new byte[size];
                    for (int i = 0; i < size; i++) data[i] = (byte) (i + size);
                    output.write(data);
                    for (byte value : data)
                        if (input.read() != (value & 255)) throw new IOException("incorrect frame payload");
                }
                writer.shutdownOutput();
                if (input.read() != -1) throw new IOException("unexpected trailing bytes");
            }
        }
    }
}
