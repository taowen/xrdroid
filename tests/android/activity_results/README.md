# Activity result transactions on PICO API 36

Run `tests/android/activity_results/run.ps1 -Device <serial>` from the repository
root with ANDROID_HOME, VENTURE_ANDROID_NDK and JAVA_HOME configured. This builds
the production C++ schedule and payload helpers into a probe. Android app_process
runs it on the headset without starting a guest or installing an application.

A real ClientTransaction carries an ActivityResultItem to a test IApplicationThread
that accepts it or throws RemoteException. Verify exactly one call and check the
Intent at this boundary. Also test a void schedule method that throws, null results,
a Parcel round trip and a long common URI prefix. The probe does not launch an
Activity or assert delivery after ActivityThread processes its queue.

A final Activity instantiated without a window receives the production JNI
callback. Simulate restoring the same request after a normal callback and
after an exception following a side effect. Neither may deliver twice.
This does not exercise a live Activity stack or the finish transition.
