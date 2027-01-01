package vros.spatial.input;

import java.util.concurrent.Executor;

/** No-op Horizon/VROS SpatialInputManager shim. */
public class SpatialInputManager {
    public SpatialInputManager() {}

    public interface ControllerCaptureCallback {
        void onControllerCaptureChanged(boolean captured);
    }

    public void registerControllerCaptureCallback(
            Executor executor, ControllerCaptureCallback callback) {}

    public void unregisterControllerCaptureCallback(ControllerCaptureCallback callback) {}

    public void requestControllerCapture(boolean capture) {}
}
