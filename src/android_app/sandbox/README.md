# XRdroid Android 沙盒架构说明

正式交付只有一个 APK，显示名称为 **XRdroid**（独立版本线从 `1.0.0` 起算），包名为 `com.xrdroid.venture`。主进程负责 Meta 登录、游戏库和下载，`:stub1` 进程运行所选游戏。两者共享 Android UID、权限及应用数据。进程分离和 seccomp 不能保护同一 UID 的账号数据免受恶意 Guest 访问，只应加载可信来源的 APK。

## 游戏数据目录与汉化

导入时选择同时包含 APK 和包名文件夹的父目录。XRdroid 从 APK 的 AndroidManifest.xml 读取包名，按完整包名匹配同级文件夹，保留目录层级，将缺少的文件复制到可写的本机游戏数据目录。目标已有同名文件时保留原文件。系统文件选择器只授权单个 APK 时，XRdroid 无法列出它旁边的文件夹。

如果配置了多个游戏数据目录，导入含有配套数据的游戏时，在确认框里选择本次复制的目标。批量导入共用这次选择。目标目录只读或不可用时无法确认。取消不会提交任务，暂停后恢复仍使用原先选择的目录。删除目标配置后，需要重新发起导入。目录选择不改变挂载优先级。

游戏已安装时也可以直接把包名文件夹复制到已配置的数据目录，重启游戏即可。默认目录是头显的 `Download/xrdroid/`。仅通过 SAF 授权读取的外置存储需要手动复制。游戏启动时按配置顺序挂载第一个非空的同名目录，不合并多个目录。

《搏击的快感》231105.0 的资源示例

```text
Download/xrdroid/com.fyian.TheThrillOfTheFight/
  VR魔趣官网汉化_vrmoo.net/
    localized_text.txt
    arialuni_sdf_u2019
```

该游戏的适配器在 Unity 主线程上为匹配的 TextMeshPro 标签设置中文字体和译文。译文文件为 UTF-8，每行以制表符分隔原文和译文。未匹配的文本保留原文。适配器不执行数据目录中的脚本，也不需要关闭 Frida 过滤。

## Photon 登录

Photon 用自己的后端换会话，需要 Meta 签发的真实用户令牌。所有沙盒游戏（含本地导入）现在都走在线 Meta 账号：沙盒内 `ovr_User_GetAccessToken` / `ovr_User_GetUserProof` 由 `PlatformService` 的 `CredentialBroker` 使用 XRdroid 已登录的 Meta 账号向 Meta 换取，Photon 自行完成登录、刷新令牌并拉取资料，不再需要 WebView 登录页。

## 构建和复现

在仓库根目录执行（PowerShell）。先将 `ANDROID_SERIAL` 设为目标设备序列号，`ANDROID_HOME` 设为 Android SDK 路径。

```powershell
cmake --build build/windows-android-arm64 --target venture_apk --parallel 5
adb -s $env:ANDROID_SERIAL install -r build/windows-android-arm64/apk/xrdroid-1.0.3-android-arm64.apk
adb -s $env:ANDROID_SERIAL shell am start -W -n com.xrdroid.venture/.VentureActivity
```

在 Venture 内只有一条在线路径：无论 Meta 商店下载还是本地导入（`plan.local`），登录了 Meta 账号时都通过 `PlatformService`（`android:exported="false"`）和 `CredentialBroker` 用该账号获取真实身份、User Proof 与访问令牌；未登录时本地导入自动回落到原有的纯离线 Provider（`offline_provider.cpp`，本地假用户、访问令牌与 User Proof），无需登录即可启动。`headset_play.cpp` 默认为沙盒应用生成 `venture-settings.json`（含 Quest `androidBuild` 身份，除非显式设置为 `device`）。应用商店侧应答（entitlement、IAP、AssetFile、成就与排行榜）始终保持 `src/runtime/hle/ovrplatform/local_store.cpp` + `offline_provider.cpp` 的本地 arctrl 逻辑，不查询 Meta 商店。

仅支持 `arm64-v8a` 单 ABI 构建。游戏不交给 Android `PackageInstaller`，也不需要另外安装沙盒。应用位置为 `files/virtual/<package>/<build>/`，目录键由版本号与 APK SHA-256 组成。用户可通过 `GameDataDirs` 配置多个数据目录（本机存储或通过 SAF 授权的外置 U 盘），由 `GameDataMounter` 按优先级挂载首个非空 `<packageName>/` 子目录。切换游戏时会自动结束上一个 `:stub1` 进程并重置 `SandboxSession`。

## 当前架构（对齐 sanbuff-cpp）

沙盒采用 **纯 `seccomp-bpf` + 原生 `libbinder_ndk` `AIBinder` 代理 + 真实客体 `BIND_APPLICATION`/`LoadedApk` + `StubActivity`/`ClientTransaction` + JNI `RegisterNatives`** 实现：零 Java `Proxy` Binder、零 PLT/GOT/inline hook、零 `mprotect`（`execmod`）。

### Java 层（`src/android_app/sandbox/java/`）

| 文件 | 职责 |
|---|---|
| `StubActivity.java` / `StubActivity2D.java` | 对称的 2D ↔ VR 轻量宿主容器幕布：`StubActivity` 持有 `pvr.app.type=vr` Full-Space `WindowToken`，`StubActivity2D` 供 Horizon OS 2D Panel 应用（如 YouTube VR）显示；进程级单次绑定 `PlatformService` 并支持 `singleTask` `onNewIntent` 复用，退出时调用 `reportVirtualFs()`。 |
| `SandboxRuntime.java` | 客体启动编排：安装 seccomp-bpf、挂载虚拟文件系统与 `/proc/self/cmdline` 重定向、预建真实客体 `LoadedApk` 并复用系统 `PathClassLoader`（`addDexPath` / `addNativePath`）、`GuestPlatformInit.attachInGuestLoader`、`handleBindApplication` 与主 Activity 启动。 |
| `SandboxSharedLibs.java` | 对齐 `sanbuff-cpp` `vdesk_pkg_loader.c`（`FUN_00285db8`）：拷贝宿主 `primaryCpuAbi`/`secondaryCpuAbi`，解析 `<uses-library>`（含 `targetSdk < 28` 隐式 `org.apache.http.legacy`）填入 `ApplicationInfo.sharedLibraryInfos` 与 `sharedLibraryFiles`。 |
| `SandboxGuestBinder.java` | 准备 `meta-framework.jar`（`assets/game/meta/*.dex`），直接作为真实 `PathClassLoader` 挂载到 `sharedLibraryLoadersAfter`，并派发 `ActivityThread.H.BIND_APPLICATION`。 |
| `SandboxLifecycle.java` | 无锁虚拟 Activity `ClientTransaction` 派发器（对齐 `sanbuff-cpp` `vdesk_lifecycle_*.c` / `vdesk_activity_client.c`）；调用方与 JNI 直接访问 `SandboxHostPolicy`、`SandboxActivityStack`、`SandboxHostCoordinator` 与 `SandboxPermissions`。 |
| `SandboxHostPolicy.java` | 无状态 2D/VR 宿主与窗口分类策略（启动入口与运行期路由共用唯一判定入口）。 |
| `SandboxActivityStack.java` | 自加锁封装的虚拟 Activity 栈、显式槽位生命周期状态（对齐 `vdesk_activity_state.cpp` `VdActivityStateMgr` / `VdActSlot`）、悬挂 caller 引用清理、任务亲和度与 `token` → 宿主 `WindowToken` 映射。 |
| `SandboxHostCoordinator.java` | 自加锁封装的双向 2D ↔ VR `StubActivity` 宿主注册表、切换状态机、空栈保活与空闲回收（严格保持 `Coordinator → Stack` 单向锁序，所有 IPC 均在锁外执行）。 |
| `SandboxPermissions.java` | 运行时权限解析、`REQUEST_PERMISSIONS` / `REQUEST_PERMISSIONS_VR` 路由与 API 30+/33+ 存储权限兼容（从 `SandboxLifecycle.java` 拆分）。 |
| `SandboxTransactions.java` | 反射派发 `ClientTransaction`（`LaunchActivityItem` 含 `referrer`、`ResumeActivityItem`、`TopResumedActivityChangeItem`、`PauseActivityItem` 设 `dontReport=true`、`DestroyActivityItem`）与 API 30–36 `dispatchActivityResult`。 |
| `SandboxPackageStore.java` | 缓存客体 `PackageInfo`（含真实签名、`InstallSourceInfo="com.oculus.ocms"`、短类名归一化与组件元数据），供 `sandbox_pm.c` 和 `AppBindData` 查询。 |
| `SandboxBroadcasts.java` | 动态/静态 `BroadcastReceiver` 注册、匹配与投递（含 API 34+ `sentFromUid`/`sentFromPackage`、`goAsync()` 与 `finishReceiver`）。 |
| `SandboxBinderBridge.java` | 向 `ServiceManager.sCache` 和框架单例（含 `DisplayManagerGlobal.mDm`）安装原生 `AIBinder` 代理（`*$Stub$Proxy`），包含 `IDisplayManager`、`IUriGrantsManager`、`IRestrictionsManager` 与 `IAccountManager` 在内的 33 个系统服务及动态 `TRANSACTION_*` 签名注册。 |
| `SandboxCompat.java` | 声明 `sandbox_compat.c` / `sandbox_audio.c` 的原生 Android 13–16 与 PICO OS 兼容接口（含 `nativeFinalizeGuestProcess`）。 |
| `GameDataDirs.java` / `GameDataMounter.java` | 多目录游戏数据管理与零拷贝挂载：支持本机目录与 SAF 外置 U 盘持久化授权、按优先级查找并挂载至 `cache/virtual/external-game-data/`（path 或 fd-backed `seccomp-bpf` 扩展项）。 |
| `GameStore.java` / `GuestArchive.java` / `ManifestFinder.java` / `XrGuestLayout.java` | 游戏库导入与 SHA-256 校验、ARM64 原生库原样提取与只读校验（保留 APK 内原始文件供完整性自校验，仅对 APK 未声明的宿主适配库建软链，并通过 `linkerRedirects()` 按 ELF64 动态导出识别内置 Meta Platform 加载库）、OBB 零字节占位（上限 256）与 `obb_view` 符号链接视图（`plan.json` 与 `venture-settings.json` 严格路由到宿主 OBB 目录）、清单入口解析及 `virtual/default/<package>` 目录布局。 |
| `PhotonGlowPatcher.java` / `CloudflareEdges.java` / `PhotonCdn.java` / `PhotonMedia.java` | Photon `libvulkansurface.so` `AHardwareBuffer_acquire` 泄漏修补与 Cloudflare Media3 CDN 路由优化。 |

### 原生层（`src/android_app/sandbox/`）

| 文件 | 职责 |
|---|---|
| `seccomp_internal.h` / `seccomp.c` / `seccomp_trap.c` | 纯 `seccomp-bpf`（`TSYNC`）策略安装（`execve`/`execveat`/`ptrace`/`process_vm_*` 拒绝、`prctl(PR_GET_SECCOMP)` 返回 0）、`SIGSYS` 保护与客体 handler 链接、1024B 信号栈安全缓冲、OBB 占位（含 fd-backed 与写/删保护）/存档目录（精确匹配与 inode 回退）/路径前缀/精确文件（`/proc/{self,thread-self,<pid>}/cmdline`）重定向、`linker64` PC 限定的 HLE 动态库重定向（不改变普通 `libc`/客体文件读取与 `stat` 视图）、`statx` 与 `readlinkat`/`getcwd` 反向路径还原，以及 `raw_svc` 统一系统调用入口。 |
| `sandbox_binder_internal.h` / `sandbox_binder_core.c` / `sandbox_binder_jni.c` | 统一 `libbinder_ndk` `AIBinder` 代理引擎（按远端句柄去重与 `reserved`/`in_use` 并发安全、post-hook 负返回值传播）、`AParcel` ↔ `android.os.Parcel` 桥接、共享 `sb_resolve_tx()`、`AttributionSourceState` 递归改写（含 `packageName`、`attributionTag`、`uid`、`pid` 与 `next[]`），以及包含 `IBinder` 令牌触发条件在内的事务分派。 |
| `sandbox_binder_rewriter.c` | 签名驱动的通用请求参数改写器（支持 `[Ljava/lang/String;` 透传、`AttributionSourceState.CREATOR` 与通用 `Parcelable` `CREATOR`，并为 `VirtualDisplayConfig.mName` 补齐 `ns_` 前缀以防止 PICO OS 将离屏 XR 虚拟显示面板空间化；遇到多态 `CharSequence` 时停止结构化解析并原样拷贝尾部，保留前置包名改写）。 |
| `sandbox_pm.c` | `IPackageManager` 原生预钩子（返回客体签名、`PackageInfo`、`ApplicationInfo`、组件信息、`InstallSourceInfo`、UID、`getPackagesForUid`/`getNameForUid`、权限检查与 Intent 解析）。 |
| `sandbox_activity.c` | `IActivityTaskManager` / `IActivityManager` / `IActivityClientController` 原生钩子（客体 `ClientTransaction` 启动与销毁、虚拟 `BinderProxy` 令牌管理、`activityLocalRelaunch`、`ContentProvider` 包装与按 `pid` 匹配改写 `getRunningAppProcesses`）。 |
| `sandbox_broadcast.c` | 原生 `AIBinder` 广播注册/发送/完成钩子，协作 `SandboxBroadcasts.java`。 |
| `sandbox_window_session.c` | `IWindowSession` 原生钩子（改写 `LayoutParams.packageName`、虚拟 `token` → 宿主 `WindowToken`、PICO OS `spatialContainerInfo.packageName`（`type=2030/2037`），以及按标识符边界重写 `<guestPkg>/<activity>` 标题字段）。 |
| `sandbox_compat.c` | Android 13–16 与 PICO OS 兼容层：隐藏 API 白名单、`IExtApplicationInfo` 与 `ApplicationInfoSysEx` 继承、完整 `Settings.{System,Secure,Global,Config}` 与 `ActivityThread` 缓存清理、`prctl(PR_SET_NAME)` 与 `mAllApplications` 宿主移除，以及 W^X 库权限规范化。 |
| `sandbox_audio.c` | 通过 JNI `RegisterNatives` 改写 `AudioTrack` / `AudioRecord` / `MediaPlayer` / `SoundPool` / `ToneGenerator` / `MediaRecorder` / `AudioEffect` / `Visualizer` / `MediaDrm` 的 `native_setup` 归因包名（动态使用 `sb_host_pkg()`）。 |
| `ignored_library.c` | 为固定排除列表中的库提供无副作用占位 `libxrdroid_ignored.so`。 |

## 对照 sanbuff-cpp

| `sanbuff-cpp` 来源 | 当前实现 |
|---|---|
| `vdesk_sc2_bpf.c` / `vdesk_sc2_handler.c` / `0033502c` / `00335138` / `003357c4` | `seccomp.c`、`seccomp_trap.c`：`TSYNC` 安装、`SIGSYS` 掩码保护、raw `svc`、`chdir`/`getcwd`/`readlinkat`/`openat`/`openat2`/`newfstatat`/`statx` 重定向与反向路径还原。 |
| `vdesk_binder_node.c` / `vdesk_binder_dispatch.c` / `vdesk_attr_source.c` | `sandbox_binder_core.c`、`sandbox_binder_jni.c`、`sandbox_binder_rewriter.c`：`AIBinder` 代理节点、签名驱动改写、递归 `AttributionSourceState` 改写。 |
| `vdesk_window_session.c` | `sandbox_window_session.c`：`addToDisplay*` / `relayout*` `LayoutParams` 与 `WindowToken` 改写。 |
| `vdesk_compat_appinfo.c` / `vdesk_compat_settings.c` / `vdesk_compat_audio.c` / `vdesk_compat_binder.c` | `sandbox_compat.c`、`sandbox_audio.c`、`SandboxBinderBridge.java`：`IExtApplicationInfo`/`ApplicationInfoSysEx`、`Settings$Config` 等全量缓存清理、9 组媒体 `native_setup` 归因改写、`IUriGrantsManager`/`IRestrictionsManager` 代理。 |
| `vdesk_bootstrap.c` / `vdesk_app_bind.c` / `vdesk_lifecycle_*.c` | `SandboxRuntime.java`、`SandboxGuestBinder.java`、`SandboxLifecycle.java`、`SandboxTransactions.java`、`StubActivity.java`。 |
| `AddAppActivity.java` / `ManifestFinder.java` / `EngineSoLoader.java` | `GuestArchive.java`、`ManifestFinder.java`、`GameStore.java`。 |

已移除的旧实现：`AssetLayout.java`、`AssetZip.java`（及其旧测试 `AssetLayoutTest.java`）、`ReceiverRoutesTest.java`、`ServiceRoutesTest.java`，以及更早期删除的 `GuestFactory` / `GuestActivity` / `GuestApplication` / `GuestBinderProxy` / `GuestLifecycle` / `GuestPackageCompat` / `GuestProviders` / `GuestReceiver` / `GuestService` / `XrStubContext` 与旧 `mountArchive` 宿主 APK 替换路径。

## 自动化测试

### 1. 主机单元测试

```powershell
python tests/android_apk_test.py
```

### 2. 打包后沙盒运行时测试（`app_process`）

```powershell
cmake --build build/windows-android-arm64 --target venture_apk venture_sandbox_fixture venture_test_game_apks --parallel 5
python -m tools.android.venture_packaged_test --serial $env:ANDROID_SERIAL --apk build/windows-android-arm64/apk/xrdroid-1.0.3-android-arm64.apk
```

### 3. OpenXR Probe APK 端到端测试

```powershell
cmake --build build/windows-android-arm64 --target venture_xr_probe_apk --parallel 5
python -m tools.android.xr_probe_test --serial $env:ANDROID_SERIAL
```

### 4. 单文件原生 seccomp 回归（`save_dir.c`）

```powershell
& "$env:ANDROID_HOME/ndk/<ver>/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe" `
  --target=aarch64-linux-android30 -Wall -Wextra -Werror `
  tests/android/sandbox_assets/save_dir.c -llog -o build/save_dir
```

覆盖无 OBB 与单 OBB 两组 `create`/`restore` 流程、`openat`/`newfstatat`/`statx` 重定向以及 `chdir`/`getcwd` 反向路径还原。

### 5. 单 APK 的 OpenXR 输入调试

完整步骤见 [OpenXR 模拟输入与 YouTube VR 回归](../../../tools/android/xr_hud.md)。先运行 `list` 查看当前应用注册的动作，再把下面的 `aim_pose` 换成实际名称。

```powershell
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL on
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL list
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL send aim_pose --controller --hand right --x 0.04 --y 0 --ms 400
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL off
```

### 6. 4XVR 浏览器多进程回归

在头显上启动 `cn.vr4p.oculus4xvrplayerov`，打开「浏览器」并选择哔哩哔哩。等网页显示后返回，再打开抖音。用 `adb shell ps -A` 确认主进程在两次导航后仍为同一 PID，并检查 Gecko 的 GPU 和网页子进程是否启动。

Android 按绑定时收到的 `IServiceConnection` Binder 查找连接。沙盒转发 `updateServiceGroup` 时应复用 `bindService` 注册的代理并保留分组和优先级参数，只有 `unbindService` 才移除映射。若 Gecko 的 launcher 线程在 `JNIRunnable.run()` 后触发 `MOZ_CRASH(JNI exception)`，先检查 Java 异常栈是否包含 `ContextImpl.updateServiceGroup` 和 `Could not find connection`。

## 自动更新与发布

Android 版 XRdroid 使用与旧版 `com.taowen.xrdroid`（`xrdroid/android/latest.json`）隔离的独立更新通道：

- 清单地址：`https://download.biggerdroid.com/xrdroid-pico/android/latest.json`
- R2 路径：`arctrl-downloads/xrdroid-pico/android/xrdroid-pico-v<versionName>-<sha12>.apk`
- 发布脚本：`tools/android/publish_release.ps1`（接受 `-Apk`、`-Version`，支持 `-PrepareOnly` 本地暂存与正式发布校验 SHA-256 及 16 KiB 对齐）
- 版本说明：`scripts/release-notes/xrdroid-<versionName>.txt`（从 `1.0.0` 重新开始，不继承旧版历史）

## 限制与安全说明

- `:stub1` 与宿主共享 Android UID，不提供抵御恶意同 UID 代码的系统级隔离。
- 在线 Mothership 设备证明令牌等依赖官方 Quest 3 硬件证明的能力在非 Quest 设备上不可用。
- 仅支持 ARM64 单 APK，暂不支持拆分安装包、限时试玩与运行时按需下载。
