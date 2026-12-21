// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Service;
import android.content.Intent;
import android.os.*;
import java.io.IOException;

/** Only parse the manifest here. ART resolves classes from the final image in the guest process. */
public final class XrInspector extends Service {
    private static native String inspect(int fd) throws IOException;
    private HandlerThread thread;

    @Override public IBinder onBind(Intent intent) {
        thread = new HandlerThread("XRDroid-Inspect");
        thread.start();
        return new Messenger(new Handler(thread.getLooper(), msg -> {
            Message result = Message.obtain();
            try (ParcelFileDescriptor apk = msg.getData().getParcelable("apk")) {
                System.loadLibrary("venture");
                String component = inspect(apk.getFd());
                result.getData().putString("component", component);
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
