# Android component lifecycle on a headset

Run `./tests/android/service_device/run.ps1 -Device <serial> -Suite binding -HostApk <apk>`
on a device with Venture stopped. The fixture runs in :stub1 to load libnative.
Two alpha connections must share a PID. Beta and the unnamed binding each
need a separate worker. A local Binder checks the rewritten transaction code,
tokens, connection mapping, flags, caller package and user, plus unchanged forwarding
for another package. An implicit bind from the unnamed worker must reach a
second service in that same PID and return its guest component name. The
fixture checks virtual process selection only. All workers share the host UID.

The activity fixture publishes a private image stamp. A stale ID must
fail without leaving a lock. An independent toybox flock process checks
exclusive access before launch and shared-only access after launch
(`image-pinned`). In `lateprovider`, `worker-pinned` checks this again
after the cold Service starts but before the panel starts.

During Application.onCreate the guest compares package, application
and nested Service application metadata with the live UID, data roots,
APK and library location. The package must retain its default process
and Probe its :worker declaration. Search XrServiceProbe for
`package paths verified` in both the panel and the worker.

In the panel fixture, Inbox sends explicit local mail with an action,
category and marker. Check for `Local panel receiver scheduled` and
the Framework scheduling event for Entry$PanelMail in the same PID.
The guest rejects leaked routing flags or session fields. A subsequent
send from the instrumentation process still uses the manifest stub.

Use `-Suite panelrollback -HostApk <apk>` for the failure path in the
numbered panel process. The runner reserves Act1, starts the managed
fixture and makes Application.onCreate throw. It checks that the panel
flag is clear and the host LoadedApk has no XrStubRoutes receiver left.
The independent control receiver on the host must still run exactly once.
Use `rollback` for the unnumbered stub and `panel` for successful reuse.

The `common-dispatch` event verifies reserved and out-of-range nativeExc
commands, invalid name arguments and the missing-property response. Look
for it before `host-dispatch` in service and `fallback-dispatch` in fallback
to confirm the checks ran against both engine libraries.

Install a development build of com.xrdroid.venture signed with the same keystore as the probe.
Use an idle device. Android instrumentation starts a new target process and ends it after testing.
The script requires ANDROID_HOME, JAVA_HOME, VENTURE_APK_KEYSTORE, VENTURE_APK_KEYSTORE_PASS,
VENTURE_APK_KEY_ALIAS, SDK platform 36, build tools 36.0.0 and adb.

    ./tests/android/service_device/run.ps1 -Device <adb-serial>

The guest Probe checks in Service.onCreate that the Application and
Service expose the same ApplicationInfo. On the headset it requires distinct
dataDir and deviceProtectedDataDir paths for the guest package.

Use `-Suite immersive` and `-Suite quest` on a PICO headset with a configured
windows-android-arm64 build and VENTURE_ANDROID_NDK. The runner links an
arm64 guest library against the loader extracted from HostApk and reads
OPENXR_SOURCE_DIR from CMakeCache.txt for its headers. Both suites reserve
slot 1 in the separate fixture host and launch its XrImmersiveActivity.
The probe checks both component names, both Applications, guest loader and
data directory, intent categories and the create/resume/pause/destroy sequence.
A separate render thread creates an OpenXR instance, queries the headset,
creates an ES3 session with a pbuffer and enumerates swapchain formats.
On READY it begins the session. Each renderable frame clears a 128 by 128
swapchain image, checks a center pixel and submits a view-space quad for
both eyes. Only successful xrEndFrame calls with that layer count toward
the required three submissions. At least one must occur in VISIBLE or
FOCUSED. Empty frames for shouldRender=false are counted separately.
The worker requests exit, waits for STOPPING and ends the session before
finishing the Activity. An eight-second event-loop deadline and the
runner's twelve-second callback timeout bound the observation. Run on
a headset where the immersive process can become visible.

The immersive guest declares pvr.app.type=vr. The quest variant removes
that declaration and packages the candidate's implicit Quest layer manifest
and library. PID-specific log checks require the host Application to remain
current, zero or one loaded layers respectively, and confirmation of the
Android window owner for Quest. These tests build the selected guest image
directly. They do not exercise import or automatic adapter selection.

Use `-Suite renderer` to invoke NC15 in an isolated :wvr0 fixture process.
It checks profile roots, repeated setup, a similarly named directory and a
long search path. A blocked profile exercises rollback for absent, empty,
populated and already matching paths. Context fixtures cover a missing
data directory and a legitimate data directory ending in /files.
The :wvr0 check renderer-invalid-bind-clean passes an incorrect owner
and invalid Chromium class names to NC16. Each rejection must leave
LD_LIBRARY_PATH unchanged and the rejected profile directory absent.
The same process uses an attached stub to exercise a missing provider
service, a blocked profile directory, a retry and a duplicate bind.
The NC1 package and library path must survive all rejected requests.
The renderer-preflight event requires zero additional isolated bind attempts
for a blocked directory and profiles of 64 ASCII bytes or 22 three-byte
characters. A 63-byte profile must reach the selected provider exactly once.
The fixture inspects the delivered Intent and checks the original routing
extras remain on the caller's Intent.
The renderer-binding-recovered check injects onBindingDied on the real
connection, waits for child Binder death and retries on the main thread.
Late callbacks on the old connection must leave the replacement alive.
The :wvr1 stub uses a separate profile through NC16.
This starts an isolated child of the current system WebView provider.
The fixture requires Chromium's IChildProcessService descriptor and a
Binder death notification after unbinding. No webpage is opened.

`-Suite webview` runs the guest Activity and loads local HTML on the first
ordered delivery. It waits for the same Activity process to report an
attached WebView with the expected title, positive content height and a
visual state callback before sending the second delivery. It does not
invoke the renderer stub directly or require a network connection.
The panel guest also verifies the process name in Application.onCreate
and Activity.onResume. Its manifest Service and explicit receiver must
report the Activity PID and observe the same Application. The Service
also checks its class loader and calls stopSelf before the ordered
broadcast checks. Look for panel-service and panel-mail in the trace.
The panel also sends three package broadcasts twice, registering the
same listener first via Application and then via Activity. Expect
panel-broadcast/42/54/42/42/54/42. A registered-only send ends at 42,
normal delivery continues to the manifest receiver at 54, and a synchronous
abort stops at 42. The callback checks the guest Context and original filter.
The runner also checks that the default guest did not route through NC16.

`-Suite webroute` saves the per-app renderer checkbox through the profile
editor without changing the default device profile. It runs the same local
page and ordered callbacks, checks the guest PID against slot 0 routing
and requires an NC16 SandboxedProcessService0 binding in the test interval.
All four renderer services must be in the fixture manifest. The standalone
renderer suite also checks slot selection for suffixes 0, 1, 2, 3, 4 and 99.

`-Suite paths` checks APK-relative
and explicit library paths in :stub1, rejects oversized or multi-component
values, and queries the selected package through NC1 after rejection.
Both suites repeat NC1 with another Context after selection. They check
the package and reject creation of a second virtual directory, then
restore the original environment before leaving.

Use `-Suite diagnostics` after one minute of device uptime. It runs in a
fresh fixture host, forwards a synthetic crash to a test delegate and
blocks only the fixture main looper for 12.5 seconds with no Activity.
It checks both private reports before fixture removal. It also injects a
bootstrap IOException followed by failed and late successful reentry.
The original stage and cause must be reported once. A stale draw must
leave the new launch pending and a successful restart must preserve the
previous process's failure. `-Suite dex` checks
that the :dex process publishes the Application and skips directory setup,
crash handler installation and watchdog startup.

PowerShell packages an uninstalled fixture APK inside an instrumentation APK. The runner
executes all lifecycle assertions on Android, using XrStubRoutes and the real worker process.
The default service suite installs only the runner and removes it after the run.
It never selects an application from the private library.

Use `-Suite provider -HostApk <apk>` to force worker Application failure
after importing the Activity process's primary provider. The worker
acquires the actual transport and records the Framework authority entry
and Binder reference. A main-thread callback queued before process
retirement reports whether both entries were removed. The runner requires
`remote-rollback`, a surviving local provider and no guest service start.
The successful counterpart runs under `-Suite fallback`. Look for
`provider-owner` and the matching worker destruction. Both suites use the
isolated fixture host. The provider test deliberately logs a startup error.
Both require `framework-holder`: an unrelated session gets no publication,
and the current session publishes the same object found in the source
ActivityThread record. The recipient checks the actual remote Binder,
authority, process and owning ApplicationInfo against the original
provider's reply. The target Service must not receive the routing extra.

Use `-Suite connectivity -HostApk <apk>` on a device with a stable default
network and INTERNET capability. This suite adds ACCESS_NETWORK_STATE
and INTERNET to the fixture host and guest. It checks getActiveNetworkInfo,
getAllNetworkInfo and getNetworkCapabilities from the Application, Activity,
started panel Service, receiver and a separately bound Service. A default
network callback must match the host network handle. Look for network-host
and network-bind with a different PID from actstub1. Both Services query
the network in onCreate and must retain the same manager through the
first start or bind. The installed Application in each process must keep
its separate manager. Look for XrServiceProbe's service network created
and retained messages in each PID. No external server is contacted.

The Activity and bound worker independently transfer four length-prefixed
frames over loopback TCP. The reader consumes the first hexadecimal digit
before the writer sends the rest of the header. Both check the delimiter,
every payload byte (including a 4097-byte frame) and EOF. Require
`stream-panel` and `stream-worker` with the corresponding process IDs.
This checks socket I/O and framing only. It does not exercise a remote
service, TLS, HTTP decoding or a guest's network library.

After the runner binds the remote Service, it asks the panel's registered
receiver to query First, Last and Last's secondary authority directly.
All three calls must identify the same worker. No guest Service or manifest receiver
request is sent back to the panel. Check that `worker-publication/P/W`
reports the panel PID P and the same PID W as `network-bind/W`. A missing
holder yields -1 even if the worker installed both providers successfully.

The same test creates a low-importance channel in the isolated fixture
Application and queries it through each Service during onCreate and
the first start or bind. Check for `service manager owner` in both PIDs.
Notification and alarm managers must match the Application managers.
The fixture does not post a notification or schedule an alarm.

Use `-Suite retryregistration -HostApk <apk>` and `-Suite retryservice -HostApk <apk>`
to interrupt the initial receiver publication. The isolated fixture makes
its own pool file read-only in Application.onCreate. The first component
restores write access and verifies that the lease still contains only the
session or the original raw rows. The child Activity checks the committed
header before any panel Service runs. In the service-only suite the first
onBind checks both registered rows before the registered-only MAIL probe.
Expect retry-child or retry-service and the usual routing checks.

Use `-Suite panel -HostApk <apk>` for a main process with zero NC1 actions.
Only the primary filter is removed from the test APK. Its explicit receiver
and started Service must both report the Activity PID. Dynamic listeners
still return 42 for all six sends. The runner checks that a stale session,
another profile and another slot cannot claim this owner. The second phase
stops only the isolated fixture host, verifies the session header remains
on disk and rejects that stale owner after its kernel lock disappears.

Use `-Suite lateprovider -HostApk <apk>` to reverse the launch order.
A normal foreground host Activity starts Probe before the guest panel
exists. The first private authority lookup must miss. The panel then
starts the same Probe, which must see its newly published Primary. After
the panel process exits, Probe must resolve the replacement Primary.
The PID and UUID in early-worker, panel-provider and restored-provider
must identify the same worker and Service across all three lookups.
Use `-Suite lateempty -HostApk <apk>` to disable both local worker
providers. This requires attach/app instead of attach/First/Last/app
before any remote holder arrives. The isolated launcher publishes a
second selection of the same package for the cold worker launch and
restores the first selection before launching the panel. For that
worker PID, check for deferred NC1 archive selection and no early lookup.
The matching-session lateprovider control requires the opposite.

The activity, lateprovider and lateempty suites verify two-way private
content notifications. In the late suites Probe subscribes before the first
panel exists. It must receive a single ordered b,a update from each panel
PID, including after replacement, without registering again. The panel
also observes an insert notification originating in the worker. Compare
panel-observer and worker-notify PID pairs. The fixture sends changes
for a stale session and a different profile and checks for no callback
before the valid second update. Probe unregisters after that update and
asks Primary to notify once more. No third event may arrive within 500 ms.

Use `-Suite activity -HostApk <apk>` for the numbered panel probe. It
publishes a fixture in a separate UID, reserves slot 1, launches
StubActivityAct1 and waits for the guest Activity to report its PID.
The fixture packages have conflicting string resources. The host must
still resolve its own value after manifest parsing, and the guest must
resolve its value on resume. The guest Application's notification manager
creates a channel named for the Activity PID. The Activity and the runner
in the installed host process must both read it. The runner deletes the
channel without posting a notification. The Application sets fr-CA, the Activity
checks the returned list and guest resource configuration, and the
Application restores the original setting. The runner checks its own
installed package's locale list after this round trip.
Inbox also registers two paths on its private Primary provider, notifies
them in reverse order and checks one ContentObserver batch in input order.
Overlapping path and subtree registrations retain both matches. The
fixture checks self suppression, independent self delivery and removal.
Look for `observer batches [other8/ba, other0/bb, other2/aa] independent=[self/1]`
in both the initial and restored panel processes.
On the second direct send Inbox launches an ordinary host Activity for
result 98. Inbox records its PID in guest instance state and asks Android
to release its stopped record before terminating its own fixture process.
The runner waits for the kernel lease to clear, finishes the cover and
requires Android to restore the task without another slot reservation.
The replacement must return the old PID from the Bundle, report a new
PID shared by its Activity, Service and explicit receiver, publish the
primary filter and reproduce the six ordered results. The cover returns
RESULT_OK and action panel-result. Inbox must report both PIDs and the
original result payload. Look for restored-panel and restored-result.
The first registered send also starts Probe in the separate worker and
queries the panel's primary provider. After task restoration the same
Probe must read the new panel PID and Application identity through the
same authority. Compare panel-provider and restored-provider. The panel
PID must change while the worker PID and service UUID must stay fixed.
The WebView probe shares the initial sends but keeps its renderer alive.
Two direct registered-only sends must both return 54 from asynchronous
completion. The receiver checks the Activity PID, Application identity,
stable ContextImpl, class loader, host operation package, guest package,
archive metadata and a preference written by the Activity. The rollback
suite registers a live host receiver before launching the guest. Guest
receivers registered during attachBaseContext and onCreate must both be
absent from a registered-only ordered broadcast after startup fails. The
host must still receive it exactly once. The suite also primes the guest
package cache, fails Application.onCreate and
checks that the original NC1 manager stays installed and guest package
lookup is cleared. Both rollback and fallback start without the fixture
provider. After failed startup the provider must be absent from the
component, binder and authority indexes. After successful startup those
three indexes must identify the same record. Both suites also check that
ActivityManager guest routing starts inactive, is withdrawn on failure,
and remains active after a successful launch. The fallback suite checks
the same package manager object in both
ActivityThread and the host manager before launching the guest, then
verifies that Application creation preserves it.

The service suite first binds the system stub with the session removed.
It requires a null binding and no guest callback, then runs a valid
bind-first scenario in the same PID. Look for cold-null followed by bind-first in events.
Check worker logs for nativeExc(1) worker publication observer=1 before
guest preparation and Framework CREATE.

The service suite opens the private profile screen for the default profile
and p1. It checks the rendered native summaries, script availability and
the missing library and inert non-ELF archive cases. No script is executed.
The profile-picker-all-10 event exercises the real picker and save button
for p1 through p9 and then p0 in a fixture-only library directory. Each
save must reach the launcher's configuration reader and preserve an
unrelated quota. A malformed file must survive a rejected save unchanged.

The fixture retains the Service.mToken observed in onCreate. Each signal and
the local reservation must use the identical object. It also records a fresh UUID per instance and checks the main looper, dynamic receiver
registration and the ActivityThread stack for CREATE, ARGS and STOP. The runner exercises
bind-first and start-first reuse, stopping while bound, two connections with the same filter,
and rejection of an incorrect stopSelfResult ID followed by a valid self-stop.
In both start orders the same bound instance promotes itself with an
explicit dataSync notification and then calls stopForeground. The guest
checks getForegroundServiceType at both steps. The runner requires
foreground/true followed by foreground/false from the installed slot in
the same PID, and removes the per-instance fixture channel.
During mixed binding the worker first creates an immutable broadcast
PendingIntent through an SDK-style ContextWrapper reporting the guest
package. The runner supplies the expected host package. The worker checks
the system-reported creator package and UID and the original destination,
sets and cancels an inexact non-wakeup alarm via the guest Application,
then cancels the sender without sending it.
The worker then calls the real native reservation and
dispatch methods. It tries a cloned Intent, the reserved object and a replay
with one token. Only the reserved object may succeed, exactly once. The
cached Binder must match the live service and the initial client must survive
the probe's release. Look for reservation-connected and reservation-checked.
The same worker also passes a local-only envelope for a sibling to
nativeExc(22). It expects the usual boxed restart policy, then an
orphan-barrier event from the original service. An unexpected sibling
START with id 991 before that barrier fails the test.
The two-client scenario expects the same Binder object and a single final unbind.
A passing instrumentation run prints status=PASS and INSTRUMENTATION_CODE: -1.

For transaction diagnostics, correlate Framework start, Framework stub receipt,
Framework target receipt and Framework publication by ticket in the worker log.
Publication state 1 means both the instance and its available creation metadata matched.
A receipt records a returned call to serviceDoneExecuting. The queue barrier by itself
does not establish this. Neither event proves a particular system-server implementation.

The sibling scenario starts two classes in one worker, stops only the first,
restarts both, then stops their shared test stub. The surviving sibling must
keep its original UUID and the recreated class must receive a new one.
Check for two Framework retirement lines with source=transaction in the
worker log. The onDestroy fallback runs one main-looper turn later.

The delayed-connection case holds the client executor until the guest START
arrives. It checks the start ID in the worker slot before resuming the client.
The burst case issues six starts without waiting between calls. It checks the
instance ID and increasing start IDs on every callback, and the shared slot
only on the last callback because earlier ARGS may trail later host receipts.

The runner checks its own Android service registration through ActivityManager.
The stub must be started before stopping a started guest, disappear after
the final guest releases it, and remain started while a sibling still runs.
The query uses a deprecated API restricted to the caller's own services.

The rebind-filters case deliberately changes the delivered Intent action and
removes an extra inside the guest callback. It checks distinct binders for
different filters, reuse with updated extras on rebind, release ordering,
and destruction only after the last filter is released.

The null-binding case requires onNullBinding with the guest component and
then unbind and destroy for the same instance. For publication diagnostics
check "Framework published target binder=false" in XrGame. Android publishes
the guest result through the original system registration.

The guest records the first ActivityThread handler on the callback stack.
The runner requires handleBindService for bind and rebind, and
handleUnbindService for unbind and every filter release. The final two
fields mark ActivityThread$H.handleMessage on the onCreate stack and the
current callback stack respectively. Binds and releases require both flags.
The runner requires queued creation even on bind-first creation.
overlapping-clients submits three requests before awaiting any callback,
releases the middle client, then verifies a shared Binder and one lifecycle
for the surviving pair. The point of cancellation in the worker is not fixed.

cancel-during-bind uses a two-way ResultReceiver handshake. The guest
pauses inside onBind for at most two seconds. The client unregisters before
allowing the callback to return. Require one release and destroy and check
for late Binder and null-binding callbacks after the stub is gone.

Run the independent ordered broadcast diagnostic with `-Suite ordered`. Pass
`-HostApk <path>` to choose a different host APK. The script copies the host DEX,
assets and native libraries into a temporary package with a minimal manifest.
Its separate UID publishes the fixture session through XrRuntime.select and runs
the real service and receiver workers. The script removes both test packages
after the run. It never changes the selected session of com.xrdroid.venture.
The ordered suite first exercises the real native receiver claim with a
different owner, the exact owner, a replay and an empty pending Intent.
A partial publication keeps its owner across a claim and a null callback.
Publishing the missing Intent then allows exactly one complete claim.
The returned Intent must be a distinct copy. Replacing a primitive extra
on the source must leave the copy unchanged and vice versa. The runner
then alternates two owners for 64 claims, checks sequence numbers,
and compares the live XRReceiver thread before and after the loop.
Expect receiver-snapshots-64 and worker-reused in the ordered trace.
Use threadtime logcat to compare the XrGame "Receiver worker attached"
TID with the Venture "Framework schedule scheduleReceiver" TID per PID.
These must match for both dedicated and service workers. The XrServiceProbe
mail handler trace must instead have the main TID (equal to its PID).
Both ordered manifest receivers check their Looper, including the async
continuation. An accepted enqueue alone does not establish callback success.
On PICO API 36, the guest records its attachBaseContext stack and rejects
bootstrap nested in StubReceiverBase.onReceive. Check XrGame in both
workers for finishReceiver consumed stub queued=true on a hit and
queued=false on the unknown action. A miss must preserve 35/untouched.
The action-only case reads the selected process rows and probes the
16th and 17th distinct actions, after class and permission. A classless
send must deliver the former (61) and preserve the seed for the latter
(35). An explicit Mail must still receive the latter (61). CHAIN hits
Mail (61) in row order unless explicitly addressed to FirstMail (62).
Do not infer table positions from numeric suffixes in the fixture XML.
The observer can receive a completion from QueuedWork. The actual guest
bootstrap and callback must still run on the main thread.
It runs seven ordered target callbacks in a dedicated receiver worker
and seven in a bound service worker. Each group covers a flat action-only
envelope, explicit sync, implicit async, three deliberate failures and an
async follow-up. A separate unknown action leaves the original seed intact.
The fixture requires a plain Intent, ReceiverRestrictedContext, matching
Application, process, class loader and no XR routing or provider fields.
The receiver's LayoutInflater must hold the same guest Application as
getApplicationContext(), including when the inflater was cached earlier.
Application.onCreate must register and unregister an ACTION_TIME_TICK listener.
The onReceive context must reject the same two-argument call with
ReceiverCallNotAllowedException. Check both roles because a cold bootstrap
can accidentally retain the stub's restricted context for the worker lifetime.
The service worker also checks that the live Service owns that Application.

After each group the receiver sends itself an explicit unordered broadcast
using the worker Application. Both callbacks must run on the same worker
PID and main looper with the expected Application, component and foreground
flag. The received Intent must contain no private routing keys. The runner
rejects duplicate callbacks and records relay-dedicated and relay-service.

In each role the worker also originates an explicit ordered broadcast.
The target finishes asynchronously with 42/delivered/8. The final callback
uses a dedicated HandlerThread and takes its result with goAsync. A second
send to an absent component must return 41/initial/7 exactly once. Both
callbacks verify the original filter, payload, Application and thread.

The guest alone defines Probe.Payload. Explicit and chained deliveries
read value 40 from the Intent and 41 from initial result extras. FirstMail
returns 43 asynchronously. Mail returns 42, and a miss preserves 41.
Registered receivers read 51 and return 52 through goAsync. The final
callback checks both parcels in the guest before sending a primitive
summary to the runner. Expect 52/52/41/52/52/53/41 for each dynamic sequence.
FirstMail checks its component, clears it and adds a private firstOnly
extra. Mail must see its own component without that extra. The final
callback must retain the original filter without the mutation.

FirstMail also calls PendingResult.abortBroadcast after goAsync. In both
workers the abort case must return 43/first/9 with the first receiver's
Parcelable. With FLAG_RECEIVER_NO_ABORT the same call must allow Mail to
return 42/delivered/8. The runner checks for a duplicate after each send.
These cases cover two manifest receivers in one process.

The fixture worker installs a Handler.Callback before the first scheduled
delivery. It calls H.handleMessage for FirstMail and returns true, while
Mail takes the ordinary path. The chain and abort cases must still work.
During chain, FirstMail also requests a nested schedule with an Intent
that throws from setComponent on the receiver worker. The fixture holds
the published ActivityInfo strongly and checks for immediate removal and
the identical exception before finishing its real result. Look for
`rejected receiver row removed` in both process roles.

The ordered guest is packaged with hardware acceleration disabled.
FirstMail reads the actual ReceiverData.info via goAsync. It checks
ActivityInfo.flags == 0x200 and the package as processName, then checks
the distinct delivery ApplicationInfo keeps the worker process, UID and
APK path and adds only FLAG_HARDWARE_ACCELERATED. The live Application
must still have that bit clear.

FirstMail also shares its name with an activity alias. Its actual
ReceiverData must carry the target, theme, portrait orientation and
configuration mask. Mail has no alias and must not inherit that target.
The fixture overrides Application accessors only during the first
PendingResult.finish. throwManager and nullManager must both deliver
the description marker 12345 from Application.getApplicationInfo.
foreignInfo also changes the UID and must lose the marker. bothMissing
returns no fallback and must complete once with 43/first/9. The next
ordinary chain must still reach Mail. Run these in both worker roles.
The fixtures do not inject an exception inside a live PackageManager.

The staleOwner case temporarily clears the fixture Application's
mLoadedApk only during PendingResult.finish and restores it in finally.
It never calls abortBroadcast. The detached owner must end the chain
with 43/first/9 exactly once. The immediately following chain must reach
Mail with 42/delivered/8 in both dedicated and service workers.

A timeout with BadParcelableException in OrderedReply points to the final
callback loader. Check the device Parcel and XrGame logs for the stack.

For a package-scoped broadcast the fixture declares FirstMail after Mail,
with two matching filters and a higher priority. The unordered test expects
one event per receiver in either order. In the ordered test FirstMail
finishes asynchronously with 43/first/9. Mail must see those values and the
sender PID even though the sender overwrites that extra after sending.
The final callback then receives 42/delivered/8. An unmatched action and
FLAG_RECEIVER_REGISTERED_ONLY must each return the initial 41/initial/7
without invoking manifest receivers. No dynamic receiver is installed for
these two checks.

The one-route-per-process check wraps the sender Context so only its
first ActivityManager lookup succeeds. For each delivery mode the first
CHAIN must route both receivers to the same bound service and the next
CHAIN must perform a fresh lookup. It inspects the outgoing intents before
the ordinary fixture sends exercise real Framework callbacks.

The NC1 check uses the host Context directly with REGISTERED_ONLY,
without a stub component or routing extras. MAIL must finish asynchronously
with 53. DATA_ONLY lacks its required scheme and must preserve 42. CHAIN
must reach Mail and FirstMail once each, including when both receiver and
service workers are live. This checks registrations created by NC1 before
any guest call to registerReceiver.

Between the two worker phases, a bind without TARGET_SESSION starts the
service process and returns a null binding. While that connection is held,
both the system registered-only send and a private ordered send must still
reach the dedicated receiver. Look for cold-null, nc1-dedicated and
cold-receiver-fallback. The first valid bind must use that same service PID
before the nc1-service checks run.

The ordered suites then start the bound service and release the client.
On B3110 look for started-mail/300 after unbind. The stub must still be
started, and an explicit ordered MAIL must use the same Application
observed at bind. Both the dedicated and service processes report the
same logical process name, so comparing those names alone is insufficient.
An explicit stop must remove the instance and its system stub.

The ordered suite reserves the service with the fifth and eighteenth
actions swapped in its private copy. The dedicated receiver retains the
original order. A registered-only send to the fifth action must return
partial/61 both before and after binding the service. Its absence from
the service's first sixteen entries must not suppress the dedicated
worker. Both workers still exercise the original 16/17 lookup boundary.

In each worker role a guest listener registers on a HandlerThread. A
matching host listener must remain silent. The guest checks its Context,
Intent, categories and registered-only bit, then completes asynchronously.
The expected sequence is 52/52/41/52/52/53/41. The listener unregisters itself
between goAsync and finish on the second send. That result must still
arrive. The third send keeps the initial 41. Registering the same listener
again restores delivery. Sends five and six target both a registered
receiver and a manifest receiver. The listener aborts asynchronously.
The fifth send keeps 52 and the sixth uses FLAG_RECEIVER_NO_ABORT so
Mail advances the code to 53. Both retain the result text and Parcelable.
Unregistering after completion restores 41. A separate observer Binder
and the final result can arrive in either order for Mail.
The suite checks both payloads and rejects duplicate callbacks.

Look for dynamic scheduleReceiver calls and the ActivityThread handler
stack without any StubReceiverBase callback. The sync failure, finish before
throw and goAsync without finish all return code 36 exactly once. Errors
logged after the result are expected for those six cases. The follow-up
checks the base again on the main looper. During each delivery the main
thread and a second thread must see the very same ContextImpl captured
at Application attachment. Restoring a temporary base afterwards fails
this check. The original caller must still see its own Intent filter.

The service suite checks simultaneous direct and remote binding to one started
service. The direct client must receive the same Binder object as the service.
The remote release must leave that client active. The bound-only scenario stops
a published target without a START, creates a replacement and releases the old
registration while the new client is still connected. Inspect "Framework bind
admission" in the worker log for route and START record presence.

## Native START receipt ordering

Build from the repository root with the Android NDK. Run the binary only on the headset.
B is the looper barrier, O the host receipt and T the target receipt. This checks the
production record container independently of the normal Android callback ordering.

```powershell
$cc = "$env:VENTURE_ANDROID_NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe"
$bin = Join-Path $env:TEMP ("xr-records-" + [guid]::NewGuid().ToString("N"))
$remote = "/data/local/tmp/" + (Split-Path -Leaf $bin)
& $cc --target=aarch64-linux-android29 -std=c++17 -static-libstdc++ -Wall -Werror -Isrc/launcher/platform/android/engine_port/service tests/android/service_device/start_records_test.cpp -o $bin
if ($LASTEXITCODE) { throw "Native build failed" }
adb -s $Device push $bin $remote
if ($LASTEXITCODE) { throw "Push failed" }
try {
    adb -s $Device shell "chmod 700 $remote && $remote"
    if ($LASTEXITCODE) { throw "Device test failed" }
} finally {
    adb -s $Device shell rm $remote
    Remove-Item -LiteralPath $bin
}
```

The bind-first and start-first cases mutate a nested Bundle immediately after binding.
The worker checks the original integer and live Binder in onBind. The delayed
executor case requires the guest BIND to have completed before the client's
first callback runs. No request or reply protocol is used by the client.

The service suite also calls stopSelf during onCreate, checks that two bindings
survive stopSelfResult until final release, and queues a newer start while the
first onStartCommand waits for the runner. The older stopSelfResult must return false
without destroying the newer start or creating a second instance. A complementary
case starts A, then B, stops B locally and asks A to stop using its own earlier
ID. A must succeed and release the stub using the latest acknowledged host ID.
Both orderings run five times on the device.

Binding table selection follows the service declaration. Both clients of the
mixed-binding case use the remote table for Probe in :worker. Probe$Primary
uses the direct table even though Android delivers its Binder across processes.
Verify the class and route fields together in the admission log.

The direct-capacity case keeps nine different default-process services bound.
The ninth must publish a live Binder despite the eight-entry stop index.
After releasing the first service, its replacement must support bound-only
stopSelf. A second client of the ninth must still get the same Binder.

Each self-stop checks a future ID, the current ID and the same ID again in
one onStartCommand. Only the middle call may succeed. The bound service
is started again before final unbind to verify a fresh ID can stop once
on the same instance while the original Binder stays alive.

The mixed-binding case requires the existing service to receive its own
Binder locally. The cold-sibling case tries a second service in the same
worker without AUTO_CREATE before requesting it with AUTO_CREATE. Verify
"Framework in-process bind cold=false" and "cold=true" for these two paths
in Venture logs. No second Android bind is required for the local clients.
For cross-process clients Android publishes the actual target Binder or
null through publishService. Test both positive-ID and no-ID stops on
bound-only services. A positive ID must consume an eligible token once,
and cannot stop the ninth service outside the direct stop index.

The guest records Application attachment, provider initialization order and
Application.onCreate per process. Service and Receiver callbacks check the
same Application and class loader, including warm delivery to the worker.

The early-stop cases call stopSelfResult(37) twice inside the first onBind.
The direct route must accept exactly once and destroy the target. The remote
route must reject both calls until publication and destroy after unbind.

The service and ordered suites check the host nativeExc entry before publishing a fixture.
Commands 12 and 22 must return null in this role. Command 21 must reach
the read-only name guard for a key outside the permitted prefix.

Run `-Suite fallback` with the same device and HostApk parameters to start
a separate fixture package in :stub1. Verify nativeExc(22) returns the
boxed non-sticky result for a null Intent, reject non-Integer arguments,
and launch the unnumbered StubActivity. A final guest Activity records
onResume only after validating its Application and Provider order.
The Detail and Instant Activities check that the ApplicationInfo object
belongs to their live Application and both storage contexts resolve to its
declared directories. A later successful launch cannot erase an earlier
failure in the round trip.
It launches a final detail Activity for result. The detail finishes again
from onPause while Android closes its own ActivityRecord. The probe checks the returned request, code
and Intent, one detail destruction and survival of the resumed root.
The detail must report a system caller and a non-root task position.
The test waits for both caller resume and child destruction, in either order.
It then launches another final Activity twice. Finishing in onCreate must
produce CD and finishing in onStart must produce CSTD. The trace uses C for
create, S for start, R for resume, T for stop and D for destroy. Neither
launch may resume the finished page. Each must return its own result.

### Activity and permission results

Entry installs a platform Fragment. The probe compares Activity start,
resume, pause and stop counts with the Fragment, checks one post-resume
per resume, and verifies the Fragment is resumed before onPostResume.
The first resume and the three pauses before child launches must run
through ActivityThread.H, TransactionExecutor and the matching lifecycle
item with the guest registered under its own token. An NC13 transaction
can itself resume the page after returning a result.
Each controlled child return must produce one resume per start. An extra
resume while the result waits on the main queue fails this test.
It covers repeated returns and two children that finish early. It also
attaches an Activity-context custom Toast and checks the host package on
the real window layout while the Activity still reports the guest package.

The foreground detail receives a touch and a key followed by two Back
requests. Only the first Back reaches the finishing guest. On each stop,
Entry queries widget IDs through its Activity and Application contexts.
The runner uses a controlled IAppWidgetService to check the package filter,
profile, category, unrelated component IDs and original manager identity.

The runner's non-exported provider shares two names with the archive.
One belongs to the private First provider. The other is an alias of
the exported Last provider. With no worker, both lookups must return
no client without accessing the runner's UID. Look for
`attach-alias-reserved` during Application attachment and
`worker-alias-reserved` after startup. The local primary provider must
still resolve. The rollback suite requires `rollback-alias` after a
failed Application releases the reservation.

The Application constructor looks up the secondary worker name through
ActivityThread's current Application. Check for `constructor-reserved`.
Use `-Suite constructor -HostApk <apk>` to throw immediately after that
lookup. The runner requires `rollback-alias` and verifies that neither
attachment nor provider installation took place.

During attach the other fallback cases try to acquire their local
Primary provider on the main thread and a background thread. Both must
miss before provider installation. The main thread joins the background
query with a 350 ms test deadline to catch a circular dependency. Look
for `nonblocking-attach`. After successful startup the runner checks
Primary's local records and original Framework holder.

After a child launch, the fallback and provider suites query both
IPackageManager endpoints below the public client cache. Both results
must retain the live UID and data directory. The runner edits a returned
service name and ApplicationInfo path and repeats each query through
both endpoints. Look for `isolated-package-replies`.

`component-replies` checks full and relative names on both endpoints,
including an Activity alias, nested reply isolation, missing components,
exact provider authorities and disabled providers. For
`private-component-default` both the host and guest managers request
a disabled override for the archive receiver. The override must still
read DEFAULT and the receiver must retain its manifest state. The runner
refuses these suites if com.xrdroid.fixture is installed on the device.

On B3110, `nc1-recovery` requires the generated Framework client backed
by the NDK endpoint. The runner reads its native owner and checks
restoration with either or both package endpoints displaced.
`archive-resolve-service` covers an explicit class, mutable reply
isolation and an archive-scoped action. `package-transactions` checks
handled-null replies, foreign users, foreign packages and conflicting
Intent targets. `package-binder-echo` sends a Binder object and an
integer both ways. `package-oneway` checks notifyPackageUse flags and
arguments. These last two use a private test delegate, never the
device package service.

`package-rewrite` sends three notifyDexLoad calls to the controlled
delegate using the Framework proxy. Only the two archive calls must
report the actual fixture host. The middle foreign call stays intact.
The delegate checks both dex paths, their class loader contexts, ISA,
one-way flags, null reply and exact end position.

`archive-action-order` uses a controlled Binder delegate to count misses.
The first of two pages declaring SHARED wins. MAIN consumes no slot, so
PAGE16 still resolves across two filters. MAIN, PAGE17 and an unknown
action must each reach the delegate exactly once.

`archive-resolve-intent` checks alias action resolution and explicit
Activity, Provider and Service results on both package endpoints.
`warm-archive` checks that changing a returned ActivityInfo's nested
ApplicationInfo cannot affect a later lookup and rejects a foreign owner.

`archive-query-lists` checks service and receiver results through the
process and context Binder endpoints. Duplicate action filters yield one
row per component. An explicit component narrows the set, a conflicting
action empties it, and a later class-only request receives fresh metadata.
`archive-uid` checks that the package resolves to the actual process UID
and that both reverse queries report the selected package. The forwarding
probe covers other users, packages and the Android system UID.

The probe uses the device IActivityTaskManager interface with a controlled
delegate and real Activity tokens. It checks startActivity, startActivityAsUser,
foreign tokens, unchanged arguments, negative status and a permission result
before the delegate returns. A throwing delegate also exercises rollback
after replacing a different caller and after evicting a full table entry.
These calls use the production launch adapter without opening system UI.

Before returning a result, Detail starts itself with SINGLE_TOP. The original
instance must receive onNewIntent from NewIntentItem.execute with its own
live ActivityThread record, the original action, flags and sequence extra,
no host APK path, and an unchanged getIntent(). Duplicate creation fails
with duplicate-detail.

Before launching Entry, the fallback and rollback suites repeat NC1 with
both endpoints intact, each reset individually, and both reset together.
They check exact adapter identity and leave a competing endpoint untouched.
The rollback suite also presents a competing manager during the first
Application.onCreate. It releases the conflict and retries only NC1 before
starting the guest. The trace must include `nc1-retry` and `nc1-recovery`.

Entry holds the first Activity token slot. Detail and two successive
Instant launches must each use the first free slot (2). The previous
Android token must stop resolving before that slot is reused. The
fallback suite also registers request 86, calls Activity.recreate on
the real root and checks a different host object in slot 1. Before
recreation, it writes the Activity token, a local Binder and the decor
window token into a Parcel. Only the Activity token must resolve. Its
round-tripped value and the replacement host token must both resolve
to 1 after recreation. Two NC20 submissions must produce exactly one P86 callback.

The released-result check then registers request 87 and launches a real
cover Activity for result 97. Once Android stops the caller, the probe asks
Activity.releaseInstance() to destroy it without finishing its record.
The old host must disappear before the cover finishes. The replacement
must receive RESULT_OK with action restored exactly once, even after an
NC13 replay. Two NC20 submissions for 87 must produce just one P87.
The probe consumes request 88 after saving but before system release.
Replaying 88 after same-process recreation must not produce another P88.
This API 36 probe does not force memory pressure or kill the app process.

The same round trip checks released-state. Entry saves a guest-defined
serializable marker. The replacement must find its restored framework
Fragment, read the marker with the guest loader, and restore a TextView
whose initial text deliberately differs on recreation. The guest records
saved/create/restore/post. Restore must run after the first start and
before resume, with the same Bundle used by create and post-create.

The splash-consumed check waits for the detail window's hide callback
before exercising touch, key and Back. It requires the splash reference
to be released and both focus and touch to remain enabled. The
resume-without-republish check resolves the root from the native owner
table after returning. Neither launch field may point back to that root.
After the child is destroyed, both fields must be empty.

The nc14-rejected-stub check publishes a second StubActivity with an
empty Intent on the main looper, arms reentry and requires the launch
to fail. After restoring the Java fields it sends NC14 pause and resume
without reselecting the root. The root must observe exactly one Pause
and one Resume via ActivityThread.H and the matching lifecycle items.

The displaced-update cases start with 80–87 and reject 79. Inside its
delegate the fixture starts 78 and updates either 80 or 81. It checks
the actual saved request order for both a successful and a rejected 78.
If both starts fail, the next 88 must evict 80 regardless of which code
was updated. The checks read the same native snapshot as onSaveInstanceState.

The eviction-reentry cases fill 80–87. A launch of 88 temporarily
displaces 80. Its delegate consumes 81, launches 80 again and completes
that request before rejecting 88. A negative status follows NC20 and a
thrown exception follows NC13. The former must emit P80 exactly once.
The latter must reject NC20 before the main loop processes A80 and
must deliver A80 exactly once afterwards. The existing plain rejection
case must still restore 80 when no newer result consumed it.

The fallback probe replays a completed request and submits an unknown code.
It also registers codes 80–87, updates 80 and inserts 88. Code 80 must be
evicted. The probe sends incompatible payloads before valid results and
then alternates commands 13 and 20. It checks exactly one guest callback
per surviving code. The detail Activity also receives a synthetic
onRequestPermissionsResult for a background request. Returning inline fails
the test, as does dropping or misrouting the posted callback. Host dispatch
checks negative, reserved and oversized operation numbers and non-string
identifiers. Permission arrays are synthetic and no device permission
is requested.

The detail page also stays in the foreground while the probe registers
91–93 for the background caller. Requests 91 and 92 enter through the
actual StubActivity callback. The guest checks ActivityResultItem.execute,
ActivityThread.handleSendResult, ActivityThread.deliverResults,
its own Activity.dispatchActivityResult, the extras loader and absence of
any enclosing StubActivity.onActivityResult frame. During each callback it
also resolves the ActivityThread record by its own token and requires the
registered activity to be the recipient. Each return to the caller must
restore the exact stub observed before launch. Results 91 and 92 must arrive after the
JNI call returns. Permission 93 consumes its request before a replay of 13.
Two identical queued results for 91 must leave a third registration for
20 intact. A leftover registration for 87 on Detail must disappear when
Detail is destroyed. The caller must not resume until Detail finishes.

The runner checks that ActivityThread.H has its original callback after
each single delivery and after two transactions submitted together.
On PICO API 36 the covered page must receive its results through
TransactionExecutor.executeNonLifecycleItem without a foreground transition.
Foreground requests 42–44 require ActivityThread.H.handleMessage
and TransactionExecutor.execute on the callback stack. The registered
recipient must be the caller. Both it and its Fragment must still be paused
during the callback. The resumed-state checks after return detect a second
resume from the pending lifecycle event.

### Result callback failures

The fixture deliberately throws on results 94 (covered caller) and 89
(foreground). The corresponding Framework exceptions are expected. Each
request is replayed after the queue drains, then a synthetic permission
result checks the original stub, callback count, recovery resume count,
Fragment and Activity. The covered page must stay paused and the foreground
page must recover exactly once. The runner also verifies that the original
Handler callback is restored after the covered failure.

### Application bootstrap and rollback

The fixture checks that the context class loader of the main thread resolves
the same guest class during attach, provider installation, Application.onCreate
and component callbacks in the default process. Run with `-Suite rollback`
to use a fresh fixture host and throw from Application.onCreate after the
primary provider runs. The fixture first installs its own child loader.
Successful fallback and provider launches must retain that choice through
Activity reuse. On failure the probe verifies the original thread loader and
ActivityThread.currentApplication after the main loop processes the failure.
The same suite checks the local receiver registrations and provider
indexes. Use the provider suite for imported authority and Binder records.

### Selected APK library entry

Both paths and selection emit apk-library-entry. They exercise the inferred
and explicit extraction directories respectively. A one-byte fixture checks
the inode and bytes via the selected ARM64 entry. The bare APK stays intact.
Unrelated images, malformed names, other ABIs, traversal, deletion and
append must never resolve to the extracted file through this alias.

The library-metadata event requires reading a user attribute through
the alias and comparing statvfs filesystem ID, block size and block
count with the extracted file.

### Isolated inspector

The diagnostics suite adds a launcher filter to the test guest APK.
It passes a read-only descriptor over Messenger to the isolated service
and verifies the component, implementation, category and panel result.
The inspector never starts the guest Activity.

### Kernel thread scope

The selection and renderer suites report kernel-filters/main/runner/child
using the kernel's Seccomp_filters field in each thread's status. The
worker also requires NoNewPrivs and at least 19 filters. Compare against
the renderer on the same build to account for inherited Android filters.
These assertions require a kernel exposing Seccomp_filters as on B3110.

### LoadedApk ownership

The rollback suite snapshots the guest key in ActivityThread.mPackages
before starting the fixture. After the controlled onCreate exception,
rollback-loaded-apk requires the same referent as before launch. The
fallback and provider suites require ready-loaded-apk after navigation,
matching the live guest Application to the cached LoadedApk by identity.

The displaced suite runs in an isolated fixture host. Its Application
replaces the guest cache entry with the fixture host's live reference
during onCreate and returns normally. The runner requires rollback of the
guest loader, Application, providers and receivers plus replacement-retained
for the newer entry. This suite does not touch the installed Venture cache.
