package com.oculus.os;

import android.os.PersistableBundle;

/** Event contract used by the device telemetry client. Collection is disabled. */
public class AnalyticsEvent {
  private final String moduleName;
  private final String name;

  public AnalyticsEvent(String name) {
    this(null, name);
  }

  public AnalyticsEvent(String name, float sampleRate) {
    this(null, name);
  }

  public AnalyticsEvent(String moduleName, String name) {
    this.moduleName = moduleName;
    this.name = name;
  }

  public AnalyticsEvent(String name, PersistableBundle extras) {
    this(null, name);
  }

  public AnalyticsEvent(
      String moduleName,
      String name,
      PersistableBundle extras,
      PersistableBundle internalUseParams) {
    this(moduleName, name);
  }

  public String getName() {
    return name;
  }

  public String getModuleName() {
    return moduleName;
  }

  public PersistableBundle getExtras() {
    return new PersistableBundle();
  }

  public PersistableBundle getInternalUseParams() {
    return new PersistableBundle();
  }

  public boolean shouldLog() {
    return false;
  }

  public boolean isSamplingConfigDownloaded() {
    return false;
  }

  public boolean isEventInSamplingConfig() {
    return false;
  }

  public float getSamplingRate() {
    return 0.0f;
  }

  public long getTime() {
    return 0L;
  }

  public void logEvent() {}

  public void logEvent(boolean immediate) {}

  public void reportEvent() {}

  public void reportEvent(boolean immediate) {}

  public AnalyticsEvent setExtra(String key, Object value) {
    // Do not retain or serialize payloads when collection is disabled.
    return this;
  }

  public AnalyticsEvent setExtra(String key, boolean value) {
    return this;
  }

  public AnalyticsEvent setExtra(String key, int value) {
    return this;
  }

  public AnalyticsEvent setExtra(String key, long value) {
    return this;
  }

  public AnalyticsEvent setExtra(String key, float value) {
    return this;
  }

  public AnalyticsEvent setExtra(String key, double value) {
    return this;
  }

  public AnalyticsEvent setInternalUseParam(String key, Object value) {
    return this;
  }

  public AnalyticsEvent setInternalUseParam(String key, boolean value) {
    return this;
  }

  public AnalyticsEvent setInternalUseParam(String key, int value) {
    return this;
  }

  public AnalyticsEvent setInternalUseParam(String key, long value) {
    return this;
  }

  public AnalyticsEvent setInternalUseParam(String key, float value) {
    return this;
  }

  public AnalyticsEvent setInternalUseParam(String key, double value) {
    return this;
  }

  public AnalyticsEvent setUslv2() {
    return this;
  }

  public AnalyticsEvent setUslv2(boolean enabled) {
    return this;
  }

  public AnalyticsEvent setXplatTagForInternalUse() {
    return this;
  }

  public AnalyticsEvent setTime(long timeMs) {
    return this;
  }

  public AnalyticsEvent setHasDownloadedSamplingConfig(boolean value) {
    return this;
  }

  public AnalyticsEvent setIsEventInSamplingConfig(boolean value) {
    return this;
  }

  public AnalyticsEvent setShouldSampleThisEvent(boolean value) {
    return this;
  }

  public AnalyticsEvent setSamplingRate(long rate) {
    return this;
  }

  public AnalyticsEvent setSamplingRate(float rate) {
    return this;
  }

  public AnalyticsEvent setReactNativeTagForInternalUse() {
    return this;
  }

  public AnalyticsEvent setNtTagForInternalUse() {
    return this;
  }

  public AnalyticsEvent setBloksTagForInternalUse() {
    return this;
  }
}
