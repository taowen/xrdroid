package horizonos.app.volumetricwindow;

import android.os.Bundle;
import android.os.IBinder;

/** No-op Horizon OS volumetric window manager shim. */
public class VolumetricWindowManager {
    public VolumetricWindowManager() {}

    public IBinder getPanelAppVolumetricToken(Bundle options) {
        return null;
    }

    public int getVirtualDisplayId(IBinder token) {
        return -1;
    }
}
