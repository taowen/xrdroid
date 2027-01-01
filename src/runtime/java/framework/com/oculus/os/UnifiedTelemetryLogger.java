package com.oculus.os;

import android.content.Context;
import android.os.PersistableBundle;
import java.util.List;

/** Device telemetry entry point with collection and transmission disabled. */
public class UnifiedTelemetryLogger {
  private static final UnifiedTelemetryLogger INSTANCE = new UnifiedTelemetryLogger();

  private UnifiedTelemetryLogger() {}

  public static UnifiedTelemetryLogger getInstance() {
    return INSTANCE;
  }

  public static UnifiedTelemetryLogger getInstance(Context context) {
    return INSTANCE;
  }

  public void init(Context context) {}

  public boolean shouldUseUnifiedTelemetryService() {
    return false;
  }

  public void reportEvent(AnalyticsEvent event, boolean immediate) {
    // Disabled telemetry accepts events without retaining data or contacting a service.
  }

  public void reportEvent(AnalyticsEvent event, boolean immediate, boolean highPriority) {}

  public void reportEvents(List<AnalyticsEvent> events, boolean immediate) {}

  public void reportEvents(List<AnalyticsEvent> events, boolean immediate, boolean highPriority) {}

  public void logExposure(AnalyticsEvent event, boolean immediate) {}

  public void startSession(String sessionName) {}

  public void startSession(String sessionName, String sessionId) {}

  public void stopSession(String sessionName) {}

  public void stopSession(String sessionName, String sessionId) {}

  public void registerFunnel(String funnelName, int secondsToEndSinceLastUpdate) {}

  public void startFunnel(String funnelName) {}

  public void startFunnel(String funnelName, long instanceId) {}

  public void endFunnel(String funnelName) {}

  public void endFunnel(String funnelName, long instanceId) {}

  public void reportFunnelAction(
      String funnelName, String actionName, String tag, PersistableBundle extras) {}

  public void reportFunnelAction(
      String funnelName,
      long instanceId,
      String actionName,
      String tag,
      PersistableBundle extras) {}

  public void reportFunnelTag(String funnelName, String tag) {}

  public void reportFunnelTag(String funnelName, long instanceId, String tag) {}

  public void setAppOverrideInt(String key, long value) {}

  public void setAppOverrideString(String key, String value) {}

  public void setAppOverrideBool(String key, boolean value) {}
}
