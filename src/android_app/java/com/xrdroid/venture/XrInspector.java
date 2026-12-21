// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Service;
import android.content.Intent;
import android.os.*;
import android.content.res.Resources;
import android.content.res.Configuration;
import android.content.res.loader.ResourcesLoader;
import android.content.res.loader.ResourcesProvider;
import java.io.IOException;

/** Only parse the manifest here. ART resolves classes from the final image in the guest process. */
public final class XrInspector extends Service {
    private static native boolean inspect(int fd, Resources resources, Bundle result) throws IOException;

    private void inspectArchive(ParcelFileDescriptor apk, Configuration configuration, Bundle result) throws IOException {
        // This isolated service owns a single request. Apply the launcher's
        // configuration without adding guest resources to any launcher process.
        Resources resources = createConfigurationContext(configuration).getResources();
        ResourcesLoader loader = new ResourcesLoader();
        try (ResourcesProvider provider = ResourcesProvider.loadFromApk(apk)) {
            loader.addProvider(provider);
            try {
                resources.addLoaders(loader);
                result.putBoolean("panel", inspect(apk.getFd(), resources, result));
            } finally {
                resources.removeLoaders(loader);
                loader.removeProvider(provider);
            }
        }
    }
    private HandlerThread thread;

    @Override public IBinder onBind(Intent intent) {
        thread = new HandlerThread("XRDroid-Inspect");
        thread.start();
        return new Messenger(new Handler(thread.getLooper(), msg -> {
            Message result = Message.obtain();
            try (ParcelFileDescriptor apk = msg.getData().getParcelable("apk")) {
                XrRuntime.restrict("inspector");
                inspectArchive(apk, msg.getData().getParcelable("configuration"), result.getData());
            } catch (Exception | LinkageError e) {
                result.getData().putString("error", e.toString());
            }
            try { msg.replyTo.send(result); } catch (RemoteException ignored) {}
            return true;
        })).getBinder();
    }

    @Override public void onDestroy() {
        if (thread != null) thread.quitSafely();
        super.onDestroy();
    }
}
