# Android nativeExc audit

The reference APK and Ghidra exports stay outside this repository. Use Python
with pyelftools and androguard installed. The reference SHA-256 check protects
the version-specific ARM64 offsets. The optional exports check compares each
library with the APK before using the symbol in its Ghidra INDEX.tsv.
If native/symbols/*.exports.tsv is available, the audit also checks the
nativeExc address and function size from export-symbols.sh against .dynsym.
The ARM64 entries are 0x7d0c0 (4100 bytes) and 0x2e858 (2624 bytes).

```powershell
python tools/android/audit_native_exc.py ../recover/sanbuff-1.6.apk --exports ../recover/sanbuff-cpp --check-dispatch --candidate $apk
```

The tool prints non-default jump targets and nearby instructions at DEX calls.
Check the invoke registers and follow the callee before inferring behavior.
A switch entry alone does not establish a live caller or lifecycle completion.
The existing exports from sanbuff-cpp/tools/ghidra/DecompileAll.java suffice.
The decompile-native.sh wrapper removes previous output before exporting.
Use export-symbols.sh for the dynamic symbol list and decompile-java.sh to
read the DEX call sites in context. No regenerated APK is needed.

The optional `--check-dispatch` compares the two reference jump tables to
the Java constants and C++ operation table in this checkout. It checks scope
and handler names. With a candidate APK the same command checks the packaged engine exports,
their dynamic dependencies and the DEX call sites.
Both APKs now have ten direct calls. The audit compares counts per class
and method and verifies the actual command register for the four profile
and library calls. The private library's long-press details open the
non-exported DeviceProfileEditActivity. Its onCreate reads the device and
web summaries (17 and 19) for the ten built-in choices listed by the original
DeviceProfileActivity.labelOf. The compiler can place NC17 above the loop
exit and build the profile string before invoking it. The audit follows
the fallthrough and checks for writes to the command register.
WebFpInjector.scriptFor (18) checks script availability
without execution. ChromiumSslDb.locateNative (23) checks a standalone
WebView library in the selected local archive when present. The screen
reports only the compatibility result. No script injection, network
capture, system WebView scan or address database is part of this preview.
Saving p1 through p9 updates deviceProfileId in the imported application's
xr-config.json. Selecting p0 removes the override and preserves the existing
default slot identity. The next cold launch uses this key for slot selection,
session publication and TARGET_PROFILE. A running session is unchanged.
Changing profiles does not create separate guest saves or install a different
system WebView. The summaries describe the presets and do not prove that
all advertised device properties are applied. Cloud profiles and custom
profile editing remain outside the implemented picker.

With both --candidate and --check-dispatch, the audit compares DEX argument
origins for 13, 14 and 20, including the permission constructor, decor-view
post and Runnable.run. It follows straight-line setup through the call and
allows D8 to reuse parameter registers. It does not compare exception paths,
subsequent instructions or every caller of the wrappers. The stub calls
nativeStubActivityResult unconditionally after super.onActivityResult.
The stub forwards permission results in a static task without a reference to
its originating Activity. Command 20 consumes the shared request table.

In XRDroid each engine compiles a separate constant index for 0 through 23.
Out-of-range values and empty slots return null before engine initialization.
The host-role guard remains. String arguments are checked before JNI UTF
conversion. Malformed-input rejection is a local safety check. The reference
ELF jump offsets establish the branch set, not identical object layouts.

## Receiver dispatch

The 1.6 DEX StubReceiverBase.onReceive stores the stub and the Intent and
returns immediately. For API 36 manifest broadcasts in receiver and service
workers, NC1 installs an ActivityManager observer before guest initialization.
When a Framework component result expects a system finish, the stub publishes
the pair and returns. The finishReceiver observer checks the actual Binder,
the finished bit and ownership of the PendingResult monitor before the native
claim. The process Binder can be shared between unrelated broadcasts.
A native claim with a missing Intent preserves the owner. A different owner
or a replay cannot consume the pair. The calling thread validates token and
monitor ownership. A process-local native worker consumes the pair and
returns an Intent copy before the publication lock is released. This uses
the Android copy constructor, so a nested mutable object is not guaranteed
to be deep-copied. Guest extras are not unpacked by the callback worker.

On PICO API 36 PendingResult.finish can defer sendFinished to QueuedWork.
sendFinished holds the PendingResult monitor and skips the manager call
for assumed deliveries. XRDroid claims under the publication lock, posts
initialization to the main looper and uses the host Application after the
stub callback ends. A failed post or rejected delivery forwards the original
completion. A queued guest delivery finishes through Framework. Registered
receivers, assumed deliveries, other API levels, unavailable observers and
collisions with an outstanding publication bypass the finish-time claim
without overwriting the pair. They still use the native enqueue worker. Off-main callbacks keep the existing goAsync handoff.

The reference ELF reader at 0x17ca9c first reads the stub and Intent
fields. The non-null Intent branch at 0x17cb7c reaches the two clears
in owner-then-Intent order. Without an Intent it releases a local reference
and returns zero. It reads TARGET_RECEIVER_CLASS
and falls back to getAction and the first matching manifest entry at
0x17e794. The method cache at Ghidra 0x182460 identifies getAction,
ComponentName construction and Intent.setComponent. The copied Intent
reaches 0x17c034. That routine obtains ActivityThread's handler and
uses the cached sendMessage method via 0x156558. A successful return
reaches 0x17c84c. The audit checks selected direct calls in the APK.
If 0x17c560 cannot find a ReceiverData constructor, 0x1948e0 requests
scheduleReceiver via 0x193f80. The audit reads the four constructor
descriptors from ELF 0x2552d0 through 0x2552e8 and checks the branch at
0x17c0ec. PICO API 36 has three boolean arguments before the Binder and
a trailing sender package String. None of those four descriptors matches.
The exact branch taken by Sanbuff on that device has not been observed.

Both arms call ELF 0x193f4c -> 0x190308. Follow the JNI cache copy at
0x18e57c back to the registrations at 0x82460. The helper reads the current
ActivityThread's Application, tries PackageManager.getApplicationInfo
with the string from 0x193eb4 and zero flags, then falls back to the
Application's own info. It ORs 0x20000000 into ApplicationInfo.flags
when the field is available. It sets the new ActivityInfo.flags to
0x200 when resolved. Ghidra omits the field name for that lookup.
The audit checks ELF 0x848f4 loading "flags" at 0x2676e, the cache
store and both JNI writes at 0x190688 and 0x190748. The cache mapping
comes from the Ghidra exports.

XRDroid now constructs a fresh ActivityInfo in C++ for every hop. Both
packageName and processName use ApplicationInfo.packageName. The actual
worker process stays on ApplicationInfo. The class comes from the validated
route because the Intent may still name the previous hop. The secondary
JNI cache at 0x18e990..0x18e9f8 maps fields back to the initializer.
The audit checks the stores, transfers and loads. The reference consults
PackageInfo.activities (0x358c70 in Ghidra), so XrStubRoutes validates the
receiver against the receiver index and uses a same-name activity only
for theme, targetActivity, screenOrientation and configChanges.

The native package lookup uses the published target Application. The
reference calls getPackageManager at ELF 0x190414, requests ApplicationInfo
with zero flags at 0x19048c when possible, and falls back to the Application
at 0x1904dc. Each JNI call is followed by ExceptionClear. The audit checks
the IDs, descriptors, exception clears and branch at 0x1904b8. If both
sources fail, no receiver is scheduled. The ordered result returns to
Android once. This is distinct from the local identity check for a
non-null result. XRDroid additionally rejects metadata from
a different UID, package, source, data directory or worker and uses the
published owner instead. C++ applies 0x20000000 to a delivery copy and
sets ActivityInfo.flags to 0x200. The observer consumes only the exact
ActivityInfo registered before enqueue, including single-hop broadcasts.
No change to the process-wide ApplicationInfo is required.
Only a cold worker prepares the Application and its context. Before each enqueue, including an ordered continuation,
native code verifies the published ApplicationInfo, the Application and
LoadedApk links in both directions, and currentApplication (the retained
host for OpenXR). Java checks the base context and class loader. Rejecting
a detached owner is an XRDroid invariant. The reference's behavior under
this fault has not been observed.

The fallback zeroes a 64-byte ScheduleArgs and writes only the Intent and
ActivityInfo before calling the shared dispatcher. XRDroid intentionally
carries the existing Android ordered result and sender metadata through
this call. The original also has a separate finishReceiver transaction.
Dropping the values from the current path would lose ordered results.

When the class is missing, XRDroid passes the action to the native callback
worker after envelope validation. NC1 publishes the immutable ReceiverRows
from the process lease. Both registration and lookup use that same snapshot.
The lookup returns the first exact action match in row order without a new
slot reservation. Explicit classes still take precedence. Sender-side
filter priority and ordered fanout are separate from this recovery step.

The 1.6 parser clamps the action count to 16 at ELF 0x181b54 and stores
the count at 0x1360270 indexed by row. At 0x17e82c the matcher indexes
0x1360a70 with strides 0x800 and 0x80, calls strcmp and returns a class
from 0x1460a70 with stride 0x100. The audit checks these instructions.
The reference matcher itself has no process comparison. XRDroid intentionally
keeps the table scoped to the assigned process and validates ActivityInfo
again at scheduling. The original order of actions supplied to its parser
is unverified. PICO API 36 IntentFilter.getAction indexes an ArraySet, so
the order within one filter can differ from the XML.

A sender must still name the primary receiver
when reserving a dedicated worker. Native code sets the component on a
private copy before the factory and callback. This step runs on every
scheduleReceiver call using the validated ActivityInfo package and target
class. Saving the continuation before setting the component prevents a
later target from inheriting the previous receiver's identity. The original
loads JNI cache entries for Intent copy, ComponentName construction and
setComponent at ELF 0x17ce5c, 0x17cfa0 and 0x17cffc respectively. The audit
links these reads to the initializer stores and method descriptors.
The ordered result retains
the caller's original filter. XR normally nests the payload. Flat input
preserves application extras while removing XR routing and provider keys.
XRDroid calls ApplicationThread.scheduleReceiver through the same native
signature dispatcher as services. It passes the native receiver descriptor
and the delivery copy of ApplicationInfo. Receiver-specific parameters preserve
result data, ordering, sending user and API 36 sender metadata without
changing the layout of ScheduleArgs. Only after successful submission does
the incoming stub release its PendingResult. Framework creates its own
ReceiverData and calls the target factory, onReceive and finish directly.
The separate final ordered callback still returns the original caller Intent.

The stub's ReceiverRestrictedContext is valid only in onReceive. The
bootstrap wrapper takes the host application context so it cannot carry
the stub restrictions into application initialization. On PICO the
two-argument registerReceiver overload exercises this boundary. The flags
overload did not reproduce the exception.

PICO handleReceiver casts Application.getBaseContext() to ContextImpl.
Panel, service and receiver processes create a ContextImpl from their LoadedApk
once in C++, then follow Application.attach and setOuterContext before
provider installation. Application.attach sets its own mLoadedApk. The
worker does not write ContextWrapper.mBase during delivery. The callback
on ActivityThread's handler only observes exceptions from matching guest
ReceiverData after Framework has finished the result. It preserves prior
callbacks and rethrows unrelated errors. A guest overriding attachBaseContext
to substitute its own wrapper cannot pass the ContextImpl check.
The ordered fixture checks the original base on the main thread and a
second thread during onReceive, then again on asynchronous completion.

Worker ContextImpl calls for explicit private services now reach the existing
ActivityManager observer. A bind retains Framework's IServiceConnection
endpoint as its native registration key and returns via connected, so the
system dispatcher retains its executor. Activity and immersive launch
policies remain separate.

Worker ContextImpl also calls ActivityManager directly for broadcasts.
For a private component or a package-scoped guest Intent, ordered and
unordered non-sticky sends use the manifest and slot resolver. Permissions, user, options,
attribution and resolved type stay on the original system call. The
incoming receiver still goes through scheduleReceiver.

For an ordered final callback, native code reads the strong reference of
the caller's one-shot ReceiverDispatcher. LoadedApk creates a fresh dispatcher
with the original Context, Handler and Instrumentation. The final receiver
gets the caller's Intent and the live PendingResult, including goAsync
ownership. This final-result path leaves the original dispatcher untouched.
A private component miss with a final callback uses a registered-only
send addressed to a host class with no manifest entry. Android returns
the initial result without resolving a separately installed guest.
For package-scoped sends the resolver keeps each manifest receiver once
at its highest matching filter priority. Ties retain manifest order.

On B3110 r251pre (1023fce), the sender changed a nested Bundle immediately
after sendOrderedBroadcast returned. A shallow Intent copy retained the
same Bundle. The cross-process receiver returned 99 instead of 42 and the
final callback also failed its original-payload check. The sender-side
Context and ActivityManager paths now take a Parcel snapshot before
deferring delivery, using the same helper as delayed binds. The original
payload stays separate from the mutable result code, data and extras.
This addresses the time between system sends in XRDroid's private chain.
It does not change the native receiver claim described above. The 1.6
finishReceiver handler at ELF 0x1c4124 reads and writes Binder and result
fields. That evidence alone does not establish a private relay in 1.6.

Installed SHA-256 `711d4b75302e71051f527c462f5e2747f35e0894a7bf2b8db62f24d151fff888`.
The r251b ordered fixture writes sequence 1 before sending, 2 on return
and 3 inside the first receiver. Both receivers and the final callback
must independently see 1. The same-worker chain and cross-process chain
returned 42/delivered/8 from both dedicated and service workers. The
Context abort case returned 47 with the original nested value. Service
and Activity suites passed on this build as well.

For ordered sends, consecutive manifest entries with the same stub, worker
lease and guest process share one system delivery. A separate system send
per entry used to lose abortBroadcast because a final result callback
received code, data and extras without the abort flag.

The Framework queues each target with scheduleReceiver. The observer
matches its fresh ActivityInfo by identity and attaches a local token to
the intermediate ReceiverData. The token carries the remaining names and
a copy of the original Intent. No IPC targets this token. On finishReceiver,
the manager consumes it once. An effective abort returns the system token
to Android immediately. Otherwise the native scheduler reads the completed
PendingResult and queues the next validated receiver. A rejected schedule
forwards completion to Android. The final worker’s last receiver uses its ordinary token.
This relies on the six-argument finishReceiver and ReceiverData.mToken
inherited from PendingResult, verified on PICO API 36.

The reference audit verifies the 0x17c034 → 0x1948e0 → 0x193f80
scheduling path. The ordered chain and its Handler observer are port
adaptations. On B3110 a pre-existing Handler.Callback that dispatched
FirstMail via H.handleMessage and returned true reproduced "context abort
lost" with r260. It could finish before the observer attached its token.
In r261 the observer takes the exact ActivityInfo row before calling
the prior callback. It holds no map lock during either callback. If the
prior callback consumes the message, the observer never dispatches it
again. Unrelated messages still follow the prior callback's return value.

The row is now published only after observer installation. On failed
enqueue, C++ removes that row before propagating the scheduler exception.
The lateordered fixture pinned the failed ActivityInfo during an injected
setComponent exception and verified removal and throwable identity in
both the receiver process (16477) and service process (16572). The
original chain then completed with 42/delivered/8. Installed r261 SHA-256
was `a2606f2da943f0dc25ce87d0dda4bd17a05f65e459ad2fecd476df19f40a30e6`.
This evidence covers callbacks installed before the observer. It does
not establish behavior if a guest later replaces it without delegation.

For separate manifest workers, each intermediate delivery has a private
random key on its outer envelope. Native scheduling forwards this key
only to the local completion token, including the last receiver in that
worker. If a receiver aborts, the manager prefixes the intermediate
result data with the key. The bare key represents null. A separator
before the original string preserves empty data. The relay restores
the data and ends the chain without touching guest Parcelable extras.
FLAG_RECEIVER_NO_ABORT suppresses this mechanism. For Framework callers
the existing registered-only completion route delivers the result on the
original dispatcher. The Context wrapper transfers its pending result
directly to the final callback.

This is an XRDroid adaptation for separate system sends. The 1.6
finishReceiver parcel evidence does not establish that it uses such a
marker. For an ordered package broadcast from a worker with both registered
and manifest targets, the registered hop now carries a session-scoped extra
with a fresh nonce. RegisteredReply removes it before the guest callback.
Native delivery attaches the same OrderedToken mechanism to the actual
PendingResult before onReceive, including when the listener uses goAsync.
Android retains ownership of completion. The relay restores result data
before deciding whether to dispatch the manifest targets. Registered-only
and NO_ABORT sends need no nonce.

B3110 r235pre2 returned 53 for both asynchronous abort and NO_ABORT,
showing that the manifest target ran twice. With r235 (installed APK
SHA-256 `5724049995b2c4b02821105464bfafa74258a1ba1733bfc63cb89129ff27ea5f`),
both dedicated and service workers returned 52/52/41/52/52/53/41.
The fifth send retained the registered receiver's 52 and the sixth reached
the manifest receiver's 53. Both preserved dynamic:result and a guest
Parcelable. This checks the boundary between two Android sends. It does
not establish global priority ordering across registered and manifest lists.

### NC1 process receivers

ARM64 NC1 at 0x7d134 calls 0x1a6728. The getProcName helper at 0x1a3b50
reads field 1 at record offset 0x128. This is the process selection key.
At 0x18041c the reference reads up to 512 receiver entries with up to 16
actions per entry. In the Ghidra listing, 002af380 compares the process
name against DAT_017a1a80, checks the class at DAT_01560a70 and populates
IntentFilter from DAT_01460a70 (0x800 bytes per receiver, 0x80 per action).
It creates StubReceiverBase and calls LoadedApk.getReceiverDispatcher with
registered=true. A negative return leads to 0x183e68, which constructs
the filters again and calls Context.registerReceiver. At 0x1a7018 the
signed nonnegative test skips this fallback even for zero successes.
The request writer at 0x1b0488 is passed to 0x1ae2c8. A missing reply
leaves status -999 and a failed read sets -998. The counter at 0x1b0028
advances only when both transaction status and the first reply word
are zero. The audit checks these branches in the 1.6 APK. XRDroid uses
Context registration with the declared permission and non-exported flag
instead of reproducing the raw Binder request.

The role selection at 0x1a18ec checks act (0x1a4900) and rcv
(0x1a4960). For a numbered panel, XRDroid claims the Activity row at
NC1 and reads only the selected root's private archive. An installed
registration records the session in the Activity lease on confirmation.
Incoming broadcasts check the lease, PID, package, profile and session
before reusing the panel Application. The panel has priority for primary
process actions. Unnumbered fallback and OpenXR do not use this registration.

NC1 must not add the archive as a loader on the host Resources. Both
packages can define 0x7f010000. With Bilibili HD, resolving the stub theme
after registration found a guest drawable where the host expected a color.
The manifest reader obtains separate resources from PackageManager using
the private APK path. The Activity fixture deliberately assigns the same
resource ID to different host and guest strings.

For services and receivers XRDroid snapshots enabled manifest rows for
the assigned logical process at reservation. The lease stores these rows
after the session ID. Replacing a reservation truncates the previous
rows. The first successful claim copies the rows while the pool lock
protects the reservation. After releasing the lock the worker constructs
one filter and StubReceiverBase per row in
C++. Registration uses Context with the declared permission and
RECEIVER_NOT_EXPORTED. Android owns the registered endpoint. The process
can accept these broadcasts only after guest configuration. A matching
session, full guest filter and live lease are required before handing the
result to scheduleReceiver. Among live workers the panel, service and
dedicated receiver have priority in that order for a given receiver class
and action. The process lease alone does not establish registration.

The ARM64 NC1 path (0x7d134 to 0x1a6728 to 0x1af380) establishes
registration during process startup. XRDroid can also start an unassigned
stub before a reservation exists. In that case the first valid Service
or Receiver claim performs the same registration. A session mismatch or
an already owned lease cannot trigger it. This recovery handles XRDroid's
reservation timing. The original trace does not prove an equivalent
late-claim path in 1.6.

On B3110, the lateordered device suite starts empty stubs before reserving
their slots. On 43f214f service PID 11987 accepted the later bind but
system-mail/false/true showed delivery in the dedicated receiver instead
of the service. The ordered result code still reached 53, so checking it
alone would miss the error. In r254 both receiver PID 13780 and service
PID 13907 started with claimed=0, then registered 2/2 rows each. The
first action-only delivery, missing-session rejection, service delivery,
partial-filter fallback and duplicate checks passed. The ordinary ordered
and service suites passed separately. These are fixture observations,
not a reproduction of the historical Douyin ANR.

The registration loop at 0x1af380 visits a class and its actions for
the selected process. The 16-action limit checked at 0x181b50 means
two workers need not have the same filters even for the same class.
XRDroid keeps the original rows for action lookup. Separately, only
successful Android registrations enter a sorted process-local snapshot.
The panel or service keeps this snapshot private until its guest Application
finishes initialization. Under the pool lock the owner then replaces the
reservation tail and commits the header after the rows. The session prefix
remains at offset zero. Readers check the file length, session and live
kernel lease, then match the class and action before suppressing another
recipient. A service worker needs a committed header even for explicit
broadcasts, which cannot bootstrap its Application. Explicit panel requests
remain eligible during Application.onCreate, including with zero filters.
This publication protocol is specific to XRDroid. The 1.6 NC1 calls alone
do not establish a corresponding cross-process readiness protocol.

Keep the snapshot until the header write succeeds. A pending empty table
has to be distinguished from a completed write. On failure the next
validated Application attachment or confirmed Framework Service CREATE
can retry publication without registering Android receivers again. CREATE
checks the token and publication state before releasing the registry lock.
Only then can it take the pool lock. There is no background retry or
promise of recovery while storage remains unavailable.

The B3110 retryregistration and retryservice suites make only the isolated
fixture host's pool file read-only during the first publication. The first
component restores access and checks the unpublished lease size. On
5370c24, panel PID 7831 reached its child but failed the registered-owner
check. With just the Application retry, service PID 16116 reached CREATE
state 1 and bound successfully, yet the dedicated receiver handled MAIL
and returned 53. The result code alone would have hidden the routing error.
With both retries, panel PID 14711 retained the child, service and receiver
and returned 42/54/42/42/54/42. Service PID 16698 received registered MAIL
itself and the partial filter still went to the dedicated receiver.
With the additional early header checks, child PID 15380 verified one
committed row before starting any panel service. Service PID 18395
verified two rows at the first onBind. Both checked the tag, count and
exact lease length. The installed APK SHA-256 for these runs was
`f5fbf2b595ddf79e975b1811ae8874aa3b411c5a23ac0805960a68211df5d186`.
These tests exercise a failed pool open, not a mid-write storage failure.

For manifest broadcasts, a started service still owns its Application
after the last client unbinds. On B3110, PID 19338 stayed started while
its importance changed to 300. On 5af673f the foreground-service cutoff
sent explicit MAIL to a separate receiver process. Both process names
matched the guest name, but the Application identity comparison failed.
XRDroid now accepts importance through IMPORTANCE_SERVICE after checking
the committed lease, session, process, PID, UID and host stub name. The
dedicated route remains available for cached workers. On r256 PID 19925
received MAIL in the bound Application after unbind and returned 33/sync/8.
The explicit stop destroyed the service via handleStopService.

This importance check is a platform adaptation. The ARM64 reference
libraries contain getRunningAppProcesses but no literal importance field
name. The libnative function at 0x1b9920 accesses processName and pkgList.
This does not establish a corresponding numeric cutoff in Sanbuff.
The r230 Douyin ANR showed eight threads in the same runBlocking path
through X.1aeM.LJJJJLL, including the main thread. The available trace
does not link those waits to a worker at importance 300.

Resolve a manifest broadcast destination once per logical process and
per send. A second lookup between two receivers can split their state
across Applications. In r257pre on B3110, a fixture Context returned
the real ActivityManager once and then reported it unavailable. At
04:11:47.602 PID 20900 selected service slot 1 and dedicated slot 1 for
the same ordered CHAIN. The fixture saw two lookups and two targets.
With r257 a single lookup kept both receivers on the live service.
The next send did a fresh lookup and used the dedicated receiver.
Ordered delivery retains one head and a same-process tail. Unordered
delivery retains separate intents. Delivery still validates the lease.
This tests a simulated query failure, not the frequency of process
changes in real apps or the original APK's internal grouping strategy.

B3110 r257 used APK SHA-256
`2eb1f715045f842995e3f85bf6cd1dff3baa1c355105a95e95bf42b725d88383`.
The ordered, lateordered, retryservice and activity suites passed.
During the 04:15:12–04:19:33 device run, Bilibili HD registered 18/18
rows and four service processes each imported 44 providers. PID 23236
reported c2.qti.avc.decoder work. Back returned to recommendations.
The test stopped Bilibili HD before switching apps. Douyin registered
53/53 rows in PID 22744. DownloadService CREATE and start publication
both reached state 1 in that PID. While SearchResultActivity was open,
Android destroyed the underlying feed for low memory at 04:18:15.
After selecting the music ranking and pressing Back, SplashActivity
resumed on record 195597196 at 04:18:47 in PID 22744. Two different
videos showed a network error in the comment panel, including after
one refresh. The panel could be dismissed. No am_anr or am_crash was
recorded in this interval. The cause of the comment failure is unknown.

On B3110 r240pre, binding with a missing session started service PID 29570
but returned a null publication. A registered-only MAIL send kept its
initial result 41 even though the dedicated receiver was live. With r240
the same invalid request started PID 30237. NC1 registered both rows at
01:46:52.191. Dedicated PID 30144 accepted MAIL at 01:46:52.348 and both
CHAIN targets at 01:46:52.605 and .606. A valid bind reused PID 30237.
Its Application was ready at 01:46:53.203 and it accepted MAIL at
01:46:53.212. Both phases returned 53 exactly once for MAIL. The
dedicated-only action continued to return 61. Installed APK SHA-256
`c1bb3c1fa7096232820ea52e77cbb2c18bfce68bc0c28970681dcd54b7f29803`.

The ordered, panel, activity, rollback and service device suites passed
on this build. Bilibili HD played a video with c2.qti.avc.decoder and
returned to recommendations. Douyin 41.1.0 registered 53/53 rows in PID
31334. Framework created and started DownloadService in that process.
After opening and closing comments and swiping to another video, search
resumed record 232273648. Android destroyed the background feed record
104162538 for low memory at 01:50:46.259. Back finished search at
01:52:16.643 and the feed resumed at 01:52:16.949 in the same PID.
Neither run logged an XRDroid am_anr or am_crash. These runs do not
establish that the earlier ANR was caused by the lost broadcast. Delivery
already in flight during an ownership change remains untested.

On B3110 r239pre a registered-only SLOT10 broadcast returned 61 before
a service bound, then 41 (unchanged) while that service was live without
the action. The first fixture omitted the action and shifted the cutoff.
The final ordered fixture swaps positions 5 and 18 for the service, keeping
16 and 17 unchanged. Both sends returned 61 on r239b. Shared MAIL and
CHAIN still selected the service without duplicates. The panel probe
also rejects an unmatched class with a valid action and the converse.
The test varies registration coverage, not an Android registration exception.
Delivery racing the registration loop and changes in ownership while
Android is already dispatching a broadcast remain unverified.

B3110 r239b used installed APK SHA-256
`785e4ed4e297b836cd079835a11c9653a8ee41bd19cb5cc44179cb271422f60e`.
Ordered, activity, panel and lease passed. The two panel roles reported
PIDs 23812 and 24835. The second phase rejected the stopped panel's
session and the service probe reclaimed the slot in PID 29075.

This implements the Context branch for numbered panels, services and
receivers on API 33+. The direct system transaction remains a gap. Older systems retain explicit manifest delivery.
The limits apply per selected process here. Overlong names or actions
are skipped instead of being truncated. Categories and data are checked
on receipt, but the NC1 action-only filter cannot accept a data-bearing
broadcast that Android filters out before the callback.

### Guest dynamic receivers

For package-directed sends without a component or selector, the worker
first issues a registered-only send to the host package. A category derived
from the guest and session selects matching copies of guest filters. The
category routes traffic only. Android retains the permission, export, user
and UID checks. Registrations without a receiver still use the original
filter. The guest callback sees the original package, categories and
registered-only flag. Explicit components skip this step.

On PICO API 36 the registered InnerReceiver holds a weak mDispatcher.
JNI replaces that dispatcher's mReceiver callback once, leaving the
LoadedApk map key, Binder endpoint, handler and unregister path intact.
The callback passes the actual PendingResult to the guest and propagates
exceptions to Framework. This depends on private fields and has only been
verified on that platform. No corresponding callback replacement has been
confirmed in the reference ELF.

The 1.6 ARM64 IActivityManager rows for registerReceiver and
registerReceiverWithFeature both point to 0x1becf0. The reference reads
the caller Binder and package, calls 0x14bf50, selects between the input
and com.vdesk (0x1bf03c), writes the Binder and package, then calls
0x1ad0f0 with the remaining payload. The audit checks both rows, the call
sequence and the literal. This does not establish how 1.6 orders mixed
registered and manifest targets.

Panel sends previously expanded manifest targets inside XrStubContext
before the worker could match registered filters. Package-directed sends
now retain the original filter through the worker boundary. The shared
manifest resolver skips REGISTERED_ONLY before reserving any workers.
The panel's base ContextImpl also reports the installed package during
registration. A local PanelFilter copy identifies this specific caller.
XrActivityManager forwards a plain IntentFilter, and the JNI bridge passes
the guest context to onReceive. Host registrations do not opt in. The
original dispatcher key, receiver, permission, Handler and flags still
belong to Android. Null receiver queries skip the panel marker.

B3110 r236pre observed 41/99/99 for Activity sends to a listener registered
by the Application. Routing the original request restored 42/54/42. With
the same listener registered by the Activity, r237pre still returned
41/99/99. On r237, PID 14570 reported 42/54/42 for both owners. These
are registered-only, registered followed by manifest and synchronous abort.
The test checks the callback package, Application, original result filter
and flags before unregistering each listener. Installed APK SHA-256
`3c9c8dd7befdbb0c7a7c727acf1eacf425def816d92ee4044aba5eeaeac11064`.

The activity, ordered, webview and rollback suites passed on this build.
Bilibili HD (PID 15712) opened a video, used c2.qti.hevc.decoder.low_latency
in PID 16999 and returned to recommendations. The push worker PID 17034
survived the run. Douyin PID 16543 accepted both search widget receivers
through scheduleReceiver at 01:23:56. UIAutomator initially timed out
waiting for idle. After a swipe, the feed, comments and search were
observable. Two Back keys finished 68013644 and resumed 208148872 in
task 627 at 01:25:13. No XRDroid crash or ANR appeared in the event log
for either run. These checks do not cover every registration overload.

For a failed panel Application, the bootstrap still has both the guest
ContextImpl and Application before restoring the LoadedApk association.
Either may own a dispatcher, depending on when setOuterContext ran.
The rollback snapshots each owner's receiver keys under the Framework
lock, then calls forgetReceiverDispatcher and unregisterReceiver outside
that lock. This leaves host registrations and NC1 filters in place. The
cleanup does not inspect immersive host contexts or derived contexts.

The 1.6 unregister handler at ELF 0x1bdde4 reads a strong Binder, releases
the reference and writes an integer reply. Those calls alone do not prove
the lifetime of the corresponding registration. The finishReceiver
handler at 0x1c4124 reads and writes a Binder, result fields and trailing
integers. The audit checks ordered BL sites against PLT imports. These
observations do not establish the original rollback behavior.

Unscoped implicit and sticky worker sends remain outside this adapter.
Dynamic and manifest priorities are not interleaved, and abort does not
propagate from a dynamically registered receiver to the manifest chain.
The panel fixture covers fresh preferences and a package lookup. Worker storage
and cross-process migration are unverified. PICO uses the 12-argument form of
scheduleReceiver. The older 9-argument signature remains unverified.
These ownership rules are based on Framework code and device observations.
The reference APK's exact implementation has not been established.

## Result request ownership

With `--exports`, the audit reads function lengths from the output of
`sanbuff-cpp/tools/ghidra/DecompileAll.java` and checks selected direct
AArch64 calls against the original libnative bytes. These are ELF addresses.
The check establishes the presence and order of direct call sites, without
claiming every branch executes or that the candidate uses identical code.

- Operation 13 reaches 0x15892c and 0x157a98. The latter calls 0x157bf8
  before resolving the owner at 0x157368 and dispatching at 0x1569f8.
  Through 0x1934b8 and 0x193500 the result reaches transaction construction
  and submission at 0x190f04 and 0x191290.
- Operation 20 reaches 0x18adb0 and 0x15872c, then the same 0x157bf8.
- The 1.6 record function at 0x1580c0 stores eight owner and request-code
  pairs. A duplicate code updates in place. A ninth distinct code evicts
  the first record. A missing code returns -1 from the consuming lookup.

In the forwarding branch of 0x1c6204, the original resolves the caller
from the incoming Binder at 0x156684. It records the code through 0x18ad84,
0x1586c8 and 0x1580c0 before writing the outgoing parcel. The earlier
handled branch at 0x1c8434 can return without this registration.

XRDroid uses the attached Activity and checks its host and supplied token
at the ActivityTaskManager boundary. C++ records the caller before entering
the delegate. If the delegate throws or rejects the start, rollback
excludes only that insertion. A synchronous callback may already have
consumed the entry.
This failure handling is a local adaptation. The reference ARM64
instructions at 0x158138 compare the code at offset 4 in an eight-byte
pair and update the owner in place. At capacity the count returns to
seven before append. Both commands reach 0x157bf8, which compacts the
pairs and decrements the count on a match. The audit checks these
operations in the reference APK.

Only the eight live entries can supply a result owner. While delegates
are outstanding, C++ retains the original pairs and the ordered edits in
a temporary journal. A rejection rebuilds the pairs without the failed
insertion. A consumption removes its code at the same point in the
sequence, even if the owner changed during rollback. No Java callback
is replayed. Retirement, restoration, detachment and rebinding follow
the same ordering. The journal is cleared when the last delegate returns.
No lock spans the Java delegate call. Both
operations consume the same C++ request table before resolving the instance. The latest registration
wins when two live callers reuse a code. An unknown or retired code cannot
select a recipient. In 1.6, operation 20 resolves the positive owner via
0x158c30 and calls onRequestPermissionsResult. It does not schedule an
ActivityResultItem.

Nested full-table rollback (B3110 r252). On 2a73815 the fixture filled
codes 80 through 87, rejected an outer launch of 79 and accepted 88
inside its delegate. NC20 delivered 80 and 82 through 88. The failed
outer insertion had restored 80 while the successful inner one discarded
81. Only 88 should have changed the original FIFO.

In r252 a successful full-table insertion was charged the oldest
eviction. The enclosing launches retained the newer
displaced pairs and their consumption state for possible rollback.
Replacing a code in place does not shift the candidates. This preserves
the eight-entry order observed at ELF 0x1580c0. Rollback of a rejected
delegate is an XRDroid extension. The reference instruction sequence
does not establish its behavior for nested failures.

Installed SHA-256 `8a2500921f8935a3af97b5dedfefe25fb3355f3c3c6f301523541c5726a0627d`.
The fallback probe delivered 81 through 88 once each with one and two
rejected enclosing launches and an in-place update of 87. It also
exercised queued NC13 delivery, replay rejection and caller recreation.

Displaced updates (B3110 r262). On 9bcf883, two rejected starts (79,
78) temporarily displaced 80 and 81 from a full table. Their delegate
successfully registered 80 again. A subsequent 88 evicted 81, leaving
P80 and P82 through P88. Swapping displaced pairs had treated 80 as a
new insertion. Reapplying the surviving edits makes it an in-place
update. NC20 then delivered P81 through P88. As with r252, the reference
establishes the normal table operations, not the delegate rollback policy.

The fallback fixture read the native saved order for updates of both
80 and 81 with 78 accepted and rejected. All four passed, along with
eviction-reentry, activity restoration (PID 17319) and displaced package
rollback. Installed APK SHA-256 was
`66e738afc6f3522ae807f2ee99123dd11d315e916e1043906b4a638882bd11df`.
Journal storage scales with edits during overlapping launches. A delegate
that never returns delays release of those edits and any pinned tokens.

Stopped Activity release on B3110 (r241). On the previous APK, Android
destroyed stopped caller 15197059 without finishing it at 01:56:35.280.
After the cover finished, Android resumed 15197059 at 01:56:35.348 but
request 97 timed out. The native teardown had retired the pair with the
instance. This differs from configuration recreation, where the guest
and its request owner already survived.

When Android releases a non-finishing instance outside a configuration
change, XRDroid now frees the session and slot but keeps the Binder in
the affected entries of the same eight-pair table. A detached entry has
no selectable owner. Only binding that token again can reconnect it.
An abandoned token can stay until replacement or eviction. The Binder
never survives process death. The r244 path below restores codes only.
The 1.6 DEX traces for NC13/14/20 and the native pair lookup do not
establish how 1.6 handles a released caller.

On the fixed APK, Android destroyed 143897879 at 01:58:45.761 and resumed
it at 01:58:45.829. The returned action and result code matched. The
extended fallback run also verified NC13 replay rejection and a single
NC20 permission callback after release. The fixture explicitly requests
release. The low-memory destroy during Douyin search motivates this case
but does not prove Douyin had a pending result or that it caused an ANR.

Installed SHA-256 `a53c239b0e26d5207be57b841c8f92aa158c6257778395d0145a89b1d797d9f8`.
The fallback, provider and activity suites passed. In Douyin PID 998
the system destroyed record 203501214 for low memory at 02:03:44.664.
Search finished at 02:04:03.176 and 203501214 resumed at 02:04:03.572.
The return was checked using system events and the live view hierarchy
because the accessibility dump timed out. Bilibili HD used
c2.qti.hevc.decoder.low_latency in PID 13675 and returned from detail
13751020 to the recommendation window. No XRDroid am_anr or am_crash
events appeared during these two runs.

Guest saved state (B3110 r242). The r241 APK passed the result check
but failed the extended release test with `released state null`. Guest
creation always received null. The system only saved the stub hierarchy.
The API 36 framework.jar ActivityThread methods callActivityOnSaveInstanceState,
performLaunchActivity and handleStartActivity show the Instrumentation
calls, loader assignment and ordering around performStart. Sanbuff 1.6
libnative export 00182460 lines 228 and 633–639 caches creation and
launch methods. Neither that cache nor the ten matching direct DEX sites
proves an identical saved-state implementation.

XRDroid now puts guest state in a separate Bundle under the system
Activity state. The guest decor opts out of parent hierarchy saving.
Native dispatch sets the guest loader before creation, then uses the
same Bundle for restore and post-create on first start. Configuration
adoption still keeps a live guest and skips the new-instance callbacks.
The fallback probe passed with guest marker, Fragment, TextView and
callback ordering checks. It does not cover process death, persistent
Activity state or recovery from a malformed guest Parcelable.

Installed SHA-256 `8d14fc1aa22c6ba6cfcf33a1d3106afa162135e70edc59b4b63b9ccabb0582bb`.
The activity and provider suites also passed. Douyin PID 13171 resumed
205750615 after closing search 81677016, retaining its original window.
Bilibili HD played with c2.qti.hevc.decoder.low_latency in PID 19191
and returned from 83892768 to recommendations. Neither run logged
an XRDroid am_anr or am_crash. Only the fixture forced instance release.

Numbered panel process restart (B3110 r243). The fixture first stops
and releases the guest Activity, then its own isolated test process exits.
Android restarts the same task when the covering host Activity finishes.
An earlier attempt to exit immediately after saving without releasing
the Activity removed the record on this device. The test covers only
the retained-task path, not a force-stop or arbitrary process death.

On r242 the restored process 19326 received its previous PID in the
saved Bundle, started the service and handled explicit mail. Both
implicit manifest deliveries were absent (42 instead of 54). The old
process had held the slot, so NC1 correctly declined the stale reservation.
Registering after the validated claim alone was insufficient. On r243b
both PIDs saw five receiver declarations but the second found zero
filter groups instead of four when opening AndroidManifest.xml by name.

The startup and validated late claim now share the C++ panel registration
path. Confirmation only triggers registration on first lease acquisition,
outside the pool lock. The existing Application-ready publication still
applies. The Java archive reader selects the APK by its AssetManager cookie
and checks the manifest package. Where findCookieForPath is unavailable,
the name lookup still has to match that package and can miss filters.
These lease and resource handling choices are XRDroid adaptations. The
1.6 NC1 receiver table audit verifies class/action layout, not this recovery policy.

Installed SHA-256 `e18029fa6ab3a1c0826cf5a35c21537c97041b58e8baeadf5168fc6fae811f93`.
Android released record 258403883 in task 736 at 02:23:27.931, reported
PID 21805 dead at 02:23:28.445 and restarted that record at 02:23:28.485.
PID 22290 reported claimed=0 at NC1, then four filter groups and one
registered row at confirmation. Both PIDs passed the ordered sequence
42/54/42/42/54/42 with local Service and receiver ownership.

The repeat passed from PID 23107 to 23387. The zero-filter panel,
WebView visual callback and ordered broadcast suites passed as well.
Douyin PID 24209 registered 53/53 primary rows and returned from search
to its original feed window. Bilibili HD PID 24303 registered 18/18,
played via c2.qti.hevc.decoder.low_latency in PID 26815 and returned
to recommendations. Neither application logged an XRDroid am_anr or
am_crash during these interactions. Only the fixture exited mid-task.

Activity result after process restart (B3110 r244). The panel now starts
the host cover for result 98. On db373ac Android restored record 129815023
in PID 26369 after PID 24774 died. Both the saved state and broadcast
checks passed but the result timed out. The request pair belonged to
the dead process. The reference traces through 0x1580c0 and 0x157bf8
establish the bounded request table. They do not establish persistence.

The stub keeps the process start time and up to eight outstanding codes
in its own saved state, separate from the guest Bundle. On a different
process start, native launch binds the system token first, then imports
those codes into the same NC13/NC20 table before guest creation. No old
slot or Binder is deserialized. Restored entries precede live launches
in eviction order, skip collisions and never evict a live request.
Same-process releases keep using the live table so an already consumed
code cannot return from an earlier snapshot.

Installed SHA-256 `f3e7c5a0010d4d6402438b82631a0df8ea4e8bfcfeef3a86a8103582e617a853`.
PID 26921 exited at 02:31:11.746. The host cover returned RESULT_OK with
action panel-result. Android restarted record 21843434 in task 754 at
02:31:11.829. PID 28328 verified the previous PID, current PID, request,
code and payload. This requires Android to retain the task and supply
saved state. The snapshot cannot account for changes after saving if
the process dies before Android saves again. No real permission dialog
or simultaneous restoration of multiple tasks was tested.

The second run passed from 28329 to 28882. In the same-process fallback
suite NC20 consumed 88 while stopped, then rejected its replay after
release and delivered 87 once. The WebView visual callback passed.
These were fixture runs. The Douyin and Bilibili traces above are for
the previous APK and do not exercise this cross-process result case.

The reference resolves the transaction token via 0x158b08 and 0x1566bc.
Ghidra's INDEX.tsv counts body bytes, including non-contiguous blocks.
Check the fallback BL at 0x158bf4 directly against the APK.

At 0x18d300, the reference resolves ActivityResultItem.obtain before the
constructor. The APK relocation entries at 0x255958, 0x255960 and 0x255970
give the List, List/boolean and IBinder/List signatures. The argument array
at 0x193500 carries the result list at offset 0x30. The 0x19201c item
builder consumes that slot for type 9. This differs from the equally sized
ApplicationThread schedule arguments used for services and receivers.

Operation 13 consumes the request once. C++ constructs ResultInfo and
resolves ActivityResultItem in reference order. The APK audit checks
the null resultWho at 0x1934ec and the Intent argument passed through
x5, saved at 0x19352c and loaded into x6 at 0x193830 for the ResultInfo
constructor. The reference builds a
ClientTransaction at 0x190f04 and submits it at 0x191290. XRDroid obtains
the local ApplicationThread and calls ClientTransaction.schedule. It accepts
the void and RemoteException signatures. A scheduling failure does not replay
an already consumed request. PICO API 36 uses the token/list item constructor,
ClientTransaction(IApplicationThread) and addTransactionItem.

The system owns the queue. A temporary Handler.Callback matches only the
exact in-process transaction object, never a request code, Intent or current
page. It detaches when the last pending transaction is taken. Unrelated
messages continue to the earlier callback. C++ checks the page, host and
token at delivery, then temporarily directs the registered record to the
target. Reentrant code can see this binding. The stub and original lifecycle
state are restored on normal return and when Java throws.

Foreground delivery goes through ActivityThread.H and TransactionExecutor.
A guest awaiting NC14 starts this transaction in PAUSED. After dispatch,
Activity.mResumed is read back only for the same page, instance and interval.
A queued resume is a no-op if Android already completed it. On PICO API 36
compat change 78294732 can force RESUMED even for a covered page. For that
case the adapter uses TransactionExecutor.executeNonLifecycleItem with
the last transition excluded. This keeps the detail page in front.
The temporary callback scope and covered-page handling are port adaptations.
On older transactions that expose getCallbacks instead of getTransactionItems,
the covered-page path uses ActivityThread.handleSendResult on the registered
record. Older platform signatures still need real-device coverage.

### Interrupted result delivery

On PICO API 36, a throwing foreground onActivityResult can interrupt
the pause/result/resume sequence. Restoring the registered record alone
leaves the guest Fragment paused. After restoring the stub, the port
checks the same page, generation, target, token and Activity.mResumed.
If the previously resumed guest is now paused and the Framework exception
originates in ActivityThread.deliverResults, it queues a resume through
the NC14 scheduler. The request remains consumed. The recovery excludes
covered recipients and exceptions from lifecycle methods. The exception
origin check is platform-dependent. This is an observed port fix, with
no proof that Sanbuff uses this exception policy.

## Activity lifecycle

In the reference, case 14 at ELF 0x7df8c resolves the current owner and
Activity. The chain 0x18ad70 -> 0x15865c -> 0x158078 reads a locked
owner index at +0x40, adjacent to the request pairs at +0x44. Both
registration and NC20 use the same accessor at 0x156db4. NC14 never
takes a request entry.

In the reference, 0x18ec14 and 0x19151c contain calls to submit a
transaction, resolve an index (0x156654) and select it (0x18ad4c).
The resume path tests for a positive index at 0x191a58. The setter
0x157fa0 writes +0x40. Removal at 0x1573dc sets that field to -1 only
for the matching owner and removes its pending requests. The lookup
at 0x155c9c compares a native Binder identity against 24-byte entries.
See Ghidra 001816dc and 00182460 for BinderProxy and mNativeData.
These static sites do not prove a particular runtime ordering on PICO.

The original token allocator 0x155940 scans 24-byte entries for a zero
first word and returns its position plus one. Capacity starts at eight
and doubles. 0x155ad0 clears the record. 0x155c9c compares the identity
at offset eight and returns the one-based slot. These positions can be
reused. The separate result table still has a fixed limit of eight pairs.

XRDroid uses the same one-based position of the live Activity token for
launch forwarding, results, permissions, lifecycle transactions and UI
inspection. StubActivityActN selects a system component. Its class suffix
has no role in indexing the token array.

The reference loads the BinderProxy class at ELF 0x818a4 and the long
field mNativeData at 0x8254c. The audit follows their JNI cache stores
to the type check and field read in 0x155c9c. XRDroid uses the API 29
NDK Binder bridge for the native identity. An occupied Activity slot owns
one strong AIBinder reference. Lookup pins the incoming Binder before
taking the registry lock. The reverse lookup pins the slot under the lock
and converts to Java after unlocking. The final strong reference is
released outside the registry lock. An address is meaningful only while
both references are live.

Service tokens, completion receipts, Receiver finish tokens and Activity
transaction guards use the same native comparison. JNI object identity
remains appropriate for Activity instances, Contexts and Intent objects.
The bridge avoids a dependency on the private BinderProxy layout. Only
the PICO API 36 path has been exercised here.

The token is bound to the guest before onCreate so a synchronous launch can
identify its caller. Registration alone does not select the NC14 recipient.
A completed launch or an explicit selection by a bound host publishes the
slot in ActivityOwners. Detaching clears only the matching selection.
A detached bound token reserves its position until the replacement host
reattaches or the session is retired. Retirement removes live requests
and invalidates displaced requests before releasing the position.
Queued transactions still check the actual host and token. Reusing a
position alone cannot authorize an old transaction.

Pause goes to 0x191c54 and resume to 0x19151c. Both construct a
transaction at 0x190f04 and submit at 0x191290. The reference also resolves
performResume and performPause. Resolution alone does not prove invocation.

NC13 and NC14 share the local ApplicationThread, ClientTransaction
builder, schedule method and registered-record scope. On PICO API 36
the executor receives a ResumeActivityItem or PauseActivityItem through
ActivityThread.H. The older obtain-based ClientTransaction uses
setLifecycleStateRequest for these items and addCallback for results.

The APK relocation slots 0x255888–0x2558d0 identify the pause factories
and constructors. The argument builder at 0x19201c reads integer and
boolean arrays separately. The call at 0x191c54 supplies zero integers
and the four flags false, false, true, false. On this PICO build the
third flag suppresses duplicate pause reporting. Resume probes the
single-boolean factory first. The port uses explicit additional signatures
where the reference can discover a factory reflectively.

Delivery checks page, interval, token and stub before calling guest code.
NC14 skips a transition already completed by NC13. Stop invalidates
pending NC14 work and completes any outstanding pause via Instrumentation
before performStop. Start, restart and stop still use Activity.perform*
with an Instrumentation fallback for missing methods. The stub retains
window ownership. The temporary callback scope and lifecycle state
adjustment remain adaptations. Older platforms are unverified.

### Toast window attribution

PICO API 36 copies ToastPresenter.mContextPackageName from the Context
at construction into LayoutParams.packageName. Activity can supply its own
WindowManager, so a Context service proxy missed those windows. XrStubContext
uses the installed host identity during framework Toast construction.
This stack-based adapter depends on the platform class names. Normal
Activity package queries retain the guest identity.

### AppWidget queries at stop

The libnative registration at ELF 0x141400 resolves two widget transaction
IDs. The handler at 0x141610 reads a ComponentName and compares its package
via 0x14bf50. A matching guest receives an empty ID array. The handler at
0x1414ac changes the matching package filter to com.vdesk while preserving
category and profile. XRDroid uses the installed host package for that filter
on a guest-scoped AppWidgetManager. Null and unrelated filters pass through.
The adapter depends on the framework constructor and mService field. It
does not replace the shared system manager.

### Stub input and helper removal

StubActivity forwards input to its bound Activity. Android 13+ Back registration
is released on destroy. The host no longer loads an auxiliary DEX from a C++
byte array. The obsolete ActivityClient and Instrumentation proxies, blanket
content-service exception suppression and process-wide exception filter are
removed with it. Check both engine libraries and packaged DEX files for stale
descriptors with the candidate audit. The separate desktop layoutlib is
outside the Android package.

## Activity completion

Operation 14 reports resume (1) and pause (2). Do not add a finish opcode.
For the 1.6 ARM64 export, follow these functions in the libnative Ghidra
output produced by sanbuff-cpp/tools/ghidra/DecompileAll.java. Addresses
below include the Ghidra image base.

- 00182460 resolves StubActivity.finishHost into DAT_00358960.
- 002c92e0 reads a strong Binder, obtains a positive ID via 00256684 and
  calls 00258a60. It calls the cached finishHost method when the returned
  value is below one and the class and method are available.
- 00258a60 leads through 002576d4 and 00256758 to 00255c04. The last
  function counts entries with a nonzero first word at a 24-byte stride.

This identifies a count check on that path. It does not establish the
complete Android task routing policy in the original APK.

### System Activity ownership

Guest attach keeps the original Framework Instrumentation. The process-local
XrActivityLaunch adapter handles startActivity and startActivityAsUser calls
at IActivityTaskManager, before the Binder call. It resolves the resultTo
token through the C++ stub registry. Calls without a live token or a known
argument layout retain the original system path. For explicit in-package
launches only the Intent argument changes. The new Intent addresses the
caller's registered stub component and carries a copy of the guest
Intent, including its original action and extras. Each launch receives a
system ActivityRecord and token. Android owns the task order, finish, Back
and caller relationship. The C++ registry associates a live host with its
guest and keeps no previous page, decor or synthetic ActivityClientRecord.

The 1.6 ARM64 task manager table has startActivity at 0x24cf08
(handler 0x1c6204, including a branch to 0x18c324) and getActivityOptions
at 0x24cf40 (0x1c6080 writes two zero words and rewinds the reply on
success). The lookup of startActivityAsUser in 0x1c9920 alone does not
establish a third row. XRDroid retains that launch extension. The six
DEX files in the tested PICO API 36 framework.jar lacked getActivityOptions,
so this build has no equivalent reply adapter for that operation.

Install the launch adapter once on the main looper. Only successful JNI
registration and Java installation latch process state. Reinstalling on
each stub creation could wrap a guest forwarding delegate around another
copy of our adapter. On B3110 the forwarding fixture failed on 217ca14
with "nested ActivityTaskManager adapter after relaunch". Both fallback
and provider runs preserved the two delegates after the fix. Panel and
activity recreation also passed. In the r253 Douyin run, search records
4f8be7e and 3e999d7 both returned to 9200ebb in PID 7829. The second
visit included live and hot ranking tab selections. No am_anr or am_crash
appeared during that run. This does not establish the cause of earlier
TTTokenManager waits or the libalog SIGBUS.

StubActivity selects the receiving instance for nativeExc(14).
Result delivery does not change the lifecycle owner. A new child can finish
before its caller is stopped. When the caller resumes, the outgoing child
may still be awaiting onDestroy.
The device fixture checks both callbacks independently and verifies the
system caller and non-root status of the detail Activity.

The guest Activity object is still attached by the container. Several
guest classes share the same registered component within one worker.
The reference checks launch flags and ActivityInfo.launchMode at ELF
0x18c324. For the same current class it reuses the owner on SINGLE_TOP
or modes 2 and 3. Mode 1 alone does not set this branch condition.
The call through 0x18bdf0 reaches 0x193198 and 0x192cec. The latter
wraps the Intent in ReferrerIntent, builds a NewIntentItem and schedules
a ClientTransaction with the existing token. The audit checks the call
chain and the descriptor slots at 0x255928 and 0x255948 in libnative.so.

For an explicit main-thread startActivity without a result, XRDroid
checks the resumed owner, Binder, package and class before reuse. The
launch mode comes from the guest manifest. The transaction uses the
guest package as referrer and requests resume on legacy clients with a
lifecycle setter. Reuse creates no additional request or Activity slot.

Other starts still clear SINGLE_TOP, CLEAR_TOP and REORDER_TO_FRONT on
the shared outer component while preserving the guest Intent. This does
not implement clearing other pages above a covered target, cross-task
or cross-process reuse, or reuse for result-bearing starts.

## Application identity and package queries

The reference NC1 calls 0x1e0a5c before registering receivers. That routine
calls 0x1cb740, which reads, replaces and checks ActivityThread.sPackageManager
and ApplicationPackageManager.mPM. The field name mPM is at ELF 0x24b3e.
The audit checks those direct calls and the field string. This does not
identify every method handled by the original replacement.

XRDroid now publishes during NC1. Before registering receivers, C++
installs one adapter in ActivityThread.sPackageManager and the host
ApplicationPackageManager.mPM, then verifies both object identities.
The native engine retains the original delegate and the verified adapter
for the worker lifetime. Each NC1 checks both endpoints again. If either
reverts to the saved delegate, NC1 republishes the same adapter there.
A competing owner prevents installation. A partial publication restores
only fields changed by that attempt that still refer to this adapter.
Failed initial publication leaves no cached result and the next NC1
can retry. The guest Application does
not install a second process adapter. The unnumbered fallback starts
without metadata and delegates to Android until a launch is selected.

PICO API 36 creates a ContextImpl with three arguments. The optional string
supplies the operation package used to build AttributionSource. The two
argument form caused a SecurityException on resume when Autofill read
DeviceConfig through Settings. C++ now supplies the installed host's
operation package and retains the guest LoadedApk, resources and package
name. The legacy two-argument fallback has not been exercised. The OpenXR
Application retains the host-backed context.

### Connectivity ownership

In the 1.6 ARM64 library the NC1 helper at 0x7f4ac reaches 0x13d118
and the connectivity registrar at 0x144d80. The audit checks the four
transaction names and their handler addresses. getActiveNetworkInfo
(0x144ea4) and getAllNetworkInfo (0x145028) read legacy NetworkInfo
objects, call 0x145678 and serialize the results. That helper references
WIFI and CONNECTED. The two proxy queries share 0x1452fc. These four
entries do not show how the reference handles getNetworkCapabilities.
XRDroid preserves Android's network state and proxy settings.

On B3110 API 36 the Framework creates a separate ContextImpl for a
Service. The pre-fix fixture in PID 24393 reached onStartCommand after
Application and Activity network queries succeeded. A Service query then
threw SecurityException in ConnectivityService.getNetworkCapabilities
at AppOpsManager.checkPackage. The guest package did not own UID 10955.
In r258 the verified CREATE callback used the guest Application context's
ConnectivityManager in that Service's own cache when the operation
packages differ and the Application operation package matches the host.
This leaves the Service package, its base context and system checks intact.
The callback follows onCreate and cannot repair an earlier query or a
manager already retained by guest code. Tagged contexts and custom
Service context wrappers have not been validated.

With r258, the connectivity suite checked legacy queries, capabilities
and the default network callback against the host. PID 28426 covered
the panel, its Application, started Service and receiver. PID 29181
checked the first remote onBind and its Application. Activity and service
suites also passed. The installed APK SHA-256 was
`7c572a0e4052580a1461ea206db6e452e5d89a8da9c007464c7befdc8f7cc250`.
Douyin PID 28687 still showed the comment network error. The two AppOps
package errors at 04:28:35 preceded the comment tap, and the available
stack shows checkOperationRawForDevice. There was no DownloadService
start in this window or evidence of the fixture's ConnectivityService
failure. This test does not diagnose server responses.

On r258 a new query in PanelWorker.onCreate failed in PID 29236 with
the same package check (UID 10964). B3110's Service.createServiceBaseContext
uses the two-argument ContextImpl.createAppContext. ActivityThread calls
Service.attach before onCreate but reports CREATE completion afterwards.

In r259 XrStubServiceHost installs a process-local wrapper around the
connectivity fetcher before scheduling the guest Service. It delegates
to the original fetcher with the Application base only for an attached
Service with the same LoadedApk and Application, a different operation
package and an Application operation package matching the installed host.
The wrapper preserves attribution tags. Other requests use the original
context. This is a Framework adaptation using private fields. If installation
fails, the CREATE fallback still cannot cover onCreate. Tagged contexts
and custom wrappers remain untested. The NC1 evidence above does not
establish equivalent internal handling in Sanbuff.

The extended connectivity fixture passed on B3110 in PID 29838 (start)
and PID 32679 (bind). Each reused its manager from onCreate and the
installed Application kept its own distinct manager. Installed APK SHA-256
was `2089924db76c39de3db4ff74116279b89a42efd83cf35d429cef7bd79ebf010c`.
Activity, lateordered and service also passed. During the 04:38:24 to
04:42:05 Douyin run, PID 820 opened comments, search and ranking tabs.
Back resumed the original feed record (27558052 → 206560081 → 27558052).
No am_crash or am_anr was recorded. Comments still showed a network
error. The two AppOps package errors occurred at startup. No matching
Service.onCreate exception was captured in Douyin. The earlier token
wait and native SIGBUS remain unconfirmed by this regression.

### AppOps registration and PICO startup

The 1.6 NC1 registrar at 0x13d118 calls 0x1428b4. The latter copies
80 bytes from 0x24c140 and resolves five transaction IDs. The audit
checks the two descriptor pointers, the loop bound, the relative
relocations and both registration calls. checkOperation, noteOperation,
startOperation and finishOperation share 0x142994. checkPackage points
to 0x142bb8. XRDroid's Framework member names alone provide no evidence
of equivalent dispatch. This table contains no checkOperationRawForDevice,
the method in the B3110 system-server stack at 04:39:13.733. The
04:39:12.962 warning has no corresponding caller stack. Neither identifies
the client call site or demonstrates a connection to the comment failure.
No AppOps result or system permission decision is changed.

### Launch record ownership

The startup file and draw checkpoints are XRDroid diagnostics. On B3110
the r259 instrumentation fixture recorded an IOException during setup.
The subsequent failed reentry replaced it with IllegalStateException
and a late successful reentry moved the stage to first page created.
In r260 failure closes the pending launch. The first draw listener
removes itself outside draw dispatch, and queued checkpoints must still
own the active launch. Successful completion removes only the matching
PID and start time within its session. The library can still report an
earlier process's failure after an automatic restart. This fixes reporting
and callback lifetime, not the cause of a guest ANR.

B3110 r260 installed SHA-256
`deab7ce944c77ccf7267aa600d4e74080b5ed5ba8c3f468fb174cc2d6bae3531`.
The diagnostics fixture passed startup-first-error and startup-restart.
The activity and panel suites passed. On r259 Douyin PID 820 logged
three ready events for feed, search and return. With r260 PID 10852
logged one at 04:50:37.890 across records 241053500 → 50171825 →
241053500. Comments still showed a network error and two startup AppOps
warnings remained. No crash or ANR was observed through 04:51:30.

Bilibili HD PID 10500 also logged one ready event across 151746443 →
137036127 → 151746443. The video process (11369) used Qualcomm HEVC
for ten seconds. Following the feed resume at 04:49:15.413, the queue
was abandoned at .493 and MediaCodec reported UNKNOWN_ERROR at .495.
The feed stayed responsive. The cause of this teardown error is open.

### Package queries

ApplicationPackageManager.getPackageInfoAsUserCached reaches the process
package manager on a cache miss. A guest context adapter alone failed the
device test. The two process queries cover getPackageInfo
and getApplicationInfo for the current user and selected package. Other
users, permissions and UID checks stay with Android. For a claimed slot,
NC1 checks the selected private archive and queries its package before
registering filters. An envelope with a different verified archive path
can supply metadata when the standard private image is absent. The local
ContextImpl adapter also resolves archive components and providers.
A failed guest bootstrap discards selected metadata and clears the local
caches, leaving the original NC1 adapter in place. The guest ContextImpl has
its own widget manager. The host manager stays intact.

The panel Activity delegates preferences to the guest Application base.
Earlier package-prefixed preference files under the host are not migrated.
The fixture checks a fresh write and read in the same process.

### Private application locales

On PICO API 36 LocaleManager.setApplicationLocales uses the Context's
getPackageName method. Bilibili HD calls it during static initialization.
The system rejected the uninstalled package with CHANGE_CONFIGURATION.
XRDroid gives the fresh guest ContextImpl its own LocaleManager on API 33+
and the Activity retrieves the same manager. Reads and writes for that
package and user stay in guest preferences and update its Resources.
Other requests pass through. The host and device language remain unchanged.

This is an XRDroid compatibility adapter. There is no verified matching
implementation in the reference. It does not synthesize Activity recreation
or live propagation to another process.

## Application and thread class loaders

On PICO API 36, LoadedApk.makeApplicationInner calls
initializeJavaContextClassLoader before Instrumentation.newApplication.
The ordinary package case binds the current thread to mClassLoader. A
shared user ID or non-default application process selects Android's
WarningContextClassLoader. The check uses the declared application process,
which can differ from the process hosting an individual service.

XRDroid now keeps the archive unchanged and passes it to the shared native
bootstrap for Activity, Service and cold Receiver launches. A worker gets
its own ApplicationInfo and ActivityInfo. The stub context binds the loader
before the application factory runs. A successful launch honors a loader
chosen by the guest. A failed launch restores the exact pre-launch thread
loader even when onCreate replaced it. Reuse does not rebind the thread.
Shared-UID and custom application process cases retain the existing
thread policy on entry. Immersive startup skips this binding.

On PICO B3110 the d728f78 fallback probe reported a second ApplicationInfo
on the Instant Activity. Returning the right package name did not preserve
object ownership. Subsequent Activities now reuse the ready LoadedApk and
its ApplicationInfo, while each Activity retains its own ActivityInfo.
An existing worker with conflicting package, APK or expected process is
rejected. The initial Activity still uses getPackageInfoNoCheck. Service
and Receiver initialization also check the selected image before reading
live worker metadata. Per-delivery Receiver copies remain independent.

The cold ApplicationInfo builder uses the selected immutable data and
device roots instead of appending the package to a Context-derived path.
The reference helper at ELF 0x17ea08 writes the three storage fields.
That observation alone does not establish Java object identity in 1.6.
The ownership check is a Framework compatibility requirement for XRDroid,
where the worker Application, provider and class loader survive page changes.

PICO B3110 passed the fallback, activity, ordered, provider, rollback and
service suites with SHA256
39cd7b2bc7268f7bd2f17fb0a8fd4628e5fbd9c20894b411422292195c63eb60.
The fallback and provider runs checked the shared metadata and both
storage directories. These fixtures do not cover immersive applications.

### LoadedApk cache rollback

The reference lookup at ELF 0x195b34 reads ActivityThread.mPackages
through the field cached by 0x82460. It dereferences a package entry
when earlier lookups miss. This establishes why a retained entry matters.
It does not establish the reference failure cleanup policy.

PICO B3110 API 36 framework.jar classes.dex shows getPackageInfo taking
the mResourcesManager monitor before accessing mPackages. On the previous
build a throwing Application.onCreate restored currentApplication, provider
indices and package queries but left the failed LoadedApk reachable by key.

Activity, Receiver and Service cold loads capture the prior and installed
weak references under that monitor. Native Activity and Receiver launch
share ColdPackage, which calls the same XrLoadedPackage adapter as Service.
The native initializer verifies the cached referent after attach and at
the provider and onCreate validation points. A weak reference refreshed
to the same LoadedApk remains valid. A missing entry is accepted only
when Framework did not cache the initial load. No monitor spans guest attach, providers or
onCreate. Rollback compares both the installed reference and its referent
before restoring the previous entry or removing a fresh one. A live
Application retains its package even if the next Activity fails. A failed
worker still cannot change targets or retry arbitrary guest code in place.
The device fixtures check the failure against the prior package and
successful reuse against Application.mLoadedApk. The displaced suite
installs another live reference under the fixture key during onCreate
and returns normally. The previous build retained the guest loader.
On B3110 the native initializer now rejects this displaced owner, removes
the failed provider and receiver registrations and preserves the newer
cache entry. This controlled callback does not cover arbitrary concurrent
writes after validation or other Android releases. The libvhost cache
initializer at ELF 0x30cb0 also names mPackages. That field lookup alone
does not establish that libvhost implements the same rollback policy.

Native startup finalizes the thread loader while Application, receiver
and provider registration can still roll back. Only then does it discard
the pending provider batch. The JNI frame returns the validated LoadedApk
loader directly. The Application comes from the same process-owned global
reference used to validate reuse.

This is a Framework compatibility change. The reference APK DEX and both
ARM64 engines have no literal setContextClassLoader method name. That
does not rule out an indirect call through Framework code.

At ELF 0x1c41bc the reference finishReceiver checks pending state through
0x1987d0, 0x17d314 and 0x17c948. The JNI cache names sLastIntent at
0x84740. The conditional path selects callback 0x1c4640 with ADR x0 at
0x1c41d4 and calls 0x13cdc4 before reading the Binder. The callback reaches
0x17ca14 via 0x1987f4 and 0x17d338. The normal path in 0x13cdc4 selects
worker 0x13cf78 and waits on a condition variable until the callback slot
is cleared. The ELF audit checks the worker address and pthread imports.
The Ghidra export shows inline paths for reentry and thread creation failure.
The audit also checks the slot predicate at 0x13cf34, the branch after
pthread_cond_wait, PushLocalFrame(64), PopLocalFrame and the clear before
pthread_cond_broadcast. XRDroid receiver_worker.cpp uses a lazy detached
pthread attached to ART as a daemon. It serializes requests, runs reentrant
claims inline and uses an inline fallback if startup or frame setup fails.
Only global JNI references cross threads. The caller waits for its own
completion flag, so a following request cannot mask a completed claim.
The same worker handles claim, snapshot, optional action lookup and
Framework enqueue in separate synchronous calls. The caller validates
the envelope, initializes the guest on main and prepares ActivityInfo
before handing over global references to ActivityThread, PendingResult,
Intent and ActivityInfo. The worker constructs ComponentName, sets the
component, packs the Framework arguments and calls scheduleReceiver.
ActivityThread still runs the guest receiver on main. The reference
callback reaches lookup and dispatch within one invocation. This
evidence does not establish how the original groups multiple receivers or handles abort across processes.

The 1.6 libvhost row at ELF 0xcc7c8 has IActivityManager$Stub and
TRANSACTION_finishReceiver relocations. At offset +0x18, where libnative
stores its handler, the packaged host image has zero and no .rela.dyn
relocation. This does not exclude runtime initialization. The guest callback
addresses above are specific to libnative.

The ARM64 finishReceiver handler at ELF 0x1c4124 uses a separate loader
for result data. The collector at 0x195994 calls 0x195b34, which checks
the package of mBoundApplication.info and can read an mPackages weak
reference. It caches the LoadedApk.getClassLoader result and passes the
loader to the readBundle helper at 0x14db10. The audit checks the direct
call chain and the argument transfers at ELF 0x1c449c through 0x1c44d0.
The loader moves from x0 to x2. The decoded Bundle is saved at sp+0x98
and passed as x2 to writeBundle at 0x14da14. The audit also checks the JNI method names
and descriptors loaded into x2 and x3 in the cache initializer at ELF
0x82460 (Ghidra 00182460).

XRDroid still relies on ReceiverDispatcher for registered receivers and
final results. It selects the host bridge's class loader before dispatch.
On PICO API 36 this broke the explicit ordered result when a worker
returned a Parcelable defined only in the guest. In deliver_broadcast,
set the Intent and existing result Bundle loaders from the actual callback
class before transferring PendingResult. This keeps the Framework token
and leaves null extras absent. Manifest delivery still uses scheduleReceiver.
The device test covers callback behavior, while the original manager
transaction and its LoadedApk lookup remain separate implementation gaps.

## Process loading

The original EngineSoLoader skips the dex helper, loads vhost in the main
process and tries a versioned engine before falling back to native elsewhere.
XRDroid ships two independently linked engines built from local sources.
VApp loads libnative.so for :stub1, numbered Activity, Service and Receiver
workers, WebView renderers and the isolated archive inspector. Launcher
processes such as :venture and
:library use libvhost.so. The host build excludes guest-only nativeExc cases
at compile time. Both engines need the ordered broadcast completion callback.
libventure.so supplies SDL, the XR launcher and session management only.
The base :stub1 component does not own a numbered Activity lease.

### Filter ownership and ARM64 syscall inventory

The reference libnative at 0x24e8d8 stores 17 pairs of syscall numbers
and diagnostic names. The original libvhost lacks this table. The
candidate now keeps both fields together and uses sysinfo for number
179. The audit reads the ordered pairs from both APKs, resolving the
original RELA addends and the local RELR in-place pointers. It rejects a
copy of the ordered table in either host library. This checks table data,
not the generated per-process filters.

JNI_OnLoad is compiled once per role. The host build rejects a worker,
renderer or inspector routed to it by mistake. The isolated inspector is
an XRDroid extension. It loads libnative for the BPF installer but keeps
the six shared nativeExc commands because its logical role remains host.
The launcher continues to load libvhost. On PICO the diagnostics suite
sends a fixture archive to the isolated process and checks the returned
launcher component, implementation, category and panel flag.

## Load and startup boundaries

The reference ARM64 JNI_OnLoad entry points are libnative 0x7ca50 and
libvhost 0x2e45c. The worker library excludes the host and WebView renderer
from its early engine-selection block. The seccomp install branch is
conditional. Seeing a call in the ELF does not prove installation succeeded.
The later host-attach decision is separate from early engine selection.

In libnative the NC1 branch (0x7d134) reaches the application initializer
at 0x1a6728. Its rebind path runs through 0x7f4ac to 0x7eab4. NC15 reaches
the same helper through 0x1bccf4. These are conditional calls and neither
command implies a successful ART change. The reference audit checks the
direct branch sites against the original ELF and Ghidra function extents.

Both XRDroid libraries publish the VM and determine the role in JNI_OnLoad.
The :dex helper returns after the property bridge. Other processes initialize
the runtime, register agent capture and perform the first Framework cache
pass before returning to Java. A C++ initialization exception now fails the
load. Missing optional cache entries can still be retried during target
configuration. Neither nativePrepareDirs nor nativeExc starts the engine.

When generation files are missing, libnative attempts to lock .gen.lock,
checks readiness again and holds any acquired descriptor through compatibility
and Framework setup. libvhost disables generation and skips the lock.
This checks ordering only. XRDroid still probes ART read-only and retains
its own Framework cache and target recovery logic.

To inspect packaged ARM64 call sites, add `--candidate-symbols build/windows-android-arm64/bin`
to the audit command with `--candidate <apk>`. Both GNU build IDs must
match the unstripped binaries. This checks the current NDK's direct BL
sites in address order. Inlining or block reordering may require review.
An extra release site can belong to exception cleanup.

PICO run r225 used APK SHA-256
`2cd61e51a36a3aa2db4cdd678362c9f6f7fe13cfaf0a9fe06a25aa295468553e`.
Service PID 32164 reported TSYNC complete at 23:55:50.124, bootstrap
complete at .127 and the NC1 package manager check at .128. The service,
diagnostics, dex, fallback, ordered, renderer, immersive and quest suites
passed. These fixture results do not establish third-party app compatibility.

JNI_OnLoad installs the existing TSYNC filter for stub, act, svc and rcv
before application initialization. The isolated inspector also requires
the filter, independently of its host dispatcher role. An unreadable
process name or failed installation aborts loading. The launcher, :dex
and WebView renderer skip this filter. The target mapping is published
later, before guest code runs. This role policy does not reproduce every
engine-selection condition of the reference.

The BPF installer reports completion separately from the layer count. A
positive kernel TSYNC result identifies a conflicting thread, even if its
ID equals the expected layer count. Each layer makes one TSYNC request
as in the reference installer at 0x23502c. A conflict, EINTR or EAGAIN
now fails loading immediately. The former 64-attempt loop was local to
XRDroid. This can expose transient failures previously masked by retries.
An EINVAL compatibility install remains permitted. Any layer installed
via prctl keeps the scope at thread-fallback across subsequent layers.
This reports installation history without claiming all threads are covered.
The unused PLT installer has been removed.

On PICO B3110 the paths and ordered fixtures passed with the 0.3.1.1 APK
(SHA256 f6c6fb72a3fac9c4138df83a01a4bfeb5c256b847913c36672e4686bd1bba5aa).
The stub, two receiver workers and a service worker each reported 19 layers,
zero fallback layers and no conflict. The seven Android native cases in
tests/android/service_device/seccomp_status_test.cpp simulate status inputs.
The device did not exhibit a real TSYNC conflict or EINVAL fallback.

Target selection now converges on prepare_runtime_image for the worker
and renderer. A bare NC1 without an image no longer probes ART. When NC1
only claims a process lease, preparation waits for the validated image.
NC15 and NC16 use the same stage on publication. It observes one loaded
libart.so image before updating LD_LIBRARY_PATH and preparing directories.
The log describes symbol availability, never ART state. XRDroid preserves
Android debugging and verification settings. It does not perform the
reference runtime mutations or load libraries from debug properties.

On PICO B3110 API 36 the system libart.so SHA256 was
a6b950ddd76f3c70dccfe74c683a6e99b10977d000a757bfe0d108e215fb2a9c.
The dynamic symbol table defines Runtime::instance_. Neither target
method was exported and no .symtab was present. The in-process read-only
probe agreed. This cannot establish the outcome of the reference runtime
calls or equivalence on other Android builds.

The worker and renderer fixtures used host APK SHA256
f80eb8573f036922b391ef0a277ec6c9135166a363375d725eb8111ef067344f.
The kernel reported 20/20/20 filters in :stub1 and 1/1/1 in :wvr0
for main, instrumentation and newly created threads. The difference of
19 agrees with the installer report. Counts alone cannot establish
identical BPF instructions, syscall behavior or every thread's coverage.
The reference installer returns a layer count on success. XRDroid
retains a separate completion flag and aborts JNI loading on failure.

### APK library entry ownership

The reference audit reads the Ghidra INDEX.tsv produced by
sanbuff-cpp/tools/ghidra/DecompileAll.java and checks the ARM64 BL sites
in the APK. In libnative 0x1ec4e8, the ownership test at 0x1ed2b8 precedes
the install-directory lookups at 0x1ed47c. The exported C shows that the
reference recognizes multiple install prefixes. Static order alone does
not establish which branch ran on a device.

XRDroid accepts the selected image followed by !/lib/arm64-v8a/<leaf>.so
for reads and metadata after guest path publication. It uses the flat
extraction directory from xr_library.cpp. The previous host-path exclusion
could hide the selected entry, while a global .apk! suffix rule could
redirect unrelated images. The scoped rule replaces both behaviors for
library entries. Other install aliases and arbitrary archive contents
remain outside this mapping. A bare game.apk is unchanged, so Cubism's
Directory.CreateDirectory failure on that path remains unexplained.

PICO B3110 reproduced ENOENT before the change. The paths, selection,
immersive, quest, service and ordered suites passed with host APK SHA256
68ca750f273db755e494674d58b09c363601fdc4afc5bf5dd359f94e51b1eabc.
The fixture checks file identity and contents, not dynamic loading.

The selected library alias also supports getxattr and statfs metadata
reads. The PICO fixture writes a user attribute on the direct file,
then reads it through the APK entry. The old alias returned ENOENT.
The test compares filesystem ID, block size and block count on both
paths. Neither operation adds write access through the alias.

### Guest image and storage publication

The ARM64 reference helper at ELF 0x7eab4 calls directory preparation at
0x7e238. The decompilation places it after library search path handling.
This establishes the shared native entry, but does not prove rollback
semantics on the reference device.

XRDroid resolves scoped storage through the installed Android Context.
A single configureEngineTarget call supplies the selected image and
guest layout. C++ stages mappings in the unpublished table and validates
image paths. Both worker and renderer update LD_LIBRARY_PATH before native
directory preparation. The common writer lock covers preparation and
restoration of an absent, empty or populated value on failure. A directory
already on the path still requires preparation. The lock serializes engine
writers only. Other readers may observe the provisional environment value.
Only success publishes the mapping table. Rollback does not remove created
directories or undo later Application initialization failures.

The PICO paths probe exercises a rejected library directory via
XrStubRuntime and a file blocking the native directory setup. It checks
the old package via NC1, the environment and the original data directory
inode. The rejected package must have no visible guest mapping.

### Immersive window and guest ownership

PICO B3110 ran the immersive and quest probes against APK SHA256
39cd7b2bc7268f7bd2f17fb0a8fd4628e5fbd9c20894b411422292195c63eb60. Both used the guest Activity for loader initialization and
instance creation. Android's current Application remained the fixture host.
The Android window owner retained the XrImmersiveActivity component while
the guest retained its own component, Application, loader and storage.
There is no need to rewrite the guest Activity.mComponent for these cases.

| Guest configuration | Layers | Runtime and system returned | GLES session |
| --- | ---: | --- | --- |
| Guest Activity declares pvr.app.type=vr | 0 | Pico XRRuntime() / swan | 67 formats |
| No guest VR tag, packaged Quest layer | 1 | Oculus / Oculus Quest 3 | 67 formats |

The second row is the compatibility layer's reported identity on the
same PICO. The loader confirmed XR_APILAYER_VENTURE_quest_compat and the
layer logged window owner binding. In a separate control without either
a guest tag or a layer, the runtime rejected xrCreateInstance with -1 and
reported missing VR metadata. The installed host Activity carried the tag
in all three cases. These are XRDroid platform extensions.

The frame probes on the same build each skipped one non-renderable frame
and submitted three nonempty frames. Each checked its GLES image before
release, observed VISIBLE or FOCUSED during submission, completed
xrRequestExitSession and xrEndSession and saw Activity pause and destruction.
This validates runtime acceptance. It cannot certify the headset display
or long-running rendering stability.

A separate private-library launch of Cubism reached FOCUSED on B3110.
The Quest layer reported the first accepted frame with one guest layer.
The log in src/quest_layer/layer.cpp requires XR_SUCCESS from the downstream
end_frame call and a nonzero guest layer count. This run used the existing
imported image. It did not test fresh import or prove Sanbuff parity.
Interaction stopped at the Meta account requirement. Unity also reported
Directory.CreateDirectory on the existing game.apk file and a version
parse exception from SaveFileView.SetProgressString. Their causes and
impact on game progress remain unverified.

### Application reentry and data ownership

NC1 calls 0x1a724c with local storage. Its method cache at 0x1a70bc
resolves getDataDir and getAbsolutePath. The renderer at 0x1bcf38
uses getPath. The reference call sequence does not establish the behavior
of a second synthetic Application callback with a different Context.

On PICO B3110, 32a9b95 retained the selected package but created virtual
under a second Context during NC1. XRDroid now initializes the bootstrap
directory under the target selection lock only when no root is present.
Repeated NC1 still retries package manager publication in workers. In a
renderer it reads the package under the renderer lock without running
worker initialization. The paths and renderer fixtures both check the
package and absence of the alternate directory. The fallback and rollback
fixtures also passed with APK SHA256
bcbba051506227852381110b5196d22292920d0591f0dd6d943b26e669737719.

### Binding a target to a worker

The original ARM64 NC1 selects process-specific records and reaches the
0x7eab4 helper. NC15 and NC16 reach that helper through 0x1bccf4. These
call sites do not establish how the original handles a conflicting second
launch. XRDroid uses the following ownership rules for its worker pool.

The ARM64 getters at 0x1a3b50, 0x1a3dc0, 0x1a3e18 and 0x1a3e70
all call 0x1a3ba8. The reader selects the record bank at 0x1a18ec and
reads a field with 0x1a1b78. A successful lookup can reach the conditional
PID update at 0x1a4d20. The audit checks these branch destinations.
They do not establish a concurrent selection policy in the original.

XRDroid reserves a worker for the first successful complete selection,
before the caller constructs its LoadedApk. The complete target includes
the package, image, library, Application, profile, host identity and all
storage roots. An identical request succeeds without rewriting the table.
Other selections require a fresh worker, even after Application.onCreate
fails. Failed directory preparation before publication leaves selection
open. Readers use a single immutable path table after publication.
The lock covers native selection and the binding transition. Application
and provider callbacks run outside the lock. Intent-only bootstrap cannot
replace an already configured target. The old Intent debug-property
preload has been removed.

NC15/16 renderer setup is scoped to the four private WebView processes.
Worker target configuration is rejected there. The paths and renderer
device suites exercise both directions. The fallback and rollback suites
repeat the original request and change each of its twelve fields in turn.
The selection suite starts eight callers at one barrier in an unbound
worker. Four request one image and four request another. It checks the
winner through NC1, LD_LIBRARY_PATH and the mapped files directory inode,
and verifies that the other root was never created. This does not cover
process death between selection and attachment.

### Worker identity after process death

The ARM64 allocator at 0x1a3050 uses the nonempty isolation argument
stored at +0x1a8 to set the flag at +0x18. The role check at 0x1a4b60
excludes Activity and Receiver. The conditional update at 0x1a4d20
uses +0x1c for PID and +0x20 for its start time. Helper 0x1a5208 reads
field 22 from proc stat, counting twenty tokens after the command name.
The audit checks the branches and instructions, and C++ asserts the
record offsets. A named Service process alone does not set this flag.

XRDroid retains its own worker PID at +0x0c and process lifetime file
lock. The reference's isolated-client start time is not populated for
ordinary workers. An exit request must find a matching session and held
lease. An earlier unlocked row or an old session with the same numeric
PID cannot stop the scan. A matching worker whose monitor is not ready
returns the retry result. No exit is requested from the stale row.

The lease device suite uses a temporary pool across two instrumentation
processes. The first claims a service slot and exits. The second verifies
reclamation, simulates PID reuse in the unlocked first slot and checks
the exit state at +0xdbc of both records. It sets monitor readiness in
the fixture. It does not exercise actual PID wraparound or a running
Service consuming the request.

### Library directory selection

The reference NC16 bind path calls 0x1bbff4, then the same 0x1bccf4
renderer initialization used by NC15 before binding through 0x1bca38.
The audit checks these calls and the strrchr, getenv and setenv imports
in 0x7eab4. The reference can derive lib beside the APK.

The native target setter and Activity Intent parser now select one image
and library directory together. An explicit directory wins. Otherwise a
private image keeps its sibling lib when process paths are refreshed.
Implicit renderer images retain files/target_apk/<package>/lib.
The ARM64 renderer at 0x1bccf4 calls 0x1bcf38 for Context.getDataDir()
and File.getPath(). The format string and strings at ELF 0x24dd5 and
0x1fc5f select virtual/<profile> for a nonempty profile and virtual
otherwise. NC15 and NC16 now use this root without changing the worker
storage layout. Invalid components and overlong paths are rejected before
publication. A missing renderer data directory no longer reuses the last
context. The reference does not establish these failure safeguards.
Renderer and target selection share a single LD_LIBRARY_PATH
writer. It compares whole components and preserves a long existing value.
These are deliberate robustness improvements over the reference's bounded
append. A successful update only establishes the environment value. It
does not establish dynamic linker namespace resolution or ART availability.

PICO B3110 passed renderer, paths, selection and diagnostics using the APK
with SHA256 a9b2386767dcee6c784a815bd531eb136c91bc69d3926c59457e197de8d19bec.
The renderer test used separate NC15 and NC16 profiles, confirmed Chromium
IChildProcessService and observed child death after unbinding. This covers
fixture binding and path state, not page rendering in a guest application.

### Renderer binding

The reference NC16 creates ServiceInfo and CreateServiceData, invokes
ActivityThread.handleCreateService, looks up the token in mServices and
returns Service.onBind's IBinder. A successful package lookup alone
does not establish a renderer connection. The reference assumes
com.google.android.webview. PICO B3110 uses com.android.webview with
exported, isolated, external Chromium services.

The NC16 helper at 0x1bbff4 passes capacities 256, 64 and 256 for
TARGET_PACKAGE, TARGET_PROFILE and TARGET_WV_SERVICE. The audit verifies
the ARM64 capacity loads and each call to 0x14de8c. The original uses
snprintf. XRDroid rejects truncation to avoid aliasing a different
profile. This limit applies to the NC16 Intent and leaves NC15 unchanged.
NC16 reads TARGET_WV_SERVICE into 256 bytes and defaults
to SandboxedProcessService0. XRDroid keeps that default. It rejects
overlong names instead of binding a truncated class. The native dispatcher
checks the stub owner and numbered Chromium class before shared renderer
initialization. Previously a rejected call could still create the profile
directory and append a library directory. The PICO renderer fixture
reproduced this with an Application passed in the Service slot. It now
checks rejection before publication and a separate successful child bind.
This guard is specific to the Android child-service adapter.

The reference calls 0x1bccf4 before 0x1bca38. XRDroid checks the base
and profile directory types before provider lookup and rechecks them at
publication. Native code obtains ApplicationInfo from the active system
WebView package and passes it to the Java isolated binding adapter.
This differs from the original fixed PackageManager lookup. In PICO run
r226 the renderer suite observed com.android.webview and a real Chromium
IChildProcessService. Blocked paths and oversized profiles made no
additional bind attempts. XRDroid stages the paths
before binding and delays publication until the isolated child returns a
live Binder. The Android child has its own process environment. This order
keeps a provider miss or duplicate bind from replacing the NC1 package
and library path. No renderer mutex spans the Binder wait. If publication
fails, NC16 releases only the newly acquired connection. NC15 publishes
directly using the same RendererImage.

NC16 returns the isolated child's Binder directly. A connection callback
cannot replace a handle already held by a client. The stub retires a
disconnected binding on the main looper, checking its identity before
unbinding. A new bind can also retire a dead handle before queued cleanup.
A live child still rejects duplicate binds. Clients must request a new
binding after losing the original handle.

On PICO B3110 the fixture injects onBindingDied on a real provider
connection. Before the fix the child remained alive past the five second
deadline. The main-thread retry now observes the original Binder death,
obtains a distinct live Binder and tolerates late callbacks from the old
connection. This covers the adapter contract. An unsolicited WebView
crash and guest browser recovery have not been exercised.

On PICO B3110 a missing numbered service previously changed renderer
state even though onBind returned null. The renderer suite checks that
failure, a profile blocked by a regular file, a successful retry on the
same stub and rejection of a second bind with a live child. It also binds
a separate system-created stub and observes Binder death on unbind.

XRDroid keeps NC16 and its target initialization in C++. The stub binds
the numbered Chromium service on the current WebView provider through
Android bindIsolatedService and returns the child Binder unchanged.
This deliberately delegates service creation and isolation to Android.
The four stub services are app-private to avoid exposing this binding
to unrelated callers. The original exported them. Routing keys are
removed and the child always receives a Bundle. The synchronous onBind
wait is bounded to two seconds in the renderer stub process. Unbind or
destruction releases the connection. The fixture checks binding and
release directly. It does not prove that guest browser requests use the
stub, that a page renders, or that another provider is compatible.

### Guest WebView routing before NC16

In the reference APK the Framework bind handler at 0x1c1a78 calls
0x1bb5e0. That helper checks 0x1bbed0 before choosing a numbered stub
through 0x1bbee8. The option at config offset 0x108 starts clear after
0x188950. The config parser writes it at 0x188d2c and the routing helper
reads it at 0x1bbedc. AppRepository.load defaults webFp to false and
AppConfigFile.write serializes webFpEnabled as web_fp. A declared stub
or a direct NC16 test cannot establish that every guest uses this route.

On PICO B3110 with com.android.webview 138.70.18-rc.g723b1361 the
webview suite started the guest Activity in :actstub1. System service
logs show that process binding Chromium SandboxedProcessService0 directly.
The guest loaded local HTML, observed its title, positive content height
and a visual state callback on an attached view. Both ordered deliveries
returned 54. This verifies page readiness with the default system route.
It does not establish displayed pixels.

XRDroid exposes the renderer route separately from the profile ID. The
private profile editor saves webViewRenderer in xr-config.json. It defaults
to false. This setting controls binding only and does not enable WebView
script injection. The profile key remains independent. In the guest
ActivityManager adapter the route requires an explicit external bind to
the active provider. Native code checks the Chromium class and clamps
the decimal suffix to slots 0 through 3. Malformed suffixes are rejected.
The Framework adapter copies the request, removes bit 31, clears the
isolated instance name and passes the original connection to Android.
The stub receives TARGET_PACKAGE, TARGET_PROFILE and TARGET_WV_SERVICE.
The reference uses a native Binder transaction here. XRDroid uses the
Java Framework proxy and Android's external child binding inside NC16.

PICO r229 saved the route through the profile screen on the default
profile. Guest PID 10412 requested slot 0, PID 13085 returned the
SandboxedProcessService0 Binder through NC16 and the guest reported
the visual callback. Both ordered deliveries returned 54. The fixture
uses the same four renderer declarations as the production app. An
earlier single-slot fixture could silently retry on service 1, so the
test now requires the first service. Multi-tab reuse and provider changes
while a connection is active remain unverified.

The route was retested after a visual timeout with an already connected
child. In the instrumented repeat, PID 13174 reported the expected title
and an attached view but zero content height at page finish. Height was
768 after 30 ms, followed by the visual callback. The fixture now waits
for title, attachment and layout before requesting visual state and checks
all three again at completion. The earlier timeout did not log those
individual conditions, so its exact cause remains unconfirmed.

## Dispatch boundaries

### Panel process ownership and the Douyin reproduction

The NC1 branch at ARM64 0x1a6728 calls 0x1af380 for a nonempty
process name, with 0x183e68 as its registration fallback. The reference
does not establish a dependency between registration success and service
ownership. XRDroid previously published the panel session only after at
least one successful registration. On B3110 r238pre a guest with zero
primary actions started in PID 17140, then created PanelWorker in 21148
and delivered PanelMail in 21161. Both reported a different Application.

The panel lease records session identity separately from NC1 registration
availability. The lookup checks the slot, profile, package,
session and live kernel lock. Explicit components use the panel even
without a registered action. The NC1 broadcast selection still requires
registration. Immersive sessions do not publish a panel owner. The
initial process-wide registration indicator was replaced in r239 by
the class and action lookup described under NC1 process receivers.

On B3110 r249 the panel fixture published a second launcher selection
while the first session was still live. With e14ad72, PID 19843 retained
its lease but the first session selected StubServiceSvc1 and
StubReceiverRcv1 for its own main-process components. The probe checked
the destinations before delivery to avoid starting duplicate Applications.

Private component requests now resolve the caller's session directly in
the native Activity pool under one shared lock. The receiving stub checks
the same owner. Registered process broadcasts still require the selected
session, exact slot and matching receiver registration. This does not
transfer an old panel to a new session. The reference APK audit follows
libvhost nativeAllocateActIdx through 0xb5bf4 to 0xb4d28 and checks the
act selector, ten slots and 0xdc0 stride. The session lease and extra
Panel components remain XRDroid extensions.

Installed SHA-256 `b6cc7dea1c125a077064ba9185bdcd8cd3a3b63e9ffbcb7005e29f777d0fc4ba`.
The Service and receiver both executed in PID 20882 after reselection.
The new session and wrong profile did not match. After process death
the original session could no longer resolve a slot or PID. Activity
recreation and late worker provider publication also passed.

Activity reentry after reselection (B3110 r250). On 716ed7c the panel
fixture kept the Service and receiver in PID 24521. Starting a child
from the original Activity then reassigned its live lease to the latest
launcher selection. The child still resumed, so a PID or screen check
alone missed the ownership change.

The launcher includes the session in the host Intent. A cold start
validates it against the selection when present. An older untagged
root receives its validated session and profile before routing children.
Warm numbered panels check the inherited configuration and native
owner PID without repeating target configuration. The native lease
accepts its first header and identical confirmations only. Process death
still permits a fresh claim. This session tag is an XRDroid extension.
The 1.6 NC1 record lookups prove process selection but do not establish
how a concurrent launcher selection is handled.

Installed SHA-256 `8a46638cd19436899bb773d2e36d95c97000741e02665d0ef7f014539d1d7ef3`.
Panel PID 24811 retained the original slot through the child launch and
the guest Intent had no host session tag. The separate lease test in
PID 27100 invoked JNI directly, rejected a different session and
reconfirmed the original. Activity restoration, WebView visual completion
through NC16 and fallback result delivery passed in the same build.

On the same APK, Bilibili HD PID 26438 opened a video. Four workers
imported 44 providers each. PID 27664 created the Qualcomm HEVC decoder
output pool at 03:22:21. Back restored the recommendation window before
the test stopped the host at 03:22:44. Douyin PID 27232 opened search
bcbe33 from 9076f5c. The accessibility trees showed the selected tab
moving from trending to live and back. They do not verify network content.
At 03:24:16 Framework accepted both search widget deliveries in PID
27232. Search finished by app request at 03:24:45 and 9076f5c was
foreground again. Both runs logged one panel bootstrap each and no
am_anr or am_crash. Only the fixture forced reselection. These runs
do not explain the historical coroutine wait or SIGBUS.

On r238 the installed APK SHA-256 was
`a362caf6943f3e0d4a0cdbbdbe531f717bdfe915b24451fc56e27cb3ec16a168`.
The no-action panel, Service and explicit receiver shared PID 18225.
The registered case shared PID 18690 and completed two NC1 deliveries
with result 54. Both rejected the wrong slot, profile and session.
The service lease probe reclaimed a dead worker. The immersive fixture
retained the host Application and submitted three OpenXR frames.
The repeat no-action run used PID 21781. After stopping the isolated
fixture, the next instrumentation process confirmed that the old session
header remained but the owner lookup returned zero. The Quest layer run
bound the Android window and submitted three frames in PID 22081.

On the same build Bilibili HD PID 22859 registered 18/18 receivers.
PID 23702 decoded video with c2.qti.hevc.decoder.low_latency. Back
returned to recommendations. Douyin PID 23266 registered 53/53,
opened and closed comments, and entered search. Android destroyed
the stopped feed record 179159750 for low memory at 01:34:08. After
two Back keys, search record 51865940 finished and 179159750 resumed
in the same PID at 01:34:26. No XRDroid ANR or crash was recorded in
either interval. This run did not observe DownloadService or widget
delivery in Douyin. The zero-action case is covered by the fixture.

On PICO, a pre-fix fixture (PID 16029) read the guest process name in
Application.onCreate and the host :actstub1 name in Activity.onResume
39 ms later. The old code always restored AppBindData.processName after
preparing the Application. A successful panel bootstrap now keeps the
name for the lifetime of the worker. Failure and immersive bootstrap
restore the previous value. PID 16203 reported the same guest name at
both callbacks after this change.

The input ANR for PID 2438 showed the main thread parked in runBlocking
under TTTokenManager.addRequestHeader. The same stack appeared in the
watchdog for PID 15685. It does not identify the coroutine's wait owner.
After the process-name change PID 17939 reached DownloadService, which
started a second Application with the main process name in :svcstub1.
PID 17939 then exited with SIGBUS at libalog.so +0x5014 calling memcpy
(the tombstone resolves the libc implementation as memmove).
After routing main services to the panel, a widget broadcast initialized
another main Application in :rcvstub1 and PID 19109 exited at the same
native site. These observations establish duplicate initialization and
the crash site. They do not identify which file mapping faulted.

The B3110 libc.so Build ID aa4df89a8ce0ae379dd2400bed672c82 matches
the PID 17939 crash. At 0x9ed1c the instruction is
`stp x10, x11, [x3, #0x30]`. With x3 equal to 0x70b660afd0, the
destination starts at 0x70b660b000, exactly on a 4096-byte page
boundary. This narrows the SIGBUS to a destination write.

The matching libalog.so (Build ID 0507ec160bf3f0dc3154f915ccb187cfb005b3e9)
maps a shared writable file at 0x4aa0. The write path checks capacity
at 0x4fe8, reloads the length at offset 0x1a at 0x4ffc and copies
x19 + x23 bytes at 0x5014. In PID 17939 the destination range was
[0x7f9b, 0x80a3) relative to x27, with the fault at +0x8000. Neither
a concurrent resize nor a specific backing file is established.
The saved log lacks the memory map and reports no fault address. It cannot
identify a truncated file or link that write to session reselection.

When the selected panel has a live Activity lease, main-process services
and explicit manifest receivers now use private registrations in its
:actstubN process. The receiving stub checks the session, profile, archive,
package and declared process. Android still issues the registration token
and invokes NC22 for service starts. The existing Framework dispatcher
reuses the live Application. Declared remote services and isolated services
keep their worker route. The extra Panel registrations are an XRDroid
extension. Sanbuff 1.6 declares StubServiceSvcN and its NC22 worker gate
is narrower. Dynamic NC1 receiver registration is unchanged.

PICO B3110 run r232 used Douyin 41.1.0 and installed APK SHA-256
`451f1428e8c275e134cbb86af76c819f2d625f022317de4657cfd153f8914b26`.
PID 24131 started at 00:46:10. Comments opened and closed, an upward
swipe changed the feed item, search opened and the live and trending
tabs were selected. Two DownloadService requests targeted Panel1 at
00:47:38. At 00:50:39 the same PID accepted scheduleReceiver for
SearchWidgetWordWithToolsProvider and SearchWidgetWordWithToolsProvider2.
The process remained foreground past 00:52:04 with no new ANR or crash.
Back dismissed search suggestions. PICO SystemUI decor PID 7659 received
the tap at (70, 66) inside its touchable region. At 00:55:18 a Back key
reached PID 24131. Android recorded app-request finish for 102092529
and recreated 44067498 in task 514 after a low-mem destroy. The feed
returned in the same process. Opening Featured showed a rate-limit
dialog at 00:55:41 and testing stopped there.
The real DownloadService target receipt was not observed. The separate
fixture PID 20660 verified the full service callback, shared Application,
loader, explicit broadcast, WebView visual callback and two ordered results.
Service, ordered, webview and immersive suites passed. This test does not
cover every gesture, cold worker handoff or prove a specific mapping race.

### PendingIntent ownership in service workers

B3110 run r232 recorded two push worker crashes (30424 and 30852) on
Bilibili HD. PendingIntent.getBroadcastAsUser reached the Android
getIntentSenderWithFeature call with the guest package and host UID.
The same SecurityException reproduced in the mixed-binding fixture on
the old APK (31910) when a ContextWrapper supplied the guest name.

NC1 publishes routing state. NC22 can start a service, but a later SDK
thread can create a sender independently of the service callback.
XrActivityManager therefore attributes the creator package at the two
getIntentSender entry points, only for the active guest. No other package,
feature, flags, user or destination is translated here. The fixture checks
creation and cancellation, not subsequent delivery. The audit resolves
Sanbuff 1.6 arm64 TRANSACTION_getIntentSender rows at libnative.so
0x254058 and libvhost.so 0xccc68. Both +0x18 slots are zero on disk
without a relocation. Neither row proves runtime argument handling.

In r233 the fixture passed, but Bilibili HD worker 1140 then failed at
IAlarmManager.set from XMPushService. The fresh guest Application now
uses the installed Application's AlarmManager under the same ownership
check as NotificationManager. Android retains its scheduling policies.

B3110 r234 installed SHA-256
`ad60204536150173e01497dc9e4ab498f948618e6ec898968fcf0f18eb383b42`.
Service (including a non-wakeup alarm set and cancel) and WebView passed.
Bilibili HD started at 01:03:28. The push worker PID 6270 created
XMPushService and survived through 01:04:38 without a restart. PID 6198
used c2.qti.hevc.decoder.low_latency on the detail page. Back returned
to recommendations. No XRDroid crash or ANR was recorded in this interval.

On the same r234 APK, Douyin 41.1.0 PID 4782 opened and closed comments,
changed feed item, entered search and returned after two Back keys.
At 01:05:25 DownloadService reached Panel1, Framework CREATE returned,
local completion kinds 0 and 1 arrived and ticket 1 was published.
Android destroyed the stopped feed record 108152690 for low memory,
finished search 236512696 by app request and resumed the feed in task
603 at 01:06:06. The same process remained responsive through 01:06:16
without an ANR or crash. Featured was excluded after the earlier rate limit.

The two reference entry points select on the integer command. XRDroid
compiles the worker-only switch cases out of libvhost. VApp selects the
engine at load time. A single switch dispatches shared commands 1, 17,
18, 19, 21 and 23. Only libnative includes 13, 14, 15, 16, 20 and 22.
It checks the cached role because XRDroid's archive inspector loads
libnative but only accepts shared commands. Reserved codes return null.

The table describes the JNI boundary only. A startActivity interception
reaches the same-top decision through the ActivityTaskManager handler
(0x1c6204 to 0x18c324), outside nativeExc. NC14 reads the selected owner
to request pause or resume. NC13 and NC20 consume pending result requests.
NC22 submits start arguments. Binding and service completion have distinct
entry points. Adding cases to nativeExc for those paths would change the
reference interface.

| Operations | libnative | libvhost | Role |
| --- | --- | --- | --- |
| 1 | yes | yes | process initialization |
| 13, 14, 20 | yes | default | Activity result, lifecycle, permission result |
| 15, 16 | yes | default | renderer initialization and binding |
| 17, 18, 19, 21, 23 | yes | yes | profile, property and symbol queries |
| 22 | yes | default | service start arguments |

In the reference, StubService.onStartCommand passes the stub, intent and
start ID to operation 22. The libnative ELF branch at 0x7d3e4 calls 0x1981c8
and reaches 0x16c00c. The class lookup at 0x16c44c separates creation
(0x17bcb4) from reuse (0x17bdb8). The former calls 0x17afe4 before
0x17b564. The latter calls the same 0x17b564 with the stored token.
The successful paths reach 0x16c57c with a class and start ID. The JNI
case ignores the submission result and boxes START_NOT_STICKY (2).
A boxed 2 cannot establish registration or callback completion.

At 0x17bd58 and 0x17bd5c the ARM64 caller zeros w4 and x5 before
0x17bd60 calls 0x17afe4. Mode w4 is saved at 0x17b00c, tested at
0x17b15c..0x17b168 and selects scheduleCreateService at 0x17b1a4.
The nonzero-mode manual CreateServiceData branch is separate. XRDroid
uses scheduleCreateService for both first START and first BIND. Failure
to resolve this method now fails creation instead of trying the other
mode. The PICO fixture checks the actual Service.mToken from onCreate
through start, bind, unbind and destroy, including a local reservation.

The helper at 0x1969bc obtains the service message codes from 0x1979c4.
The latter looks up CREATE_SERVICE, SERVICE_ARGS, STOP_SERVICE and RECEIVER
and uses 114, 115, 116 and 113 as fallbacks. The direct calls checked here
do not establish how the original would handle malformed XR envelopes.

The reference serviceDoneExecuting handler at ELF 0x1c3510 reaches
0x198548 and 0x16c61c. After matching the pending start it calls
0x1a2848 from 0x16c988. The store at 0x1a2890 writes startId at +0xcb4.
Both this writer and the shared STOP writer at 0x1a28ac call 0x1a1978
and 0x1a19b8 around their payload. The version at +4 becomes odd during
a write and advances to the next even value on completion. STOP has its
own command sequence at +0xcb8 and class at +0xcbc. The monitor at
0x198ea0 calls 0x1a2960 to read those two fields.

XRDroid now versions the four-byte START receipt under the pool lock.
It leaves concurrent class-stop data intact and does not advance the
command sequence. The service fixture checks for a version delta of two
on a second START for the same live instance. It also checks that the
sibling survives a targeted stop. The pool still uses file locks. The reference checks a
stable version while copying STOP data.

The reference monitor at 0x198ea0 directly calls 0x198070. That helper
resolves message codes and calls 0x16d850, which looks up the registration,
clears running state and checks bindings before 0x17bee4. The STOP path
continues through 0x17b9e8 and 0x17afac to 0x17ace4. The audit checks
those direct branches. XRDroid now consumes the stop sequence on its
attached native monitor under the Framework queue lock. Only the Android
STOP message invokes the actual component destruction. A restart can
invalidate an outstanding sequence before the monitor claims it. Whole
worker connection release and the idle stub check still use the main
looper. The service fixture holds one sibling inside onStartCommand,
checks that the other stop is consumed before release and observes
handleStopService after release.

In XRDroid a worker lease alone cannot authorize START. A live Android
registration must be resolved before the target is admitted. Local BIND
can supply an existing registration but cannot start a service through
operation 22 with that same local request. The dispatcher checks package
and APK against the configured worker. It cannot reconfigure the worker
from a service request or from an earlier launch. Only create_for_stub
can enqueue CREATE after the worker has prepared its guest Application.

The DEX audit checks the local boxing and argument sequence for both
artifacts. If a compiler changes register moves, inspect the new sequence
before updating the check. XRDroid keeps a main-thread and teardown guard
and the Android start ID for stopSelfResult. It no longer reads the target
extra or posts a second onStartCommand. The Java preparation step returns
only a registration token. Native START and BIND look up the registered
stub in ActivityThread.mServices by that token. The target has its own
token and is verified separately when Framework returns CREATE.

Service CREATE now resolves ServiceInfo and the worker's providers and
receivers from one PackageInfo read per CREATE attempt. The native builder
shared with Activity and Receiver prepares ApplicationInfo on cold start.
A ready worker reuses LoadedApk.getApplicationInfo(). Java selects the
worker process name during initial setup, initializes the loader and
checks object identity before scheduleCreateService. It no longer parses
the APK again or replaces ServiceInfo.applicationInfo. Previously the
native temporary copy assigned the credential root to both storage fields.
Java replaced that copy, so the previous code alone cannot establish that
Framework observed the wrong root. The reference helper at ELF 0x17ea08
writes separate dataDir, deviceProtectedDataDir and credentialProtectedDataDir
fields. Matching the complete worker creation sequence is still unverified.

PICO B3110 passed service, fallback, provider, ordered, paths, renderer
and rollback with APK SHA256 471a92f8d603dfa34baec0dc9bd9f660c25c6561fdbaac00ce1500f77b90173f.
The fixture checks ApplicationInfo identity and distinct package-specific
storage roots inside Service.onCreate. One worker returned from twelve
Framework CREATE operations including repeated Direct1 and sibling services.
The DEX and ELF audit checked 10 direct calls in each APK and both dispatch
inventories. It does not establish internal runtime equivalence.

Binding has independent dispatch paths at 0x15c4c4 and
0x166ae4. XRDroid selects the operation and process scope in native_exc.cpp.
The 1.6 helper at 0x7e0c4 looks up Integer.intValue on java.lang.Integer.
The port keeps the null default and rejects other types before dispatch.
Rejecting malformed objects is a defensive choice, not a claim about the
original runtime under invalid JNI arguments. The service code
under src/launcher/platform/android/engine_port/service is split by responsibility.

- dispatcher.cpp handles CREATE, START, publication checks and receipts.
- binding_dispatch.cpp tracks in-process requests and Framework bind results.
- stop.cpp handles stop requests, ownership checks and retirement.
- registry.cpp keeps start records, connection state and stop tokens separate.
- process_slots.cpp tracks leases for the Android process roles.

### Binding reservations

The reference DEX onBind loads zero and returns it immediately. In the
Ghidra exports for ELF 0x15c4c4 and 0x166ae4 the two calls to 0x193f80
name scheduleCreateService and scheduleBindService. Both use the same
token within each path. The second path can skip CREATE based on bit
zero at offset 0x28. The audit checks the direct call sites in the APK.
This evidence does not establish a particular cancellation algorithm.

Operation 1 at 0x7d134 calls 0x1a6728. The reference queries process
name, target, profile and package through 0x1a3b50, 0x1a3dc0, 0x1a3e18
and 0x1a3e70. These calls establish early process lookup. They do not
prove that the original installs a Java ActivityManager observer.

Both APKs now return null directly in StubService.onBind. The DEX audit
checks the two instructions in each. In XRDroid, nativeExc(1) installs
a process-local publication observer for service workers. Guest identity
is unset until validated configuration. The first system publishService
with a null binder resolves the live stub by its Android token. Only a
matching component with a private session can prepare the target. Failure
leaves the original null publication intact. This platform adapter depends
on access to the ActivityManager singleton. An unavailable observer cannot
handle a cold bind. There is no Java pendingPublication slot.

The worker keeps each pending envelope under its target registration. Only that exact object and token
can consume a reservation. A copied object or replay cannot take another
client's place. UNBIND can cross Binder, so it cancels by outer identifier
within that registration. Cancellation keeps the service pinned until
the posted callback releases the reservation. These are local safeguards.

The XR adapter uses Android's registered stub for cross-process entry and
publishes the target Binder through the system. In-process clients can reuse a
live registration or create a sibling in a verified worker. A cold Activity
process, opaque binding flags and some background callers still require the
system route. The original remote IStubService transactions are not reproduced.
Profile details remain read-only. Remote transaction behavior and the full
desktop editor remain separate from the direct DEX call inventory.

See [headset regression tests](../tests/android/service_device/README.md)
for real Android lifecycle, binding, ordered broadcast and receipt checks.

### Notification channel ownership

The ARM64 reference calls the notification registrar at ELF 0x140fe4
from 0x13d118. Its two transaction lookups are enqueueToast and
cancelAllNotifications. The latter callback at 0x1411e4 conditionally
writes com.vdesk into the outgoing parcel. The nativeExc audit checks
both lookups and the host string from the reference instructions.
This evidence does not establish a createNotificationChannels handler.

On PICO the guest Application's NotificationManager passed the private
package to createNotificationChannels even with the host op package.
For the panel Application, prepareApplicationContext now caches the
installed host Application's notification manager before attach. The
guest keeps its LoadedApk and package name. The Activity already gets
the installed manager through the wrapper. No process-wide notification
singleton is replaced. This is a compatibility adaptation. Channel IDs,
notification tags and cancelAll scope are shared with the host. Separate
derived contexts and posting guest resource icons remain unverified.

### Private content observer batching

The 1.6 ARM64 NC1 path through 0x13d118 calls 0x1419d8. The APK audit
checks the IContentService descriptor, registerContentObserver lookup,
wildcard handler 0x141a1c and the URI reader 0x141adc. The reader tests
the com.vdesk. authority prefix. This registration path provides no
evidence that Sanbuff implements an in-process notification collector.

On B3110 the installed /system/framework/services.jar SHA-256 was
`4000d43af39ef65c0eb9ae9c210b1fc63c558f2dcc27066eb530e05489f4137d`.
ContentService.ObserverCollector.collect appends a URI to a list keyed
by observer, UID, self-change, flags and user. Dispatch uses the collected
list. In a private local notification the UID, user and flags are fixed
and self-change follows the observer transport. XRDroid now groups
matches per observer in input URI order, keeping repeated matches.
In r263 this adaptation covered local private authorities only.

In r262 PID 17320 the fixture registered a then b and notified b then a.
The observer saw separate callbacks a and b, then two more callbacks
for a single b matching both a subtree and an exact registration. On
r263 PID 18614 and restored PID 18615 each saw one ba batch, one bb
batch and an aa batch with skip-descendant flags. An independent observer
received one self notification. Neither got callbacks after removal.
Installed APK SHA-256 was
`3b5f51aa589d1dd0c485e6945ef22584dddce328d52e688fa4060470890794e2`.

The r230 ANR dump does not implicate this path. Matching the first
PID 2438 thread dump to its waiting channels shows futex_wait.cold for
all eight X.1aeM.LJJJJLL stacks. The only BinderProxy.transactNative
stack belonged to #AnrOptThread (6976) querying process memory. The
two watchdogs were sleeping. No wait owner follows from these samples.

### Observing a private provider across processes

In r263 the B3110 fixture's Service successfully called the panel's
Primary provider. Registering an observer on the very same authority
then reached system_server. PID 21389 died in handleServiceArgs with
a SecurityException from IContentService.registerContentObserver. Import
of a ContentProviderHolder had not established observation of that URI.

In r264 each process uses the enabled, non-exported, non-multiprocess
declarations in its selected archive, even when it has no local providers
and no live remote holder. Subscription lifetime follows the observing
Application. A change can originate at the provider or at a client.
Local delivery retains self filtering and batching. On API 33+ an
installed Application with a valid session can also receive notifications
through a dynamically registered, non-exported Android receiver. Its
action includes host, guest, profile and session. Sends are package
restricted and registered-only. A recipient ignores its own PID and
checks each URI against its private declarations before local delivery.
The last unsubscribe or a failed Application releases the receiver.
No new manifest component or application-defined Binder endpoint is used.

This is an XRDroid adaptation. The 1.6 wildcard registrar does not prove
equivalent transport. Cross-process delivery is asynchronous and subject
to Android broadcast scheduling and parcel limits. It does not start a
dead process, replay missed notifications, or implement synchronization
with external accounts. Older platforms retain local handling only.
The routing fields distinguish cooperating processes under a shared UID,
not a security boundary between them.

On B3110 the activity fixture saw notifications in both directions
between Service PID 23604 and panel PIDs 22832 then 22833. The same
subscription survived the panel replacement. A wrong profile and stale
session did not trigger callbacks. A further change after unregister
produced no third callback in the observation window. Installed SHA-256
was `bbda8c7c6ef9f21899da9ad5f80fb78fc77b272ebd389f2b619c325b4b2133d3`.
This fixture crash has not been established as a cause of Douyin's ANR.

The lateprovider and lateempty runs subscribed before a holder existed.
Workers 24150 and 23868 received both updates and both panels received
the reverse insert. The rollback suite also passed. On the installed
build Douyin PID 24300 had 46 eligible authorities and 52 local providers.
The system showed the subscription. Comments still reported a network
error and both startup AppOps warnings persisted. Search and ranking
navigation returned to the same feed record (42530304 → 101383874 →
42530304). No ANR or crash was recorded through 05:20:47. This run
does not demonstrate a second Douyin process consuming a notification.

### Provider ownership on failed startup

The 1.6 ARM64 registrar at ELF 0x1c5428 resolves getContentProvider and
passes 0x1be290 to the IActivityManager registrar. The handler calls
0x1bea34 to resolve holder fields and 0x14d598 for parcel decoding.
The audit checks the callback address, both transaction lookups and
the ContentProviderHolder class and info field against the APK. It also
checks the order of the reply status read, holder decode, three field
reads, Binder lookup at 0x1df620 and AParcel_readStrongBinder. The
success path examines an existing reply. This does not establish that
the handler starts a missing process or unwinds a failed Application.

The separate publishContentProviders entry at ELF 0x1c3c80 copies the
caller Binder and reads the list count. The reference compares that count
with 512 at 0x1c3f74 and uses ContentProviderHolder.CREATOR in a loop.
The ARM64 audit verifies the Binder and count imports, both string
loads and the calls to 0x14d598 and 0x14c538. These checks describe the
reference parcel format, not a limit on private archive metadata.

XRDroid publishes the ContentProviderHolder returned by
ActivityThread.installProvider. A class-name/Binder pair lost the
ApplicationInfo of the original provider when imported in another
process. That made a working remote transport appear to belong to the
consumer. Workers now receive a Framework ParceledListSlice of actual
holders via a private service or receiver envelope. This is still a
different transport from the reference IAM transaction. No guest
authority is published to system_server.

Before import the receiver checks the selected session and the archive's
package, component, authority, process, export policy, UID and APK path.
Only live, enabled, single-process providers are eligible for forwarding.
A multiprocess declaration stays local. The original holder and its info
go to installProvider together. The worker does not replace a remote
provider's ApplicationInfo with its own.
During startup the C++ bootstrap retains a pending batch through
provider callbacks, Application.onCreate and owner validation. Java
records the identities of newly installed Framework records. Failure
removes only matching entries under the provider lock. The callback
itself runs outside that lock. Success drops the pending batch.
The device fixture checks all three local indexes in both outcomes.
The fallback fixture also verifies a service worker can call the original
Activity process's provider and that its Application and defining loader
belong to that process. A Binder pool thread need not inherit the main
thread's context loader. The provider suite captures the imported client
record and Binder before deliberately failing worker startup. It checks
both indexes from the main queue before process retirement, and the
original provider remains registered in the Activity process.

Provider replacement on B3110 (r245). The numbered panel exercise keeps
a real Service in another process while Android restores its caller.
On 2d31525 the same Service in PID 30190 initially read provider owner
29481 but failed to read 29482 after restart. A first attempt checking
only isBinderAlive also failed in worker 30842. The API 36 framework
DEX shows acquireExistingProvider checking transport liveness under
mProviderMap and handleUnstableProviderDiedLocked removing the dead
reference and the authority entries for that Binder.

Imported transports now register a death notification. It retains no
Application and performs no Framework calls on the Binder thread.
On the next matching worker envelope, the existing session and process
key must match. Only a dead transport with matching replacement metadata
is eligible. Framework removes the old reference with no report to
system_server for this private connection. Installation occurs outside
the provider lock. The worker commits the replacement list only after
successful installation. Failed imports unlink their death notifications.
The original APK audit confirms ContentProviderHolder acquisition and
publication but does not show this envelope-based recovery protocol.

Installed SHA-256 `a305a5a144e03a548b8dd40df0a697a5e2119aefb741e798120acb3c9dd6ec3b`.
At 02:38:32.578 worker PID 31259 received the death notification. The
new panel initialized its provider at 02:38:32.707. At 02:38:32.754
the worker replaced Primary and the same service UUID reported the
new owner 30960 instead of 30313. A caller holding the old Binder must
still reacquire the provider. This does not recover before an envelope
supplies a new holder or test concurrent installation of one authority.

The repeat passed from 30961 to 31383 with worker 32440 and an unchanged
service UUID. Provider rollback, ordered broadcast and service suites also
passed. Douyin initialized 52 local providers and returned from search.
Bilibili HD initialized 44 in the panel and imported all 44 in each of
ijkservice, pushservice, download and web. PID 4864 played using
c2.qti.hevc.decoder.low_latency and returned to recommendations. Neither
run logged an XRDroid am_anr or am_crash. Only the fixture exercised
transport replacement.

Late first publication (B3110 r246). On 3aec884 worker PID 8866
initialized two local providers and imported none. The first private
lookup correctly missed. The panel published Primary in PID 722 at
02:45:42.248. The same Service got a second start at 02:45:42.318 but
still reported Unknown authority. Refresh could replace a dead Binder
but had no record for a remote provider that had never been imported.

An enabled, non-multiprocess provider declared for another process now
keeps a copy of its declaration without a holder in the session batch.
This also covers a worker with zero local providers. Outgoing transfers
skip these entries. Incoming holders must match the declaration and
session before Framework installation. A first import skips dead-Binder
removal. A later replacement uses the ordinary death handling above.
This path still needs an incoming worker request carrying the holder.
The 1.6 getContentProvider and publishContentProviders audit establishes
the holder format but not an equivalent protocol for late publication.

Installed SHA-256 `98323581e4dc5e285bf9767eef5b47a446a08a77198a6baa9271554207086f25`.
Worker 9383 imported Primary at 02:47:10.749 from PID 3946 and replaced
it at 02:47:11.950 with PID 5182. The empty-worker run logged attach/app
in PID 10160, then resolved PID 8984 followed by 9566. In both runs the
same Service UUID survived the initial miss, import and replacement.

Worker to panel publication (B3110 r247). On 39296ed the panel in PID
10682 received a worker broadcast but ContentResolver.call for the
worker's private First provider returned no owner (probe value -1).
The worker routes carried holders while the reverse routes omitted
them and skipped refresh on receipt.

A worker now attaches only its own live single-process holders to
panel Service and Receiver requests. A panel sending to itself skips
the transfer. The receiving process validates the panel lease and
target before refreshing its matching declarations. No new receiver,
service or private Binder interface is registered. Lookup before any
holder-bearing request remains a gap relative to on-demand discovery.

Installed SHA-256 `dcac4fe4f21d098c358829849a7cf8000d5dcea21e4912bb85bd92089108d2f7`.
The activity fixture read owner 13656 through a manifest receiver in
12706 and through a Service in the restored panel 13190. Both checks
also verified the original worker Application and provider init order.
This reproduces a routing failure independently of Douyin. It does
not identify the wait owner in TTTokenManager or the SIGBUS mapping.

The activity, lateprovider, lateempty and provider device suites passed.
Douyin PID 14388 initialized 52 local providers. At 02:58:57 Framework
accepted two widget receiver deliveries. Search opened from Activity
7f617f8 into 690f133. The UI showed suggestions after taps near ranking
tabs, so no ranking transition is claimed. After dismissing suggestions
and returning, Android recorded an app-request finish at 03:00:43 and
7f617f8 was foreground again at 03:00:51 in the same PID. No am_anr or
am_crash was observed in the event log. Only the device fixture confirmed
reverse provider import. The production run did not exercise that path.

### NC1 and the Framework interface registry

The reference and candidate each have ten direct nativeExc calls. In
VApp.onCreate both pass (1, this, null, null). Both publish the application
before returning early for :dex. XRDroid uses Application.getProcessName()
for the suffix check. The reference reads the command line. The normal
path calls nativePrepareDirs, installs crash diagnostics and starts the
watchdog. The boolean from nativePrepareDirs selects the main-process
hook. Both ELF helpers (libnative 0x14f314 and libvhost 0xae904) compare
the process name with com.vdesk after preparing cap and out. XRDroid
uses its host process identity for this check. XRDroid leaves the
base hook empty and keeps its own XR launcher. No production :dex service
is added. The audit checks the order and the sole protected call group.
Directory and NC1 failures propagate instead of leaving a Java success flag.

Crash and stall reports use the private files/out directory selected before
guest startup. They contain exception details and thread stacks. Only the
newest twenty .txt files per report prefix are retained. A files/watchdog_off
marker disables the watchdog at startup. The main looper is checked each
second, with a 10 second threshold and 60 second minimum report interval.
A stall report is a local diagnostic, not a system ANR verdict.

This command inventory cannot establish Framework coverage. In the
reference libnative, ELF 0x1bd80c searches eleven descriptor and registrar
pairs at 0x24cb88. IActivityManager selects 0x1c5428. That entry passes
twelve 56-byte records starting at 0x24cc38 to 0x1bd3bc and separately
registers getContentProvider. The audit resolves the original RELATIVE
relocations and checks each handler against the Ghidra function index.
The following comparison concerns the Android engine only.

| Reference transaction and handler | XRDroid path or remaining difference |
| --- | --- |
| unregisterReceiver 0x1bdde4 | Android retains normal unregister ownership. Failed startup explicitly forgets both guest context registrations. |
| registerReceiver and registerReceiverWithFeature 0x1becf0 | Guest registration is scoped in XrActivityManager with native receiver support. |
| startService 0x1bf21c and stopService 0x1c0594 | XrStubRoutes still chooses host routes. NC22 handles the stub start arguments. |
| stopServiceToken 0x1c0c14 and unbindService 0x1bdf48 | Local token stop crosses JNI. Unbind uses XrServiceConnection. |
| serviceDoneExecuting 0x1c3510 and publishService 0x1c2f20 | Java observes Framework callbacks and C++ consumes matching service receipts. |
| setServiceForeground 0x1c468c | C++ resolves the owner component and system token together for foreground changes and type queries. |
| finishReceiver 0x1c4124 | API 36 manifest workers consume the published stub at finish and handle intermediate same-worker completions. The native worker claims, copies, resolves and queues in separate calls. Manifest abort crosses private workers. Registered abort stops subsequent manifest delivery in the worker chain. Exact original result handling remains open. |
| publishContentProviders 0x1c3c80 | Both paths use ContentProviderHolder entries. XRDroid forwards them in a private Framework parcel slice. |
| getContentProvider 0x1be290 | The candidate guards private authority misses after ActivityThread lookup. |

XrActivityManager now owns the process observer and publishes the manager,
guest name and worker context in one immutable routing object. The service
observer can exist before any guest. First Application failure withdraws
the guest policy from C++ without removing the observer. An unsuccessful
reuse cannot retire a previously initialized guest. XrExitHistory only
filters exit queries. This split preserves platform integration and does
not implement the reference's full native transaction registry.

### Reusing the ActivityManager observer across pages

In the B3110 r230 ANR dump, lines 327–348 show a single
getProcessMemoryInfo call passing through XrActivityManager.invoke
twice, with two app delegates between those frames. This is a background
thread. The main thread at lines 116–137 was parked in runBlocking.
The dump does not connect that wait to the duplicate observer.

In 1.6, the getContentProvider reply registrar at ELF 0x1c5428 calls
0x1b0ea0. The APK audit checks lookup at 0x1b09fc, the hit branch in
0x1b0bdc, the 0x488 allocation on a miss, the transaction code at +0x60
and the reply callback store at +0x470. Re-registering the same
descriptor and code updates a slot. This evidence covers the reply
registry, not the Java proxy mechanism used in XRDroid.

On fa44379 the device fixture installed a forwarding IAM delegate while
Detail was visible. Subsequent launches replaced that delegate with a
second XRDroid observer. The same host and guest now reuse the active
manager while allowing a worker context to be attached later. A failed
first startup still withdraws routing. A guest that discards the whole
chain instead of forwarding is outside the scope of this check.

B3110 r248 installed SHA-256
`cefaffd4c440c97568f019befcbaf6484e7f46b069b5e088a1e9378874d51f9a`.
The provider and fallback suites retained the exact outer delegate
across page changes (single-iam-observer). They exercised remote rollback
and service creation and destruction through the delegated interface.
The rollback and activity suites also passed, including routing cleanup
after a failed Application and delivery in a restored panel.

In the same build Bilibili HD imported 44 providers in each of four
workers. PID 19715 created the c2.qti.hevc.decoder.low_latency output
pool. Back resumed recommendations at 03:07:24. The test stopped the
host at 03:07:37 before switching apps. Douyin PID 19266 initialized
52 local providers. Search Activities 2e4813f and 7ce96e finished by
app request at 03:08:46 and 03:09:13. After each exit the foreground
Activity was 6a48fa6 again. No am_anr or am_crash appeared in this
interval. These page transitions do not establish the cause of the
earlier blocked coroutine or the native logging fault.

### Foreground service ownership

The ARM64 handler at 0x1c468c checks the svc role and a positive slot.
It reads the incoming Binder and obtains the outgoing Binder via 0x17e684.
The class format loaded at 0x1c4f74 is com.sanbuff.stub.StubServiceSvc%d.
The installed owner loaded at 0x1c4fbc is com.vdesk. See the reference
ELF and the Ghidra export at 0x2c468c.

XRDroid routes only private LocalServiceToken requests. The native
dispatcher pins the current registration's host instance and token under
the service mutex. It constructs the component from that instance after
unlocking. The framework adapter forwards the cloned request with the
notification, ID, flags and type untouched. A missing registration never
sends a local token to Android. Type queries use the same mapping for
consistency. The device check covers explicit dataSync promotion and
demotion. Other types, notification icon translation, competing foreground
owners of one slot and an initial startForegroundService deadline remain
unverified. Android retains its foreground-service restrictions.

### Private image lifetime during NC1 and worker startup

The 1.6 audit follows 0x7d134 to 0x1a6728 and 0x7f4ac. The image
stamp and library lock below are specific to XRDroid. Matching the
ten direct DEX calls does not establish matching initialization internals.

On B3110 at 4bfc4b3 an independent process could take the package's
exclusive lock after the fixture Activity signaled readiness. The
existing JNI pin had no Java callers. A failed first validation also
left process-static state behind. Now a numbered panel pins the selected
image before NC1 archive inspection. Component configuration validates
the same identity before loading a managed image. Worker requests carry
the originating image ID so a later library selection cannot silently
change the worker's image. A read-only cache hit is allowed while pinned.
Publication still needs the exclusive package lock. Pins end on process
exit, which can be later than the last Activity finish.

On r265 the activity and lateprovider suites verified rollback after a
stale ID, shared access and exclusion of writers. In lateprovider the
Service held the lock before the panel even started. This guards the
published runtime image only. It does not lock guest log files or
establish a cause for the historical TTTokenManager wait or SIGBUS.

Installed SHA-256
`f5594fb0cf579bd5f58867df47ed79feb1e6b9b8d774b2baf250e9d963e9e81e`.
Fallback and immersive also passed. From 05:31:35 to 05:35:24 Douyin
41.1.0 kept PID 29151 through comments, refresh, search, ranking tab
changes, Back, a feed swipe and comments on the next video. Both
comment panels reported a network error. No ANR or crash appeared in
the captured logs. The test force-stopped the host before switching
apps. Bilibili HD reached recommendations, opened a video and returned
to recommendations. Four workers started, including ijkservice PID 1410
with a c2.qti.hevc.decoder.low_latency output pool.

### NC1 worker archive ownership after reselection

In the 1.6 ARM64 initializer at 0x1a6728, the four getters at 0x1a3b50,
0x1a3dc0, 0x1a3e18 and 0x1a3e70 share the process record reader at
0x1a3ba8. The original does not establish the semantics of XRDroid's
launcher session file. XRDroid now carries the session from the locked
worker reservation into the early archive lookup. This also applies
when the first validated Intent claims an already running stub. No
record or lease format changed.

When the launcher has moved on, the worker still registers the
reservation's receiver rows. It defers package metadata and image
pinning to the validated component request. When the selection matches,
the worker pins the image before publishing archive metadata. The
panel still uses its numbered Activity root at NC1.

On B3110, lateempty at 106eaf9 completed the provider checks but PID
4974 queried a newer same-package selection. On r266 PID 6712 deferred
that lookup and still passed worker reuse and provider restoration.
The fixture changes the session ID while retaining identical APK bytes.
This tests ownership, without attributing a crash to different bytes.
In the matching-session lateprovider control PID 7495 queried the
archive at NC1. The panel suite kept PID 7222 for Service, Receiver
and child Activity across selection, then verified release after exit.
Installed SHA-256
`d564f564a377da5a58f3fde0c3a1d078eaf0a98d762e97798a601afb2b436e3b`.

### Package metadata between NC1 and Application.attach

The reference receiver path at ELF 0x19048c queries the package
manager before consulting the Application at 0x1904dc. This proves
the lookup order only. In XRDroid, the private APK parser supplies
manifest data before the process has a LoadedApk. It cannot supply
the storage identity of an installed package.

At 7718611, lateprovider PID 9526 saw package UID -1 and directory
`/data/user/0/com.xrdroid.fixture` during onCreate. The actual UID
was 11062 and the directory was under the fixture host's app_xrdroid.
Before attach, the fresh ContextImpl now publishes its private package
snapshot with a copy of the live ApplicationInfo for the package and
all four component arrays. The manifest application process remains
the package default and the component process names stay intact.
The process cache is cleared on publication and on failed bootstrap.
No system UID mapping or permission decision changes.

On B3110 r267 the worker (10396), panel (7750) and restored panel
(7751) agreed on package and runtime paths. The activity suite checked
the reverse launch order. The rollback fixture primed the query cache,
threw during onCreate and verified the package was no longer visible.

### Douyin widget broadcast while the panel is active

At 05:49:11 on B3110 r267, PID 10888 sent two
`com.ss.android.ugc.aweme.search.widget.NOTIFICATION` broadcasts to its
own StubReceiverBase$Panel1. Android marked the first manifest hop
delivered and the second failed. At .384 the double_turbo_quicken_engine thread entered
ActivityThread.handleReceiver through AsyncScheduleCenter and tried to
instantiate MiraDefaultBroadcast with the host APK loader. It threw
ClassNotFoundException before XRDroid logged a guest scheduleReceiver.
This happened about 61 seconds into the process. The selected feed tab
alone does not establish the trigger.

XRDroid now registers a non-exported receiver with the host Application
for the lifetime of the numbered panel. Same-panel unordered sends
without data, type or ClipData use a package-restricted registered-only
Intent. The original guest Intent stays nested. The receiver checks
panel ownership through the existing request path and passes Android's
pending result to native scheduleReceiver. Ordered sends, other processes
and URI or type resolution keep their manifest path. This is a local
adaptation, not a claim that the 1.6 APK uses this exact registration.

On r268, PID 15185 started at 05:55:25. Android recorded two registered
deliveries at 05:56:25.997–998. At 05:56:26.000 the Framework accepted
SearchWidgetWordWithToolsProvider and SearchWidgetWordWithToolsProvider2.
Android assumes delivery for this registered hop. The logs do not prove
the guest callbacks completed. The same PID opened search, returned to
the feed and switched videos until the test stopped it at 05:57:27.
Tapping the featured tab did not visibly change the selected tab.
Comments still reported a network error and AppOps reported a package
ownership mismatch. The historical runBlocking and SIGBUS cases are open.

An earlier r268 cold launch (14915) failed independently at 05:53:54
in SpaceViewRootImplImpl.traverseAndroidHoverStateChangedViews on the
main thread. B3110 pico-ext-framework.jar iterates an ArraySet and
calls View.getExt without a null check. The source of the null entry
is unknown. No system rendering settings were changed.

On the same APK Bilibili HD started four service processes. PID 19618
created the Qualcomm low-latency HEVC output pool at 05:58:06 and Back
returned the panel to recommendations. Activity, panel and rollback
fixtures passed. Installed SHA-256
`cb90816dbf190cac26a3028f12ec047718bc3b3ace46b4474bc18447598c1134`.

### Application failure in a numbered panel

Sanbuff 1.6 publishes a stub and Intent from StubReceiverBase.onReceive.
XRDroid's extra local registration belongs to the host Application.
Rolling back the guest LoadedApk cannot remove that registration.
On 8845e88 the panelrollback fixture found XrStubRoutes$1 still present
in the host LoadedApk after the guest Application threw, even though
the guest package and ActivityManager routing had already rolled back.

The registration now happens while preparing the cold Application
context, before attach. The native failure branch in host/context.cpp
calls discardActivityManagerRouting, which clears the local panel slot
and withdraws the exact receiver through its registering context.
A queued callback checks that the published instance is still its own.
The NC1 filter registrations and the native process lease remain
process-scoped. Child launches reuse the committed Application.

On B3110 r269 the panelrollback test verified that no panel receiver
remained in the host map, the panel flag cleared and a control receiver
still ran exactly once. Panel, activity, retryregistration, rollback and
lateempty also passed. Installed SHA-256
`2472a5c8f53048a0f1e39aa4338c9ed703ea0925200f9d35c122e6bd75e53bcb`.
Douyin PID 23304 opened comments and search and returned to the feed.
At 06:07:28.933 and .934 Framework accepted both search widget receivers
in that PID. The next feed swipe changed videos and the PID remained
alive at 06:07:48. The test then stopped the host. The comments network
error and AppOps package ownership warning persist.
On the same build Bilibili HD started four service workers. PID 26586
created a c2.qti.hevc.decoder.low_latency output pool at 06:08:35.347.
Back returned PID 23620 to recommendations.

### PICO hover failure evidence

On API 36 the device hashes match the inspected framework.jar
(`28f044530608` prefix) and pico-ext-framework.jar (`627544d378f3`).
In r268 PID 14915, TID 15816 ran FeedAsyncPresenter.asyncBind through
CollectClient.bind and View.setOnClickListener at 05:53:54.783.
View.notifyViewAccessibilityStateChangedIfNeeded invokes the hover
extension before checking accessibility settings. SpaceViewImpl passes
its base View to the current root on the calling thread. With custom
hover enabled the root adds it to mAndroidHoverStateChangedViews.
The draw path iterates and clears that ArraySet on the main thread.
Neither method posts to the UI thread or takes a common lock.

At 05:53:54.845 TID 14915 dereferenced a null View during iteration.
The thread warning also occurred in runs without this crash. The logs
do not identify the root instance for both stacks or establish a
concurrent mutation of that particular set. No guest or vendor code
was changed.

### Framework Service manager ownership

The 1.6 registrar at ELF 0x140fe4 references enqueueToast and
cancelAllNotifications. These registrations do not establish how the
reference resolves getNotificationChannel. B3110's separate Service
ContextImpl requires a local adaptation even when Application queries
already succeed. The r269 Bilibili HD download worker PID 26891 reported
that UID 10175 could not post for the private package.

On f890ab5 the connectivity fixture created a channel through the
Application. PanelWorker PID 24102 crashed during onCreate when reading
the same channel. The remote exception came from
NotificationManagerService.checkCallerIsSameApp. Passing the Application
wrapper to the registry also failed in r270 because the fetcher accepts
ContextImpl. The adapter now checks the installed Application base and
the guest LoadedApk before using the installed context for notification
and alarm lookups. Connectivity keeps the guest Application base with
the installed operation package. The service's package and component
identity are unchanged. The fallback updates a service cache after
CREATE and cannot repair lookups already made in onCreate.

These are process-local registry changes. The installed Application's
notification channels and alarm namespace are shared. Android still
checks all permissions. Attribution tags are forwarded where supported
but the tagged case has no device coverage.

The B3110 connectivity test on r271 checked channel reads in the
started panel Service (26689) and bound worker Service (29846) at
creation and again at first delivery. Both reused the Application's
notification and alarm managers. Network queries and callbacks still
matched the installed Application. The test did not schedule an alarm
or post a notification.

Keep the startup AppOps warning separate from the Service crash.
In B3110 framework.jar, AppOpsManager.checkOpNoThrow can use the
AppOpModeQuery cache and its raw check. Settings.canDrawOverlays and
Environment.isExternalStorageLegacy read getOpPackageName, whereas
Environment.isExternalStorageManager reads getPackageName and the
ApplicationInfo UID. This means a server stack ending in
checkOperationRawForDevice cannot identify the originating caller.
No AppOps service, permission result or package ownership check was
modified.

### B3110 r271 device checks, December 24

The installed APK matched the build SHA-256
`9f7f0b63781eff9cbd6bb7550d835ec1bc2430d36ffc98b6e82c06140a4e2ca9`.
The connectivity, panel, ordered and panelrollback device suites passed.

Bilibili HD 2050200 used panel 29905 and player 31284. The QTI HEVC
low-latency decoder allocated output at 06:19:27 and Back returned to
the feed. VideoDownloadServiceV2 in 31565 received two starts and a
bind. No package posting exception appeared through 06:19:46. No
download was requested and posting itself remains unverified.

The panel missed the non-exported StorageProvider at 06:19:09.048,
before the download worker initialized two local providers at
06:19:10.950. It also missed the exported VideoDownloadProvider at
06:19:11.195, after initialization. Both belong to the download process
in the installed manifest. PICO refused the system copy's launch.
Worker initialization alone does not publish holders back to the panel.
The secure settings query at 06:19:09.368 also failed package validation.

Douyin 410101 stayed in panel PID 30769 from launch readiness at
06:21:12 through 06:22:45. Framework accepted both search widget
receiver requests at 06:22:05, which only proves scheduling. Comments
opened with a network error. Search opened, two Back events returned
to the feed and a swipe changed the video. No ANR or fatal crash was
observed in this interval. Startup AppOps warnings remained. This
short run does not resolve the earlier coroutine wait, libalog SIGBUS
or hover race.

### Worker publication after NC1 Application creation (r272)

The 1.6 audit against the APK and sanbuff-cpp exports confirms that
publishContentProviders (0x1c3c80) processes typed entries after the
caller Binder. getContentProvider has a distinct reply callback
(0x1be290). The transport between processes is not established by those
two observations. Registered-only broadcasts are an XRDroid adaptation.

On fb9d527, panel 31398 queried the First provider after the runner had
bound worker 5611. Both providers had initialized but the query reported
31398/-1. No guest component request had returned from the worker.
On r272 the same test reported 32569/7170. The worker initialized at
06:26:39.646 and the panel imported First and Last at 06:26:39.648.

On API 33+ the NC1 Application commit now publishes local single-process
holders to an already registered panel in the same package, profile
and session. The listener is non-exported. Import uses the same archive
metadata and liveness checks as component routes, preserving live owners.
No worker is started on a miss. Delivery is asynchronous and has no
replay for a panel that starts later. Existing component routes remain
necessary for restoration and for older releases.

B3110 installed SHA-256
`3e67eca7bbb6b8f1db890382ef2a4da0d79b2ea536c3937f17e176e2247993cc`.
Connectivity, activity, lateprovider and provider passed. Bilibili HD
panel 8249 still missed StorageProvider at 06:28:28.481 before the
download worker existed. Worker 9887 initialized both local providers
at 06:28:30.383. The panel imported StorageProvider and
VideoDownloadProvider at 06:28:30.478. The web worker subsequently
imported 47 entries. Through 06:28:54 there was no VideoDownloadProvider
miss or system copy launch refusal. This does not prove a download or
a successful retry of the initial storage operation. The player in
9363 allocated QTI HEVC output and Back returned to recommendations.
AppOps and secure settings warnings persist.

### Authority ownership before Application attachment (r274)

The 1.6 ARM64 getContentProvider reply handler tests the status at
0x1be38c. A nonzero status calls the parcel copy helper 0x1ad8d4
at 0x1be3a8 and returns. The success path also copies the reply at
0x1be8f0. With an authority and Binder it calls 0x1df584, then
0x1df32c. This routine compares strings and reuses an existing entry.
On a miss it checks the count against 16 at 0x1df428 before allocating
0x180 bytes. The APK audit checks both paths against the library and
the Ghidra function sizes. The bound applies to that lookup table.
It does not establish a 16-provider limit for the guest manifest or
show how a missing process would start.

On B3110, 52c31cb reserved non-exported provider names only. A query
for the secondary name of an exported worker provider reached another
UID's non-exported Collision provider. Android denied UID 11120 access
to UID 11121. Reserving all declared names at provider installation
fixed the post-start check in r273 but a query from attachBaseContext
still reached UID 11133 from UID 11132.

The C++ Application startup now reserves all archive authorities after
factory creation and before attach. Actual provider installation stays
after attachment and before onCreate. Failed setup discards reservations
with the provider batch. The IAM guard applies only after the Framework
cache misses. Export flags and observer scope are unchanged. Unrelated
authorities still use the system. This is an archive isolation decision,
not evidence that the reference intercepts the same miss. A request
before the remote worker exists can still return no client.

B3110 installed SHA-256
`b72ed933c0c5b3540e74ebec0f09ea9edc10709aa375d891f8902ab93c7613a8`.
Fallback and provider verified the alias during attach and after launch.
Rollback observed a reservation in attach and no owner after failure.
Connectivity panel 12691 resolved First, Last and Last's alias to worker
14788. Lateempty and lateprovider passed. The immersive suite retained
the host Application and created an OpenXR instance in PID 15144.

Bilibili HD r272 reached the system copy of XprefProvider at
06:28:25.924 and received a denial from UID 10149. On r274, panel
15472 missed xpref at 06:38:40.768, 74 ms before local provider
initialization finished. Silhouette logged Unknown authority. There
was no observed external XprefProvider lookup. The storage miss at
06:38:43.229 also preceded download worker 16637. The panel imported
both download holders at 06:38:45.265. No successful retry of either
early operation is established. Player 16392 allocated QTI HEVC output
at 06:38:56.249 and Back returned to recommendations. The AppOps and
secure settings errors remain.

### Constructor ownership and attach-time lookup (B3110 r276)

In r274 the Bilibili HD background coroutine called ContentResolver
from EnvironmentManager.maybeMarkFinishFirstStart before attach returned.
A trial that waited up to 500 ms for Application commit passed a fixture
where attachment did not depend on the reader. In Bilibili HD r275 the
lookup still failed at 06:44:49.182, attach finished at 06:44:49.183 and
local providers finished at 06:44:49.210. Attach took 682 ms compared
with 217 ms on r274. This timing suggests a dependency but does not
prove the guest's exact synchronization. A fixture joining its own
reader reproduced the cycle in PID 20941. The trial was removed.

The same fixture exposed a separate error. With 73b7e3d rebuilt without
the trial, the Application constructor used the current Application to
query the worker alias. The request reached another UID's Collision
provider (11162 to 11163). Reserving names before attach still left
instantiateApplication unprotected.

Native startup now reserves names before prepare_application_loader
calls the factory. The common failure path discards both the reservation
and any pending provider installation even when construction throws.
Reusing a ready Application does not reserve or discard its names.
Local providers still require attachment. No lookup waits for a future
Application commit. An early reader can still receive no client, and
the container does not replay guest calls.

The 1.6 audit checks method names and descriptors for handleBindApplication
and handleCreateService at ELF 0x83fa0 and 0x83fc4. The first result is
stored at 0x83fbc. Resolving a method does not demonstrate that NC1 calls
it or establish any earlier provider creation in the reference.

B3110 installed SHA-256
`ab892d450d4c3c7cadcd10a8704b157afa8478992940fd851caa0d8f56bf093d`.
Constructor, fallback, rollback, panelrollback, provider and immersive
passed. PID 21689 threw in instantiateApplication and released the
authority without reaching attach. Normal startup verified both the
constructor lookup and the joined background lookup. PID 16503 retained
the immersive host and created the OpenXR instance.

Douyin 410101 panel PID 20000 installed 52 local providers and reached
launch readiness at 06:50:48.851. Radio service awareeventprovider was
unavailable. There was no cross-UID provider denial observed. Comments
showed a network error, search opened and two Back events returned to
recommendations. A tap on Featured left recommendations selected.
Framework accepted both widget broadcasts at 06:51:58.847. A subsequent
swipe changed videos with the same PID at 06:52:21. No ANR, fatal crash
or watchdog stall appeared in this window. This does not establish
receiver completion or resolve the earlier runBlocking and SIGBUS cases.

### NC1 package reply ownership after component reentry (r279)

In 1.6 the getPackageInfo and getApplicationInfo registrars load their
transaction names at ELF 0x146fc0 and 0x1470d0. The callbacks selected at
0x146ff4 and 0x147104 both read a string and two integers, check the
package, obtain the stored package object at 0x17fbb0 and use 0x14a844
for a handled reply. That helper writes a status and calls 0x14c538.
The JNI cache resolves Parcel.writeTypedObject at 0x83484. The APK
audit verifies the names, descriptors, callback addresses and calls.
This does not establish which flags the reference honors.

On 00be1d3 a fixture edited a service name and application data directory
in one IPackageManager response. A later lookup saw mutable archive
state. Isolating answers via Parcelable exposed a second difference
on r278. After navigating to Detail, the process returned
/data/user/0/com.xrdroid.fixture while the Application returned its
fixturehost/app_xrdroid directory. A new component envelope could
publish the archive parser's uninstalled PackageInfo over the snapshot
bound to LoadedApk. Reentry now checks the package and source path and
retains the bound snapshot. Failed startup still clears the selection.
Both endpoints use the same package reply helper. Individual component
replies also use Parcelable to detach nested mutable data. Public
PackageManager client caches are outside this isolation check.

### Douyin 410101 comment request diagnostics

The installed base APK and the private image match the examined APK
SHA-256 `436dad7062161ffd6f8637f80c046a29e90045d58fc445bab1fc97f008814b39`.
No ttnet_config.json asset exists in that APK. A failed open alone does
not establish resource loss. In r260, r264, r267, r268 and r276 the
comment request stack includes CommentListPageNetRequest, ChunkDataStream
and an IOException reporting a non-hexadecimal chunk header. At 06:51:01
on r276 the cause was X.17fc.LIZIZ. In classes33.dex the method reads
an InputStream and tests hexadecimal digits before CRLF. EOF and missing
LF have separate errors. This identifies the parsing failure, not the
server status, response contents or where the format changed.

A device fixture exercises loopback TCP with split length headers,
a payload spanning a page and an explicit end of stream. The guest and
worker check bytes independently. The fixture uses no third-party
requests or account data. It does not model the remote service or TTNet.

B3110 r279 installed SHA-256
`039a4af1c4d572d308a00d133f349cb74e1877c6417887e6ebbe4047bfb60f16`.
Fallback and provider verified isolated replies after navigation.
The panel (22995) and Service worker (28106) passed the stream and
network checks. Rollback, activity, lateprovider and immersive passed.

Douyin 410101 on r279 completed Application bootstrap in 410 ms
(previous r260, r264, r267, r271 and r276 observations 399–424 ms).
Panel PID 29233 entered search, returned to recommendations and
switched video after Framework accepted both widget receiver requests.
It remained alive until the test stopped it at 07:06:55. Neither
comment panel loaded. The captured logs did not show the earlier
hexadecimal header exception, a watchdog stall, ANR or fatal crash.
The UI message alone cannot attribute these two failures to the parser.

Bilibili HD panel 29611 completed attach in 220 ms and Application
bootstrap in 601 ms. The xpref and StorageProvider lookups still
preceded installation. Both download holders arrived at 07:07:31.787.
Player 32627 allocated QTI HEVC output and Back returned to the feed.

### NC1 component queries and settings (B3110 r281)

In the 1.6 arm64 libnative.so, nativeExc at 0x7d0c0 takes case 1
at 0x7d134 through 0x1a6728, 0x7f4ac and the guarded 0x13d118
to 0x146e94. This registrar resolves IPackageManager transaction
fields and pairs them with native callbacks. The package and application
readers share the typed reply writer at 0x14a844 with the component
readers. Activity uses 0x147670. Service and provider select different
modes of 0x14a8ac. Both readers handle a leading dot. The handled
single-component getter at 0x1474dc returns zero and the setter at
0x147578 acknowledges the request without storing an override.

Use the sanbuff-cpp tools/export-symbols.sh and tools/decompile-native.sh
outputs with tools/android/audit_native_exc.py --exports pointing at
the recovery tree and --check-dispatch. The audit pairs each of eight
transaction strings with its callback using the APK instructions.
Addresses here are ELF addresses, before the Ghidra image offset.
Matching the ten direct DEX calls alone cannot verify those callbacks.

XRDroid still publishes a Java IPackageManager proxy from C++ during
NC1. The process endpoint follows the selected archive and each guest
context retains its LoadedApk metadata. Both now use one handler for
the current user's package and component queries and single-component
settings. Receiver lookup is an extension beyond the eight confirmed
registrations. Authority matching requires a complete declared alias.
The original 0x148060 calls strstr. The audit does not establish that
partial matches should be accepted.

On B3110 the original XRDroid process endpoint missed Entry$Detail.
After fixing lookup, the new settings probe still reached Android and
failed with Unknown component for Entry$PanelMail. Both probes now
pass on the fallback and provider paths. Rollback, constructor,
activity, ordered, connectivity and immersive also passed. The installed
APK matched local SHA256
`c67371f5a28af2097589c6bcdcfed016e367a21187d2657160763e73e6905339`.
These probes do not establish a cause for Douyin ANRs.

### Native package transaction endpoint (B3110 r285)

NC1 publishes a generated IPackageManager.Stub client for an NDK Binder.
The process endpoint follows the selected archive. A context endpoint
holds its own LoadedApk snapshot and unwraps the process endpoint so
unhandled calls go straight to the captured Android manager. No service
is added to ServiceManager. XrArchivePackages no longer implements
InvocationHandler or constructs a Java dynamic proxy.

The original has two related registration paths. In the ARM64 APK,
0x146e94 pairs 21 IPackageManager callbacks and a separate installer
callback with transaction IDs. The interface registrar 0x1cfca8 visits
two tables at 0x24d070 and 0x24d2a0 with 10 and 5 rows of 56 bytes.
These overlap the first set. The audit checks the ELF relocations,
both counts and the transaction names, including two names for the
same UID callback. 0x1da63c passes 0x1da1cc to AIBinder_Class_define
and calls AIBinder_new. 0x1cb740 converts the endpoint with
AIBinder_toJavaBinder before Stub.asInterface and publication.

* host/package_endpoint.cpp owns the Binder state and strong reference,
  transaction transport, system delegation and cursor restoration.
  AParcel_appendFrom preserves embedded Binder objects. API 29 and 30
  lack this operation and use Binder.onTransact implemented in JNI.
  Both paths enter the same callbacks. Only the NDK path was tested.
* host/package_queries.cpp binds transaction codes from the device Stub.
  The callbacks read the actual Parcel, distinguish 32 and 64 bit flags,
  scope requests by package and user, and write the exception header
  and scalar or typed result. Java still owns Parcelable construction,
  archive selection and metadata lookup helpers.
* The B3110 API 36 framework.jar client uses long flags and four
  one-way methods. The native transport recognizes notifyDataChange,
  notifyDexLoad, notifyPackageUse and registerDexModule by device field.
  The NDK callback lacks a flags parameter. Other ROMs may need a
  different one-way list.

Ten operations overlap the original registration set. Package,
application, activity, service and provider info, authority resolution,
single-component get/set, isInstantApp and resolveService are handled.
Receiver info is the eleventh operation and remains a local extension.
Permissions, signatures, installer, UID mapping, dex notifications,
resolveIntent and intent list queries still go to Android. Registration
alone does not prove the original handlers' results for these calls.

The service probe failed on the previous method-based client with
`archive resolveService missing`. Both 0x149ce8 and 0x1cef00 look up
the explicit service first and select the first entry on a miss with
a nonempty action. The reply includes serviceInfo and resolvePackageName.
XRDroid limits this behavior to an explicit archive package or component.
Unscoped and conflicting requests go to Android. isInstantApp returns
false for the archive. The original 0x148730 also writes zero, with
no package guard visible in that callback.

The tested APK SHA256 is
`67d908e0f350188659c7e720a096ddff988e9bf430f76378af6d8c61f507f3fb`.
The device tests recover the endpoint through AIBinder_getUserData,
check NC1 reentry and verify an embedded Binder round trip and
one-way forwarding to an isolated delegate.

B3110 r285b passed fallback, provider, rollback, service, immersive,
webview, ordered and activity. Both fallback and provider recorded
`package-binder-echo`, `package-oneway`, `package-transactions`,
`archive-resolve-service` and `private-component-default`. The runner
checks native endpoint ownership on this device. An earlier build
using the Java Binder transport passed fallback and provider before
the NDK transport landed, but does not verify Android 10 or 11.

On the same installed APK, Douyin process 20657 attached in 213 ms
and completed Application bootstrap in 415 ms. The feed appeared, then
a login sheet appeared. Testing stopped at that sheet. After opening
the library via am start, two taps on the Bilibili tile produced no
confirmation dialog. Cold starting the library restored the dialog.
There is no evidence yet distinguishing an input routing issue from
a retained activity state issue. Bilibili HD process 20758 completed
bootstrap in 590 ms. Opening a feed video reached details and process
23958 created c2.qti.hevc.decoder.low_latency at 07:45:17. Back
returned to the feed. No ANR or fatal crash was observed in the
captured interval. Douyin multi-feature navigation remains unverified.

Local evidence in recover/nativeexc-direct-audit includes the original
API 36 client instructions in r284-pm.txt, r285-audit.txt, r285b suite
logs, r285-apps.txt, r285-decoder.txt and r285-view snapshots. The
temporary snapshot instrumentation was uninstalled after the run.

### Package queries after NC1 (B3110 r287)

A callback registered at 0x146e94 is not proof of a call through the
package endpoint. NC1 calls 0x7f4ac before 0x1e0a5c. On the first path,
0x13caf8 consults 0x13ccc8 and 0x1de834 before inserting an entry.
The package descriptor at 0x256180 has bytes 01 01 00 at +0x30.
The bit at +0x31 skips that descriptor in the exclusion scan.
On the later path 0x1deb70 constructs endpoints and invokes their
registration slot. The package vtable at 0x24dac8 leads to 0x1ddb48,
0x1bd80c and the interface registrar at 0x1cfca8. The transaction
slot at +0x18 leads through 0x1ddbc4 to 0x1dacb8. It looks up an
interface and code, handles a local reply, forwards a rewritten request
or forwards the original. Registration does not imply both callbacks
run for every query. The XRDroid package endpoint currently uses one
table of 16 operations and supports local replies and delegation.
It does not implement the general request rewrite path.

The original queryIntentServices and queryIntentReceivers callbacks
select mode 0 and 1 at 0x1cf420 and 0x1cfc94. Both call 0x1cf434,
which walks the manifest array in order, checks component and action,
builds ResolveInfo rows and writes a ParceledListSlice. The original
0x18041c limits its action index to 512 components. XRDroid reuses
the existing manifest filter maps. Each selected or context-local
PackageInfo retains its own filter references, with no manifest parsing
or route lock on the Binder thread. C++ owns Parcel parsing, iteration
and list serialization. Java provides the Framework filter check and
typed row construction. Explicit archive scope is required. Unscoped
queries stay with Android. Matching here uses class and action, with
no priority sorting or full MIME, category and data matching.

The original callbacks 0x1cd478, 0x1cd664 and 0x1cd8a8 use getuid().
The endpoint now returns the real process UID for the current archive
and maps that UID back to the archive name or one-element package list.
This view does not alter Linux credentials or system permission checks.
Other users, packages and UIDs are delegated. The getPackageUidAsUser
alias was not tested on this ROM. The original getInstallerPackageName
callback at 0x1cd284 replies with a constant com.android.vending name.
XRDroid keeps Android's installer metadata and session handling.

The previous APK returned zero rows for the two matching fixture services
in r286pre3-fallback.txt. The new probe covers both manager endpoints,
two services, two receivers, duplicate filters, class plus action,
unmatched actions, class alone, mutable replies and the three UID calls.
The private forwarding probe also checks foreign packages, other users
and the system UID. Installed SHA256
`9a51fdb493a26056e023ec59ec3fede81b1559ee94edd0d1b15bdb4c8965e3c1`.

r287 passed fallback, provider, rollback, service, ordered and immersive on
B3110 API 36. The first two recorded both archive-query-lists and
archive-uid. Bilibili HD showed the feed, opened a detail page, created
c2.qti.hevc.decoder.low_latency in PID 29891 at 07:57:37 and returned
to the feed with Back. Five processes reported NC1 package manager
verified=1. No ANR or fatal crash appeared in r287-bili.txt during
the check. The snapshot probe was removed. Douyin was not retested
after the previous login prompt. Evidence is in the local
recover/nativeexc-direct-audit/r287-* logs.

### Scoped intent resolution and warm launches (B3110 r288)

The ARM64 audit checks the calls in 0x1ce554 and 0x17e8ec plus the
NewLocalRef sequence in 0x17fbb0 that reads the shared package reference.
On B3110 the resolveIntent proxy writes Intent, resolved type, 64-bit flags
and user ID. The seventeenth native handler accepts the selected package
and current user. An explicit class or the first matching activity action
selects a name. The handler checks activities, providers and services in
that order. Java retains manifest filters including aliases. Misses and
unscoped requests go to Android. This is action matching only. General
request rewriting and install session handling remain separate gaps.

Previously each child Activity launch parsed the APK on the main thread
even with a ready LoadedApk. New contexts also parsed the archive again.
The bound snapshot now serves both paths when package, UID, source and
data directory agree. Warm launches parcel just the selected ActivityInfo
to isolate nested mutable fields. Cold launches and misses retain the
archive lookup. This is a local optimization inspired by the shared
reference, not evidence of identical launch internals.

Before this change the Douyin main thread in PID 29356 waited 616 ms
and 1044 ms for GC during search and return. Choreographer reported
94 skipped frames after the latter wait. This establishes a stall.
It does not attribute an ANR to package parsing. The old input ANR
referred to another window. The library and guest logged the same
default profile, displayed as p0 by the editor. The login verification
prompt alone cannot identify its cause.

Installed SHA256
`465832267ae2f62fcee992e68402d04639db56da22db700c7fe24656409fe58a`.
The device passed fallback, provider, rollback, activity, service, ordered
and immersive. Three Douyin rounds switched videos, opened and closed
comments, entered search and returned to the feed with two Back events.
PID 9525 stayed alive throughout. No new am_anr or am_crash was recorded.
Startup skipped 150 and 39 frames. During navigation the captured log
showed no further skipped-frame or main-thread WaitForGcToComplete lines.
This short run cannot exclude intermittent failures. No login was tested.
Local evidence includes r288b-steps.txt and r288b-stalls.txt.

### Activity action index (B3110 r289)

ARM64 0x19ed90 compares the action with android.intent.action.MAIN.
Equality skips the append at 0x19edb8. The parser emits a component with
nonempty actions into the vector at offset 0x78 (0x19f4ac). The reader
at 0x181248 uses 0x19c460. Limits at 0x181390 and 0x181500 retain 512
rows and 16 actions per row. Lookup at 0x17e8ec takes the first match.

XRDroid now builds a first-match map during manifest parsing. The C++
handler reads it from the request's snapshot. It no longer calls a Java
filter scan for each resolveIntent. MAIN remains available for explicit
launches. The limits apply only to implicit page lookup. Java strings
remain intact instead of truncating component and action names to fixed
buffers. The device fixture covers duplicate declarations, MAIN, actions
16 and 17, and delegation. The 512-row boundary has static evidence only.

### Package transaction results (B3110 r290)

The r287 two-outcome description above is historical. The package
endpoint now implements the three outcomes observed at 0x1dacb8.
Forward (0) restores the request position and calls the original Binder.
Reply (1) completes locally. Rewrite (2) sends a separate Parcel once
with the same transaction code and flags. The endpoint owns recycling,
including when the delegate throws. The callback table now accepts
one-way reports. Reply-only handlers require an output Parcel.

The first rewrite consumer is notifyDexLoad. The original callback
0x1cd9e0 compares the loading package at 0x1cdac8 and returns 2 at
0x1cdc0c. XRDroid reports the real process owner's operation package
from the same snapshot as the selected archive. Parcel.appendFrom
preserves the header and the full trailing payload. On API 36 that
payload includes a map of dex paths to loader contexts and an ISA.
The device test uses an isolated Binder delegate for all three calls.

The new result contract covers the package endpoint only. It does not
install a process-wide Binder interceptor. IPackageInstaller is a separate
interface. Its legacy 0x14a21c callback checks for end of input after
SessionParams, one installer string and a user ID. The PICO API 36 proxy
writes two strings before the ID, so the extra field prevents an exact
match. This is a static comparison. No real installation session was
created. Android continues to supply the actual installation source
instead of Sanbuff's constant com.android.vending.

Device SHA256
`9816cba4642259a9ea5da1ce05181ac04aa9b799c19bfb5a558df6251b8d2d52`.
Fallback and provider recorded package-rewrite and archive-action-order.
Activity, service, ordered, rollback and immersive passed. OpenXR submitted
three frames. Bilibili HD opened a feed video and returned in PID 21374.
The svcstub1 process (23203) created c2.qti.hevc.decoder.low_latency.
Douyin (22815) completed two rounds of swipe, comments, search and Back
to the feed. Startup skipped 148 and 31 frames. No new am_anr or am_crash
was observed between 08:30:13 and 08:32:09. Login was not tested.
Local evidence includes r290-*.txt and r290dy-*.txt in nativeexc-direct-audit.
