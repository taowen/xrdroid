// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.ParcelFileDescriptor;
import android.os.ProxyFileDescriptorCallback;
import android.os.storage.StorageManager;
import android.system.ErrnoException;
import android.system.OsConstants;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;

/** Independent Android file descriptions share a single read-only asset view. */
final class AssetZip extends ProxyFileDescriptorCallback {
    private static final int READERS = 32;
    private final AssetLayout layout;
    private final HandlerThread thread = new HandlerThread("VentureAssetZip");
    private final AtomicInteger remaining = new AtomicInteger(READERS);

    private AssetZip(AssetLayout layout) { this.layout = layout; }

    static ParcelFileDescriptor[] open(Context app, File apk, List<File> obbs) throws IOException {
        AssetZip view = new AssetZip(new AssetLayout(apk, obbs));
        ParcelFileDescriptor[] readers = new ParcelFileDescriptor[READERS];
        try {
            view.thread.start();
            StorageManager storage = app.getSystemService(StorageManager.class);
            Handler handler = new Handler(view.thread.getLooper());
            for (int i = 0; i < readers.length; ++i)
                readers[i] = storage.openProxyFileDescriptor(ParcelFileDescriptor.MODE_READ_ONLY, view, handler);
            Log.i("XRdroid", "Unity asset directory ready, bytes=" + view.layout.directorySize());
            return readers;
        } catch (IOException | RuntimeException ex) {
            for (ParcelFileDescriptor fd : readers) if (fd != null) {
                try { fd.close(); } catch (IOException e) { ex.addSuppressed(e); }
            }
            view.thread.quitSafely();
            view.layout.close();
            throw ex;
        }
    }

    @Override public long onGetSize() { return layout.size(); }

    @Override public int onRead(long offset, int size, byte[] data) throws ErrnoException {
        try {
            return layout.read(offset, size, data);
        } catch (IOException e) {
            throw new ErrnoException("read", OsConstants.EIO, e);
        }
    }

    @Override public void onRelease() {
        if (remaining.decrementAndGet() == 0) {
            layout.close();
            thread.quitSafely();
        }
    }
}
