package horizonos.app;

import android.app.Activity;
import android.os.IBinder;
import horizonos.view.VolumetricWindowToken;

/** No-op Horizon OS Activity extension shim. */
public final class ActivityExt {
    private ActivityExt() {}

    public static IBinder getVolumetricToken(Activity activity) {
        return null;
    }

    public static VolumetricWindowToken getVolumetricWindowToken(Activity activity) {
        return null;
    }

    public static void setControlBarExtension(Activity activity, ControlBarExtension extension) {}
}
