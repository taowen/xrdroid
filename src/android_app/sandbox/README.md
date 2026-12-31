# XRdroid Android 沙盒移植记录

正式交付只有一个 APK，包名为 `com.xrdroid.venture`。Venture 的原进程负责 Meta 登录、游戏库和下载，`:stub1` 执行所选游戏。两者共享 Android UID、权限及应用数据。进程分离和 seccomp 不能保护同一 UID 的账号数据免受恶意 Guest 访问，只应加载可信来源的 APK。

## 构建和复现

在仓库根目录执行。先将 ANDROID_SERIAL 设为目标设备序列号，ANDROID_HOME 设为 Android SDK 路径。

```powershell
cmake --build build/windows-android-arm64 --target venture_apk
adb -s $env:ANDROID_SERIAL install -r build/windows-android-arm64/apk/venture-0.3.4.1-android-arm64.apk
adb -s $env:ANDROID_SERIAL shell am start -W -n com.xrdroid.venture/.VentureActivity
```

在 Venture 内使用原有的 Meta 登录和游戏库。Android 版下载或本地导入主包完成后，Core 等待库扫描完成，再由 headset_worker 调用 GameStore 准备游戏。Play 复用相同路径，按需补齐旧版游戏。游戏不交给 Android PackageInstaller，也不需要另外安装沙盒。保留的系统安装代码仍用于 Venture 自身更新等用途。

- 位置为应用内部的 `files/virtual/<package>/<build>/`。目录键取版本号和 APK 的 SHA-256。已知大小和版本须与游戏库一致。首次导入在临时目录核对摘要再发布，复用时重新读取缓存 APK 校验。本地导入优先使用游戏库记录的摘要，缺失时计算源文件摘要。摘要不证明商店授权，也不覆盖已解压的库。旧版本仍保留，会占用额外空间。运行时一次只选择一个游戏，切换游戏时会自动结束上一个 `:stub1` 游戏进程并清理会话。
- 商店下载完成时检查任务所用账号，Play 时检查所选账号。两者均要求本地游戏库中有对应的拥有记录。这项检查无法代替 Meta 在线授权，未向游戏提供账号凭据。
- arm64 单 APK，支持 NativeActivity 与 DEX 入口。OBB 保留在 Venture 游戏库，其余普通附加文件仍按原名称复制。DEX Activity 仍使用 Venture 默认外部目录，尚不支持拆分安装包、限时试玩和运行时按需下载。
- Meta 登录与游戏内 Platform SDK 均由宿主进程通过 `PlatformService`（`android:exported="false"`）和 `CredentialBroker` 转发，不再校验游戏 APK 签名；`:stub1` 调用方经 `SandboxSession` 启动记录与存活 Binder 验证。

## 最新状态（2026-12-31 原生 AIBinder 代理、模块化重构与双游戏验收）

- **切换游戏自动退出旧进程**：在 `GameStore.install` 启动新游戏前，若目标构建或账号会话与当前不同，`stopRunningGuest` 会结束并移除仅属于 `com.xrdroid.sandbox.*` 的旧任务，终止旧 `:stub1` 进程（最多等待 2 秒确认退出），并调用 `SandboxSession.reset()` 清理旧会话，避免报错「请先退出正在运行的游戏。」；不触碰 `.VentureActivity` 与 `.PicoSignInActivity`。
- **Gorilla Tag（`4979055762136823`, Unity 6）兼容性**：补充 `IPackageManager.getProviderInfo` 代理、R8 混淆下 `GuestProviders.initializeAndroidX` 直接实例化 `InitializationProvider` 回退、API 33+ 上对携带 `expansions` 的游戏在 `GuestActivityContext` 中将已废弃不可授予的 `READ_EXTERNAL_STORAGE` 检查返回已授予（避免 Unity 6 `GameActivity` 启动 9ms 后弹出系统权限框导致 `onPauseNative()` ANR），以及按游戏隔离 `hostObb` → `layout.obb`（`dirs=5 prefixes=11`，跳过 `/venture` 与 `/plan.json`，仅暴露当前游戏的宿主包名 OBB 别名 `main.<ver>.com.xrdroid.venture.obb` 与 `/Android/obb/<guestPkg>` 前缀映射）。

- **原生 `AIBinder` 代理层（对齐 sanbuff-cpp）**：移除 `GuestActivity` 与 `GuestPackageCompat` 的 Java `java.lang.reflect.Proxy` 实现，改由 `libbinder_ndk.so` 在原生 parcel 层拦截（`binder_proxy_core.c`、`binder_proxy_atm.c`、`binder_proxy_pm.c`、`binder_proxy_appops.c` 与 `GuestBinderProxy.java`）。启动时通过 `0x58524431` 魔法值自检 `AParcel` ↔ `Parcel.mNativePtr` 桥接，正确处理 `FLAG_ONEWAY` 空 reply 事务，保持 `ActivityTaskManager.getService()`、`ActivityThread.sPackageManager` 与 `AppOpsManager.mService` 为真实的 `*$Stub$Proxy` 实例（并同步更新 `ServiceManager.sCache`）。`IPackageManager` 代理现覆盖 `getPackageInfo` / `getPackageInfoVersioned`、`getApplicationInfo`（合并宿主 `metaData`）、`getActivityInfo`（查询来宾并合并宿主元数据且保留 `pvr.app.type` 与 `android.app.lib_name`）、`getProviderInfo`（按来宾或宿主包名返回来宾 ProviderInfo，宿主自有 Provider 透传系统）、`getInstallerPackageName`（返回 `com.oculus.ocms`）、`getPackageUid`（返回当前 UID）与 `checkPermission`（将来宾包名改写为宿主包名）。`GuestProviders.initializeAndroidX` 在 R8 混淆/内联 `androidx.startup.AppInitializer` 时自动回退为直接实例化 `InitializationProvider`。新增 `IAppOpsService` 代理覆盖 `checkOperation`、`checkOperationRaw`、`noteOperation`、`checkPackage`、`startOperation` 与 `finishOperation`（改写来宾包名及不匹配 UID，保留 Android 11–16 尾部字段）。纯 `NativeActivity` 入口（`StubActivity.onCreate()`）同样安装 `GuestPackageCompat`。
- **多目录 `seccomp-bpf` 存储隔离（Android 16 路径系统调用全覆盖）**：将 `save_map` 扩展为最多 16 槽位的多目录与前缀重定向表（覆盖内部 `files`/`cache`、外部 `files`/`cache`、`/sdcard/` 别名及硬编码 `/data/data/<guestPkg>`、`/data/user/0/<guestPkg>`、`/storage/emulated/0/Android/data/<guestPkg>/{files,cache}` 前缀），纯 `seccomp-bpf` 现拦截全部 17 个 ARM64 路径系统调用（`openat`、`mkdirat`、`unlinkat`、`faccessat`、`faccessat2`、`renameat`、`renameat2`、`statx`、`readlinkat`、`symlinkat`、`linkat`、`truncate`、`statfs`、`fchmodat`、`fchmodat2`、`utimensat`、`inotify_add_watch`）；`GuestActivityContext` 同步将 Activity 的存储与 `SharedPreferences` 委托给按包名隔离的 `XrStubContext`，防止 Beat Saber 与 4XVR 在宿主根目录混写数据。并修复 `GuestPlatformInit.storageContext` 跨 `ClassLoader` 使用 `instanceof GuestApplication` 导致的路径双重嵌套问题。
- **模块化拆分**：
  - `binder_proxy.c` → `binder_proxy_internal.h`、`binder_proxy_core.c`、`binder_proxy_atm.c`、`binder_proxy_pm.c`。
  - `seccomp.c` → `seccomp_internal.h`、`seccomp_trap.c`、`seccomp.c`（保留 `save_dir.c` 单编译单元兼容宏 `XRDROID_SECCOMP_SINGLE_TU`）。
  - `GuestFactory.java` → `GuestFactory.java`、`GuestActivityContext.java`、`GuestLifecycle.java`、`GuestProviders.java`。
- **同应用 Platform 转发（无 APK 验签）**：`PlatformService` 改为 `android:exported="false"`，按 `SandboxSession.beginStore()` / `beginLocal()` 启动记录与存活 Binder 将请求转发给 Meta。
- **存储权限与输入调试增强**：`AndroidManifest.xml` 预声明媒体/存储/Wi-Fi 权限供 `:stub1` 内来宾媒体应用使用；`debug_input.h` 拆分为独立的 action 与 pose 槽位，支持虚拟手柄姿态持续期间发送扳机/按键；`xr_input.py` 改为选取 `questlayer.log` 中最后一个匹配会话并新增 `--nowait`，持续时间上限提升至 `10000` ms。
- **真机验收（PICO Space Pro，API 36）**：
  - **4XVR（`5936567899722707`, `v2.2.10`）**：`appops` 重置为 `default` 后冷启动，`AIBinder` 自检及双 `$Stub$Proxy` 安装通过；点击「授予权限」经原生 `IActivityTaskManager` 代理改写 `package:` URI 弹出 PICO `"允许“Venture”管理所有文件吗？"` 对话框，授权后列出本地视频并流畅播放，稳定 **90/90 FPS**。
  - **Beat Saber（`2448060205267927`, `v1.47.0_38915`）**：原生 `IPackageManager` 代理成功合并来宾版本号与 `metaData`（`[MainSystemInit] Initialization was completed on version: 1.47.0_38915`），Meta Platform 认证/权益/IAP/OBB 加载正常，`xr_input.py on/list` 正常，稳定 **90/90 FPS**。
  - **回归**：`tests/android_apk_test.py` 64/64 PASS，`venture_packaged_test` 6/6 PASS。

## 对照 sanbuff-cpp

| 来源 | 当前实现及差异 |
|---|---|
| com/vdesk/AddAppActivity.java、ManifestFinder.java | GuestArchive、ManifestFinder 适配单 APK 导入、库提取、启动 Activity 及别名解析。未实现拆分包管理。 |
| com/sanbuff/virtual/EngineSoLoader.java | 复用 ELF 判断思路，增加架构检查。XR 适配库来自本项目。 |
| com/sanbuff/stub/StubActivity.java | 复用 Intent 和退出生命周期逻辑。DEX 分支通过 Guest 声明的 AppComponentFactory 实例化 Application 和 Activity。通用 Provider 和隐式广播路由尚未实现。 |
| native/restored/libnative/src/0033502c、00335138、00333c80 | 对照 Ghidra 还原 TSYNC 安装、调用号分支、指令地址匹配和 TRAP 分发。将代码区间缩为每条调用的一个返回地址。并非直接编译整个还原库。 |
| xrdroid 923a288e 的 XrGuestLayout 和 XrStubContext、Sanbuff vdesk_bootstrap.c | NativeActivity 的 Activity 基础 Context 使用 virtual/default/包名。移植了文件流、相对数据库路径、缓存、外部目录和偏好设置前缀。保留现有缓存路径。保留绝对数据库路径。DEX 的适用范围见下文。 |
| Sanbuff vdesk_seccomp.c 的 FUN_002a7c54、002a8008_FUN_002a8008.c | 原实现有独立的系统调用分发器，openat 会调用后续路径处理函数。当前只移植部分文件调用，未移植完整路径分发器。 |
| com/sanbuff/virtual/CompatPatch.java 与 xrdroid 923a288e 的 XrProcessProviders | 复用进程筛选和 initOrder 排序，使用公开的组件工厂和 attachInfo 初始化本地私有 Provider。未注册系统 authority，未发布跨进程 Binder。 |
| com/sanbuff/stub/StubReceiverBase.java、xrdroid 923a288e 的 XrStubRoutes 与 XrStubContext | 将指定接收器的广播转发至单一私有组件。使用 AppComponentFactory 实例化，不使用原生全局 Intent 或多进程接收器池。 |
| com/sanbuff/stub/StubService.java、StubServiceSvc1.java、xrdroid 923a288e 的 XrStubRoutes、XrStubServiceHost | 复用按服务分配清单组件和显式转发的设计。由 Android 组件工厂构建真实游戏 Service，未使用原生 nativeExc(22) 或额外工作进程。 |

## NativeActivity 和 DEX 存档目录

Sanbuff 的 vdesk_guest_env.c 保存虚拟根路径，vdesk_rebind.c 在根路径下建立包名目录和 files 等子目录。沿 FUN_002a7c54 → FUN_002a8008 → FUN_002f4e1c → FUN_002f47c0 → FUN_002f3ea8 核对的 openat 分支匹配 /data/app/ 下的 base.apk。未据此推断 Sanbuff 的全部存档写入都经过此分支。

Venture 在该分发器基础上新增目录句柄映射。NativeActivity 和 DEX 在挂载文件视图时登记宿主 files 与本游戏 files 的设备号和 inode，要求两者为当前 UID 所有的不同目录。seccomp-BPF 将只读 openat（包括 O_DIRECTORY 和 O_PATH）与 newfstatat 分发到 SIGSYS。打开宿主 files 目录时返回游戏目录句柄，后续相对该句柄的创建、写入、改名和删除由内核正常执行。无 OBB 的 NativeActivity 保持原 APK 视图。DEX 不论有无 OBB 都映射游戏 APK。已有目录句柄与直接拼接的绝对子路径不受该目录映射影响。通过宿主目录列出的文件与直接访问宿主绝对子路径的结果可能不一致。

### PICO Space Pro 原生测试

2026-12-31 14:31，Android shell 临时目录，测试源码 tests/android/sandbox_assets/save_dir.c 直接包含生产 seccomp.c。用 NDK clang --target=aarch64-linux-android30 -Wall -Wextra -Werror 编译并链接 -llog。运行时为两组分别创建空目录，第一组依次执行 save_dir create、save_dir restore，第二组执行 save_dir create obb、save_dir restore obb。测试仅使用合成数据和应用文件过滤层，未测试 Android 应用 UID 下的 JNI 注册或游戏实际存档。

| 场景 | 创建 PID | 恢复 PID | 结果 |
| --- | --- | --- | --- |
| 无 OBB | 23246 | 23247 | 读取 save，原目录无文件，恢复后删除成功，宿主 APK 未映射 |
| 单个 OBB | 23248 | 23249 | 同上，另验证 APK 与 OBB 映射，原占位保持空文件 |

原始输出见 build/save_dir_modes.log。每个进程目录 TRAP 为 2 次，含 1 次安装自检。测试结束已清理设备临时目录。


XrStubContext 属于 Java 层目录适配。NativeActivity 从 Activity 取得 internalDataPath 后可以直接使用该目录，原生代码自行拼接的绝对存档路径不会因此改写。过滤器不直接处理文件写入、创建、重命名或删除。独立目录用于区分游戏存档，同一 UID 仍共享权限。

新版原生测试包比较 internalDataPath 与 getFileStreamPath，确认位置一致后读写测试文件。venture_sandbox_test.py 在中间运行 DEX 游戏两次，要求切回原生游戏时进程号变化且存档计数仅增加一次。需要将新版测试包导入 Venture 游戏库后再运行，历史 300 帧日志未覆盖这项断言。

Ghidra 中 0x0034e8d8 的 17 项表前两项为 56 和 79。0x0034e9e8 的六项表属于身份查询，未采用。两个分支都先安装基础限制。DEX 分支在游戏 Provider 初始化前安装文件过滤器，内核通过 SIGSYS 分发只读 openat 和 newfstatat。按设备号和 inode 识别宿主 APK，返回所选游戏 APK 的文件或元数据。文件视图影响整个 stub 进程，包括框架自身重新打开宿主 APK 的操作。它没有覆盖写入、其他路径或原表其余 15 项。没有修改系统权限、模拟身份或替代平台授权。

验证时分别检查 XRdroid 的 TSYNC 日志、APK inode 与普通文件及错误码自检、Unity 的产品名和 XR 会话。旧 NativeActivity 样例只覆盖基础过滤层和 XR 回归，不能用它证明 DEX 文件映射或真实游戏通过。

## 启动过程和限制

GameStore 为每个 OBB 在应用目录保留零字节占位文件，私有 expansions 索引仅记录游戏库源路径。旧副本在大小及 SHA-256 与原件一致时才替换。源码与 Ghidra 中的 00333c80、00335138、0033502c 用于核对过滤器安装和分发。OBB 映射为本项目扩展。每进程最多登记 16 个 OBB，seccomp-BPF 只处理只读 openat 和 newfstatat。内核先完成路径解析，分发器核对占位文件的设备号及 inode，重新打开原件后再次核对 inode。自检计数不代表应用本身使用了该路径。其他进程和未覆盖的系统调用仍可能看到零字节占位文件。

Unity Addressables 通过 jar:file 直接读取 APK。当扩展 ZIP 中有 assets/aa/settings.json 时，AssetLayout 在内存中合并资源目录，按需读取 APK 与各个 OBB 的原文件区间。OBB 按文件名升序加入，后加入的同名 assets/ 条目优先，因此 patch 覆盖 main，main 覆盖 APK。AssetZip 使用 Android 的只读代理文件描述符提供 32 个独立读取位置。原始安装包和游戏库内容不改写，代理不用于加载 DEX。暂不支持 ZIP64、超过 32 MiB 的资源目录或系统不支持代理文件的设备。

在仓库根目录用 JDK 21 运行以下测试。它用合成文件检查主包与补丁覆盖顺序、跨边界读取、8,000 次并发随机读取、无效输入及源文件完整性。该测试只覆盖 Java 资源布局，真机日志对应单个 OBB 版本。

```powershell
New-Item -ItemType Directory -Force build/asset-layout-test | Out-Null
javac -d build/asset-layout-test src/android_app/sandbox/java/AssetLayout.java tests/android/sandbox_assets/AssetLayoutTest.java
java -cp build/asset-layout-test com.xrdroid.sandbox.AssetLayoutTest
```

GameStore 从 Venture 游戏库准备 APK，GuestArchive 发布只读文件、组件名称和原生库。UnityOpenXR 会通过 dladdr 拼接相邻库路径，因此启动时更新指向 Android nativeLibraryDir 的 XR 适配库链接。原生入口和 PlatformInit 共用类加载器，避免重复载入平台库。

GuestFactory 在 DEX 模式下使用应用声明的组件工厂。attachBaseContext 时尚未挂载游戏资源。GuestPlatformInit 初始化 XR 后，Startup 挂载资源并解析清单，再安装 seccomp 只读 APK 和 OBB 映射。随后初始化本地游戏 Provider，再由 Android 调用 Application.onCreate。AndroidX Startup 的内部方法 discoverAndInitialize(Bundle) 在不同版本可能不兼容。旧日志使用在 onActivityPreCreated 安装映射的实现，不能证明提前安装通过真机测试。

### DEX 存储范围

- GuestPlatformInit 复用 PlatformInit.WithOpenXr，仅将 nativeAttach 的文件、缓存和外部文件路径按包名区分。src/android_game/platform/loader.cpp 使用这些路径保存语言设置和 cloud/data。XR、Binder 仍接收原应用上下文。OBB 位置与 GameStore 保持一致。没有自动迁移旧共享存档，因为无法确认各文件属于哪个游戏。
- 清单使用默认 Application 和系统工厂或 AndroidX CoreComponentFactory 时，使用 GuestApplication 在 attachBaseContext 中挂载 XrStubContext。Application 的文件、偏好设置和相对数据库路径按游戏区分。Beat Saber 旧启动日志显示符合该条件。4XVR 使用 V4Application，自定义 Application 及其他工厂保持原行为。
- DEX Activity 自身的 Context 与 Application 可能返回不同路径。独立目录不包含 DEX Activity 的直接文件操作、自定义 Application 的常规目录、原生代码拼接的绝对路径。该分支只映射 files 目录句柄，不替换自定义 Application。尚未验证真实 Unity 游戏采用哪条路径持久化存档。

GuestArchive 排除固定名称的 Frida Gadget 库、配置及关联脚本，不改写原始 APK。依赖这些库的 Cubism MR-Fix 在初始化阶段报告缺失依赖，不能用它判断原版的兼容性。

### 游戏内显式广播

GuestApplication 的 sendBroadcast 和 sendOrderedBroadcast 常用重载将显式广播转发至清单内未导出的 GuestReceiver，进程为 :stub1。仅处理当前包内已启用、未导出、无单独权限要求且和游戏应用进程一致的接收器。原 Intent 保持不变。带 URI 授权、selector 或不符合条件的 Intent 交给 Android 原有路径。GuestFactory 在投递前重新检查包名、进程号、启动时间与清单声明，恢复目标组件和参数，再由游戏组件工厂创建接收器。

此路径只覆盖通过 GuestApplication 发出的请求。自定义 Application、Activity 直接发送、隐式广播、跨进程接收器、含 options 的重载尚未接入。不会为游戏注册可供其他应用调用的接收器。

2026-12-31，PICO Space Pro API 36。用 JDK 21 javac --release 11 和 Android 36 android.jar 编译 GuestReceiver.java 及 tests/android/sandbox_assets/ReceiverRoutesTest.java，D8 --min-api 30 后在临时目录通过 app_process 运行。build/receiver-test.log 记录 Parcel 往返、原始参数与目标恢复、其他进程及其他游戏请求拒收测试通过。此测试使用合成清单，不经过系统广播队列。aapt 已确认成品私有组件与进程。default-probe.apk 还要求实际有序投递、goAsync、PendingResult.finish 和结果码 7 回传，该项已在下方 14:58 回归中通过。

### 游戏内 Service

默认 GuestApplication 对 startService、stopService、bindService 的 int 标志重载和 unbindService 进行适配。仅映射已启用、未导出、同进程、没有独立权限和前台类型的普通显式服务。排除隔离进程及外部服务。不携带 URI 授权转发。当前上限为每个游戏进程四个不同服务类，停止后不重新分配名称，避免延迟的生命周期回调发给另一服务。进程结束后丢弃映射。清单组件均为 :stub1 内未导出的 Android Service，无需安装附加程序。

Android 创建 Service 时可能不传启动 Intent。GuestFactory 从当前 GuestApplication 查询已登记的映射，校验类型和类加载器，再通过游戏的 AppComponentFactory 实例化。未登记的重启请求由空服务停止。原始 action、data、extras 保留，服务收到的 Intent 组件指向 Venture 私有组件。startService 返回值和 ServiceConnection 回调使用游戏请求的名称。系统管理实际的 Binder 和生命周期。尚未覆盖自定义 Application、Activity 直接发起的调用、前台服务、跨进程服务和长期后台恢复。

2026-12-31，PICO Space Pro API 36。tests/android/sandbox_assets/ServiceRoutesTest.java 与 GuestService.java 经 javac、D8 后在 Android app_process 运行。build/service-test.log 记录 PID 25855 验证稳定分配、容量、筛选条件、Android 工厂创建、四种连接回调和解绑对象一致性，PID 25867 验证新进程登记表为空。测试使用合成 PackageInfo，连接回调由测试直接触发，未经过系统服务管理器。default-probe.apk 另含启动、绑定、停止、解绑和销毁断言，该项已在下方 14:58 回归中通过。

## 真机回归

### 2026-12-31 15:06 输入诊断构建

本地 APK SHA-256 为 3BBCC9AAE03107E36179B00DAD577AE547C71AB030CBA5C6B9D025D44B12D81D，已验证签名、ZIP 完整性及两处 ARM64 Quest Layer。未覆盖头显中 14:58 测试的版本，后者另存于 build/regression-1458/venture-tested.apk。

OpenXR 层按错误码与空间类别记录首次 xrLocateSpace 参数状态，包括空句柄、时间正负、输出结构和扩展链有无。未记录具体时间、句柄值或姿态。单次与批量查询均在模拟前检查位置和方向的四个有效、追踪标志。仅在关闭模拟时记录左右手动作空间首次满足条件的事件，手侧来自 subactionPath，无法据此区分物理手柄和手势。最后一个实例销毁时清除映射和统计。

tests/android/sandbox_assets/space_records.cpp 与 src/quest_layer/records.cpp 使用 Android NDK arm64 API 30、C++20 和 VENTURE_DEBUG_INPUT 编译。在 PICO 的独立进程 PID 4269 中使用合成 OpenXR 返回值测试。build/space-records.log 记录了五次验证失败按类别汇总，部分追踪和调试模式不计入有效追踪，单次和批量查询以及清理检查通过。该测试没有使用真实设备姿态，日志中的 time=zero 来自合成用例。Beat Saber 旧日志无法确定实际的参数错误。

### 2026-12-31 14:58 成品回归

PICO Space Pro，Android API 36，Venture 单 APK 的 SHA-256 为 EDF57862776F0066C3698C45165F759B6FCC2FA1252AEA3A40C80A7BB973E3E5。日志在 build/regression-1458。测试通过 Venture 的本地导入及 Play 入口，使用启动参数自动选中游戏。未安装独立的游戏 APK。模拟输入关闭。测试记录中的平台错误不计入功能通过项。

| 记录 | 观察结果 |
|---|---|
| build/fixture-import.log | 新测试包 default-probe、probe 3005 和 testgame 2 导入完成。 |
| build/regression-1456/default.log | 初次系统投递广播，ActivityThread.handleReceiver 将基础上下文转为 ContextImpl 时崩溃。修正 GuestApplication.getBaseContext 以返回框架原始上下文，存储调用仍经 XrStubContext。 |
| native.log、native-restart.log | PID 29992、31402，存档计数从 1 到 2。两次各 300/300 有效追踪，360 帧提交无 xrEndFrame 错误。离线 SDK 返回 -7，平台日志为 -20005。 |
| default.log、default-restart.log | PID 30508、31188，文件和偏好设置一致，计数从 1 到 2。两次有序广播结果、Service 启动、绑定、停止、解绑与销毁均通过。 |
| dex.log、restart.log | PID 30838、31017，自定义组件工厂先创建 Early 再创建 Late，两者均能从 APK 读资源。自定义 Activity 的存档仍使用共享 files 路径。 |
| 4xvr.log、4xvr-xr.log | PID 31616，进入 Main4XActivity。双眼投影被接受，方向和位置有效。应用传入空手部追踪句柄。平台调用方没有匹配的游戏签名，返回 -20005。未验证视频播放。 |
| beat.log、beat-xr.log | PID 31937，Unity 读到 501 项 OBB，目录 75156 字节，代理耗尽 0 次。双眼独立投影、位置及方向追踪均出现。随后 PICO 提示手势追踪权限。 |
| beat-exit.log | PID 31937，15:09:54 经 pico-cli 在 com.picoxr.systemui 点击 Venture 手势权限“允许”，弹窗关闭，Unity 恢复。Venture 平台初始化记录 app_id_matches=false、-20005，Unity 请求退出，15:09:56 系统记录 EXIT_SELF、状态 0。仅提交 3 帧，等待权限期间的帧率无参考价值，未验证手势输入或游戏主菜单。 |

### 单 APK 的 Platform 协议

独立安装的游戏使用 CALL，服务检查 Android 调用方 UID、GameKey.signs 和独立安装记录。沙盒使用 ATTACH_SANDBOX 和 SANDBOX_CALL，要求同 UID、指定的 stub 进程、匹配的构建和存活的 Binder。两个入口不相互回退。

启动器每次检查所选账号权益。首次从 Meta 核对商店构建时，按 App ID 和 binary ID 取得下载信息，核对包名与版本，分段读取 APK 计算 SHA-256，不读取 OBB。Keystore 签名的摘要缓存只关联应用、构建、包名和版本，不缓存账号权益。私有 APK 每次均需匹配摘要并通过 apksig 验签。

启动器使用 GameKey 签署本次启动记录，包含游戏身份、账号、构建摘要、登录会话和启动 UUID。服务在调用前后校验进程与记录。来宾请求不能指定账号或更改商店 App ID。本地导入没有商店启动记录。认证和权益由 CredentialBroker 经 provider.cpp 请求，服务不得记录请求正文、账号或令牌。单 APK 内进程共享 Android UID，这套协议不提供抵御恶意同 UID 代码的系统级隔离。

### Meta 账号权益与运行时身份

#### 旧协议下 Beat Saber 的 -20005 出处

2026-12-31 16:09 在 PICO B3110 上覆盖安装 B03F4FB253DCF84CAFE5019972FD1472B9A15EA00A95A3A45C95DA7B2A0760E3。通过 --smoke-play 和 --smoke-select 2448060205267927 调用启动器 play(g)，未手动点击 UI。build/platform-trace/ownership.log 显示启动器游戏库查询 HTTP 200、传输错误 0、权益结果 0。随后 PID 26781 登记成功。PlatformService 返回本地 signer 阶段拒绝，加载器记录 application_exchange=not_started，Unity 退出。未得到该次游戏初始化的 Meta 应用认证结果。

Venture 自研加载器可以通过 CredentialBroker 和 provider.cpp 使用 Meta HTTPS 服务。Horizon 服务缺失本身不能解释本地拒绝。加载器仅对已知的本地失败阶段记录名称，不输出 Binder 响应正文或账号标识。此次修改未改变凭据发放条件。

在 PICO B3110 上，ADB 读取的已安装 Venture base.apk 与本地成品的 SHA-256 均为 A1A4305EC44C0542257C5F765D01B947C717004850F5BDC4C047FDA07C559590。设备包列表中可见 com.xrdroid.venture，未见 com.oculus.horizon 和独立安装的 com.beatgames.beatsaber。这个检查只确认部署情况。下述 Beat Saber 运行日志来自较早的 D8FE553B 版本。

1. build/owner-beat/ownership.log 中，启动器查询游戏库权益返回 0，进程 24242 已登记。随后 PlatformService 拒绝调用，Unity 请求退出。
2. src/android_game/CMakeLists.txt 把 platform/loader.cpp 编译为 libovrplatformloader.so。成品的 lib/arm64-v8a 与 assets/game/lib/arm64-v8a 下这两个同名文件均为 2036400 字节，均含 Venture 的身份拒绝诊断文本。GuestArchive.linkAdapters 和 PlatformInit 加载的是这个实现。
3. PlatformService 在会话匹配后仍调用 handle，按系统 UID 查已安装包，再检查 GameKey 和已安装游戏注册表。NativePlatform::start 收到身份失败后使用原错误应答后续请求。日志中的 -20005 是本地错误，无法据此判断 Meta 对游戏内 SDK 校验的答复。
4. [Meta Android SDK 初始化](https://developers.meta.com/vr/documentation/android-apps/ps-setup/) 与 [权益校验说明](https://developers.meta.com/vr/documentation/native/ps-entitlement-check/) 要求应用具备对应的 App ID 和包名映射。服务器权益查询不能单独证明第三方宿主有权代表该应用初始化 SDK。[Unity StandalonePlatform](https://developers.meta.com/horizon/reference/platform-unity/v78/class_oculus_platform_standalone_platform/) 面向开发测试。当前未找到支持此发行版游戏在 Venture 包名下使用其应用身份的正式集成。仍需平台或发行方提供支持该部署方式的认证接口。

启动器在发起联网查询前为选中的账号取得进程内随机标识。该标识只用于限制启动器会话复用，不写入构建目录、Binder 请求或日志。登录退出后撤销对应标识，旧的待登记请求和已登记 Binder 均不能继续使用该标识。相同构建、相同账号且已登记的存活进程可以恢复，其他账号或本地导入不能接管它。切换游戏库界面显示的账号本身不会改变正在运行的游戏所属账号。会话标识不授予平台凭据，也不改变存档目录。

build/owner-beat/packaged-runtime.log 对应 D8FE553B。六个独立 Android 进程使用合成账号检查跨账号复用、退出登录、重新登录、等待登记时撤销以及本地导入。没有退出真机上的 Meta 账号，未验证多账号真实登录。

Venture 自有扩展 SandboxSession 在 GameStore 启动 Activity 前登记包名、版本与 APK 摘要组成的构建键。GuestPlatformInit 从当前游戏清单和构建目录取得键，PlatformBroker 用独立的 ATTACH_SANDBOX 事务登记进程生命周期。PlatformService 核对 Binder 的 UID、PID、系统进程名和待启动的构建键，首次登记限时 120 秒。后续本地请求必须来自同一 PID 并持有同一个 Binder 对象。Binder 死亡清除会话，旧回调不会清除新的会话。宿主重启后需重新启动游戏。该机制用于关联生命周期，同 UID 共享文件和权限，不能证明发行方、平台身份或账号归属。

包 B670FE18D4C434F4E44C85DDAB6894C63288CEACF28E2713D291495C343E1103 的 build/session-beat/ownership.log 记录 15:51:22.833 权益通过，15:51:23.026 登记 PID 22879，15:51:24.392 平台拒绝，15:51:26.175 会话清除。凭据请求仍进入原有已安装包签名和注册表检查，未给沙盒授予独立游戏身份。build/session-beat/packaged-runtime.log 另外覆盖本地 Binder 测试中的超时、错误包名、版本变化、不同 PID 或 Binder、销毁和 PID 复用。未用合成 Binder 测试代替真机跨进程记录。

在 Android 的 Core::sandbox_game 中，启动商店游戏时使用用户选择的账号调用 OwnedLibrary::entitlement。该查询需要联网，发生账号变更、未授权、响应不完整或网络错误时停止本次启动。仅下载和导入不触发查询。本地导入不会获得商店权益。Venture 使用已有的 Meta 游戏库查询，不能代替游戏内的 Platform SDK 校验。

真机包 F67DD3E1E12B2A582E42700D50593AAA1BE8D0F47CC6A93783466F76701379DA 的 build/meta-check/ownership.log 记录了两次独立判断。15:17:29.879 启动器对 com.beatgames.beatsaber 的实时权益查询返回 0。15:17:31.206 本地 PlatformService 记录 no game signer，随后 PID 11155 的 Unity 初始化返回 -20005 并退出。沙盒导入沿用原有文件摘要检查，没有新增验签缓存。

复测包 80C2C1184DAE57D2CE2A7CD0FFF452006C6AC328A5C80ACEDAB9F7215FAA4F54 覆盖安装在 PICO 上。build/identity-check/ownership.log 记录 15:35:11 权益通过，PID 15660 存档目录自检通过，15:35:16 同 UID 调用缺少可验证的独立游戏签名，平台初始化失败并退出。空身份时同步和异步初始化均记录 app_id_matches=unknown。旧日志的 false 仅代表与空字符串比较，无法证明游戏传错 App ID。未变更 PlatformService 凭据发放条件。

### Beat Saber 的 OpenXR 输入证据

build/meta-check/beat-6281-xr.log 与 beat-11155-xr.log 来自上面的 F67DD3E1 真机包。PID 6281 在手势权限弹窗前报告四次 xrLocateSpace 验证失败。首例为动作空间、正时间、有效输出类型并附带扩展链。恢复后两侧动作空间的位置和方向都已追踪。PID 11155 没有出现该错误，左、右动作空间、头部追踪、布尔输入按下、双眼独立投影均有记录，仅提交 7 帧即因 Platform 初始化失败退出。无法据此确定错误原因、物理输入来源或游戏内操作是否成功。

后续版本在调试输入处理之前对同一会话、动作和手侧的布尔状态变化配对，要求释放时间晚于按下时间。聚合动作、失活、调试输入和跨会话状态不计。build/meta-check/space-records.log 为 PICO 独立测试进程 PID 13820 的合成输入，验证左右手配对及状态清理。上述两轮游戏记录早于这项改动，不能证明真实按下和释放配对。

### 成品 DEX 和 JNI 独立检查

build/four-check/previous-packaged-runtime.log 记录 06D99B4F 真机包六次独立进程检查。两个合成包分别用默认 Application 和原始测试 Context 挂载文件视图。PID 14892、14917 写入 42、99，14939、15011 恢复，15031、15050 不挂载 OBB 再次恢复。每次从宿主 files 路径打开的目录描述符都与对应游戏目录的设备号、inode 一致，目录列表可见 save，不含宿主 virtual。无 OBB 时仍能读取 DEX 包内资源。测试未运行 4XVR 的自定义 Application，不能据此断定其全部存档已分离。

Sanbuff 1.6 的 AddAppActivity.extractNativeLibs 只提取尚不存在的库。Venture 在核对缓存 base.apk 摘要后，以其清单重新确定入口，按 ZIP 条目大小、CRC32 和只读状态判断是否复用 ARM64 库。CRC32 只检测缓存损坏。缺失或损坏的库在同一目录用临时文件写完后原子替换。NativeActivity 入口直接写入 entry.so，DEX 入口修复 activity 文件。宿主适配库仍由 linkAdapters 负责。复用时会增加读取原生库的开销，未复制 OBB。

build/windows-android-arm64/packaged-runtime.log 对应 A1A4305E。PID 26400 在头显临时目录使用 testgame-arm64-v8a.apk 复测入口库，正常复用保持 inode，相同大小的损坏副本和缺失文件都能还原，符号链接目标内容保持原样。六次 DEX 测试均恢复了损坏的 activity 记录。测试仅改动样例副本。

先设置 ANDROID_HOME 和 JAVA_HOME，构建 venture_apk、venture_sandbox_fixture 和 venture_test_game_apks 后运行以下命令。

```powershell
python -m tools.android.venture_packaged_test --serial $env:ANDROID_SERIAL --apk build/windows-android-arm64/apk/venture-0.3.4.1-android-arm64.apk
```

脚本从成品 APK 读取 libxrdroid_seccomp.so 和 DEX，使用 Android app_process、MockPackageManager 和临时目录。两组测试共用 default-probe.apk，并使用不同的合成包信息。build/regression-1458/packaged-runtime.log 记录旧版本 PID 693、761、844、859 四次运行。验证主 OBB 与补丁的顺序、内容冲突不替换旧文件、相同副本转换为占位文件、同名源在两个测试目录下读取不同内容、存档值 42 和 99 分别恢复。覆盖组件工厂实例化，不代替系统投递和真实游戏测试。

### Beat Saber 的扩展资源

PICO B3110，商店应用 2448060205267927，com.beatgames.beatsaber，主扩展包 main.3714.com.beatgames.beatsaber.obb。Venture 在后台完成主包下载，回到前台后触发扫描和导入。商店附加资源目录不可用。以下为本地构建目录的日志。

| 记录 | 结果 |
|---|---|
| venture-beat-launch.log、venture-beat-obb.log | Android AssetManager 能读取 OBB 中的配置，但 Unity 的 jar:file 路径仍返回 404。 |
| venture-beat-assets.log | 直接将原始 OBB 当作完整资源包会缺失 APK 中的 unity_app_guid。 |
| venture-beat-proxy.log、venture-beat-fd.log | 系统不允许按路径重新打开代理文件。共享一个代理描述符读取时出现 maincore 读取错误。 |
| beat-readers-18786.log | 使用独立的代理读取位置并对齐资源区间。OBB 占位文件为 0 字节，openat 与 newfstatat 自检匹配游戏库原件的 inode 和 1610460996 字节。内存中 ZIP 目录 75156 字节，32 个代理读取器，报告耗尽 0 次。启动至手势权限提示前未再出现配置 404 或 maincore 错误。 |

14:16 旧版 APK SHA-256 为 57698CCBBC3BB60040E45D22717F7EFF5C2DE614326CAEAACCCF1B65CAE39D82。OpenXR 进入 FOCUSED，记录双眼投影和头部追踪，同时出现 xrLocateSpace 验证错误。权限对话框暂停了 Unity。14:51:49 恢复后，平台初始化返回 -20005，Unity 请求退出。Android 记录 PID 18786 为 EXIT_SELF，status=0。见 build/beat-exit-18786.log。映射和代理仅用于应用自有文件的只读访问。未修改游戏签名或申请额外外部存储权限。

### 4XVR

2026-12-31 在 10.25.165.88:5555 上用 Venture 的 Play 流程启动 4XVR，两次均通过在线权益查询、seccomp 存档目录和 APK 自检。游戏的 Platform 初始化仍报 -20005，进入影院不代表内购或账号功能可用。

| 本地证据 | 结果 |
| --- | --- |
| build/four-check/4xvr.log、first.png、first-timing.log | 包 80C2C118，PID 16860，影院界面可见，303.6 秒 27256 帧，平均 89.8 fps，报告 74 次掉帧。头部追踪与左右眼独立投影成功。 |
| build/four-restart/4xvr.log、xr.log、session.log | 覆盖安装 3677DEA5 后 PID 20302 再次进入 Main4XActivity。63.7 秒 5658 帧，平均 88.8 fps。仍传入空手部追踪句柄，未观察到有效手势或真实按键配对。未验证播放进度恢复。 |
| build/four-restart/packaged-runtime.log | 两组模拟包在创建、恢复及无 OBB 三种状态下均能按当前游戏清单读取 XR 功能并拒绝不匹配的包名。仅 VrApi 读取 VENTURE_HANDS_REQUIRED，OpenXR 的能力和追踪器结果由运行时提供。 |
| build/four-hand/ownership.log、xr.log | 包 CB58B31B，PID 21322。Venture 清单声明 com.picovr.permission.HAND_TRACKING，GuestPlatformInit 从当前游戏清单读取手势权限和功能。首轮触发系统弹窗，经 pico-cli 对 Venture 点击允许，系统确认 granted=true。 |
| build/four-granted/ownership.log、xr.log | 同包冷启动 PID 22181，授权保留，没有重复预约申请，双眼投影与头部追踪恢复。4XVR 仍传空追踪句柄，未记录成功创建追踪器或有效关节数据。无法把问题归因于缺少 Android 授权。 |

在 PICO B3110 上使用 Venture 已下载的 4XVR（5936567899722707）进行测试。日志文件位于本地 build 目录，不随源码提交。

- 旧版在导入时报告 No enabled game entry。按 Sanbuff 的做法在整个 Activity 或别名范围累计 MAIN 与启动类别后，已进入 Main4XActivity。
- 4xvr-restart-questlayer.log 记录了模拟关闭时的双眼独立投影和位置、方向追踪。243.8 秒共 21759 帧，平均 89.3 fps，报告 205 次掉帧。
- 4xvr-platform.log 中 PlatformService 拒绝了游戏身份（-20005），内购查询返回未初始化（-20007）。未验证付费权益、实际视频播放或真实手柄交互。
- 4xvr-controller-questlayer.log 中应用查询右手姿态时没有有效方向。启用虚拟控制器后，左右手均读取了模拟姿态并自动释放。该测试不证明物理输入可用。空手部追踪句柄返回 XR_ERROR_HANDLE_INVALID。

### 离线回归

构建测试 APK 后，将最新 probe.apk、default-probe.apk 和 ARM64 测试游戏导入 Venture 游戏库。测试脚本会重启 Venture，依次检查原生渲染、DEX 生命周期和冷启动存档。测试 APK 不需要安装到系统。Probe 在清单中反序声明两个私有 Provider，断言组件工厂按 initOrder 降序创建它们，能从 AssetManager 和 getPackageCodePath 指向的 ZIP 读取游戏资源，且均早于 Application.onCreate。单独进程的 Provider 不应在这里创建。导出组件及授予 URI 权限的组件不在本地初始化范围。

default-probe.apk 是导入游戏库的测试数据。它使用默认 Application，检查文件与 SharedPreferences 跨进程恢复、宿主同名记录缺失，以及 OBB 路径一致。测试脚本要求切换游戏后 PID 变化且计数仅加一。三个测试包均不属于最终交付的 Venture 安装依赖。新版 DEX 检查已在头显运行。

```powershell
cmake --build build/windows-android-arm64 --target venture_sandbox_fixture
python -m tools.android.venture_sandbox_test --serial $env:ANDROID_SERIAL --sdk $env:ANDROID_HOME
```

### 单 APK 的 OpenXR 输入调试

正常构建 venture_apk 即可。仅 Android 64 位 Venture 游戏进程支持，默认关闭。先用 Venture 启动游戏，确保它在前台同步 OpenXR 动作。在项目根目录使用以下命令。

```powershell
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL on
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL list
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL off
```

在 on 和 off 之间使用 `send <动作名> --hand right --ms 200 --x 1 --y 0`（可加 `--nowait`），动作名从 list 选择。手别默认为 any。持续 30 至 10000 毫秒。按键使用 x 是否为正，标量使用 x，摇杆使用 x 和 y，姿态动作在已有有效方向上叠加偏航和俯仰（弧度）。手势需应用提供对应动作。不会生成手部骨骼、原始眼动数据或开放设备未授权的追踪功能。模拟只在成功的 OpenXR 调用上生效，日志带 DEBUG input 标记，不能用作物理输入验收。

以下示例在没有有效物理方向时使用显式虚拟手柄。该模式只用于指定手的姿态动作，不设置真实追踪标志。支持单个及批量空间查询。

```powershell
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL on
try {
    python -m tools.android.xr_input --serial $env:ANDROID_SERIAL send aim_pose --controller --hand right --x 0.04 --y 0 --ms 400
} finally {
    python -m tools.android.xr_input --serial $env:ANDROID_SERIAL off
}
```
