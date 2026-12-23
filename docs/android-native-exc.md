# Android nativeExc audit

The reference APK and Ghidra exports stay outside this repository. Use Python
with pyelftools and androguard installed. The reference SHA-256 check protects
the version-specific ARM64 offsets. The optional exports check compares each
library with the APK before using the symbol in its Ghidra INDEX.tsv.

```powershell
python tools/android/audit_native_exc.py ../recover/sanbuff-1.6.apk --exports ../recover/sanbuff-cpp --candidate $apk
```

The tool prints non-default jump targets and nearby instructions at DEX calls.
Check the invoke registers and follow the callee before inferring behavior.
A switch entry alone does not establish a live caller or lifecycle completion.
The existing exports from sanbuff-cpp/tools/ghidra/DecompileAll.java suffice.
The decompile-native.sh wrapper removes previous output before exporting.

## Dispatch boundaries

| Operations | libnative | libvhost | Role |
| --- | --- | --- | --- |
| 1 | yes | yes | process initialization |
| 13, 14, 20 | yes | default | Activity result, lifecycle, permission result |
| 15, 16 | yes | default | renderer initialization and binding |
| 17, 18, 19, 21, 23 | yes | yes | profile, property and symbol queries |
| 22 | yes | default | service start arguments |

In the reference, StubService.onStartCommand passes the stub, intent and
start ID to operation 22. The libnative ELF branch at 0x7d3e4 calls 0x1981c8
and reaches 0x16c00c. Binding has independent dispatch paths at 0x15c4c4 and
0x166ae4. XRDroid combines role selection in vapp_jni.cpp. The service code
under src/launcher/platform/android/engine_port/service is split by responsibility.

- dispatcher.cpp handles CREATE, START, publication checks and receipts.
- binding_dispatch.cpp tracks in-process requests and Framework bind results.
- stop.cpp handles stop requests, ownership checks and retirement.
- registry.cpp keeps start records, connection state and stop tokens separate.
- process_slots.cpp tracks leases for the Android process roles.

The XR adapter uses Android's registered stub for cross-process entry and
publishes the target Binder through the system. In-process clients can reuse a
live registration or create a sibling in a verified worker. A cold Activity
process, opaque binding flags and some background callers still require the
system route. The original remote IStubService transactions are not reproduced.
The launcher also lacks the reference desktop profile editor and its direct
DEX calls. Keep these differences separate from engine switch coverage.

See [headset regression tests](../tests/android/service_device/README.md)
for real Android lifecycle, binding, ordered broadcast and receipt checks.
