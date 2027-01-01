package horizonos.supplement.hzplatformclientcore;

/** Base configuration contract for HorizonPlatformCore.setup(HorizonPlatformConfig, String). */
public class HorizonPlatformConfig {
    final String appId;

    protected HorizonPlatformConfig(String appId) {
        this.appId = appId;
    }
}
