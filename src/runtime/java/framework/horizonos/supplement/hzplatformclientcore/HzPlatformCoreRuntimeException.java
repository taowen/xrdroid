package horizonos.supplement.hzplatformclientcore;

/** Exception type referenced by newer Horizon OS Platform client wrappers. */
public class HzPlatformCoreRuntimeException extends RuntimeException {
    private final int code;

    public HzPlatformCoreRuntimeException(int code, String message) {
        super(message);
        this.code = code;
    }

    public HzPlatformCoreRuntimeException(int code) {
        this(code, null);
    }

    public int getCode() {
        return code;
    }
}
