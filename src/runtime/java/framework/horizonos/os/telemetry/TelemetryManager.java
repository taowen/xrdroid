package horizonos.os.telemetry;

import java.util.function.Supplier;

/** Disabled Horizon OS telemetry manager shim for guest 2D panel apps. */
public final class TelemetryManager {
    private TelemetryManager() {}

    public static int reportPlatformEvent(int eventId, Supplier<?> payloadSupplier) {
        return 0;
    }
}
