# Activity result platform comparison on PICO API 36

Run `tests/android/activity_results/run.ps1 -Device <serial>` with ANDROID_HOME,
VENTURE_ANDROID_NDK and JAVA_HOME configured. The test runs in app_process
on the device. It compares Framework dispatchActivityResult and a real
ClientTransaction sent to a controlled IApplicationThread. It exercises
the normal and throwing callbacks, RemoteException and void schedule.

These are isolated Framework controls. The production path is covered by
`tests/android/service_device/run.ps1 -Device <serial> -Suite fallback -HostApk <apk>`.
It checks ActivityThread.deliverResults and Activity.dispatchActivityResult
on the live guest without re-entering StubActivity.onActivityResult.
