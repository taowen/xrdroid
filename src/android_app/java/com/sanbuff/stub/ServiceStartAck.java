// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

/** Main-looper ordering barrier. A ticket identifies one posted message, even
 * when different Service instances have the same Android startId. */
public final class ServiceStartAck implements Runnable {
    private final long ticket;

    public ServiceStartAck(long ticket) { this.ticket = ticket; }
    private static native void complete(long ticket);
    @Override public void run() { complete(ticket); }
}
