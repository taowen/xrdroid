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

- 位置为应用内部的 `files/virtual/<package>/<build>/`。目录键取版本号和 APK 的 SHA-256。已知大小和版本须与游戏库一致。首次导入在临时目录核对摘要再发布，复用时重新读取缓存 APK 校验。本地导入优先使用游戏库记录的摘要，缺失时计算源文件摘要。摘要不证明商店授权，也不覆盖已解压的库。旧版本仍保留，会占用额外空间。运行时一次只选择一个游戏，切换游戏需要先退出。
- 商店下载完成时检查任务所用账号，Play 时检查所选账号。两者均要求本地游戏库中有对应的拥有记录。这项检查无法代替 Meta 在线授权，未向游戏提供账号凭据。
- arm64 单 APK，支持 NativeActivity 与 DEX 入口。扩展文件按原名称复制到对应的 OBB 目录。DEX 应用共享 Venture 默认外部目录，尚不支持拆分安装包、限时试玩和运行时按需下载。
- Meta 登录与游戏内 Platform SDK 是不同环节。未将 Meta 令牌注入游戏，未放宽原有 PlatformService 签名检查。游戏内账号与授权服务尚未完成验收。

## 对照 sanbuff-cpp

| 来源 | 当前实现及差异 |
|---|---|
| com/vdesk/AddAppActivity.java、ManifestFinder.java | GuestArchive、ManifestFinder 适配单 APK 导入、库提取、启动 Activity 及别名解析。未实现拆分包管理。 |
| com/sanbuff/virtual/EngineSoLoader.java | 复用 ELF 判断思路，增加架构检查。XR 适配库来自本项目。 |
| com/sanbuff/stub/StubActivity.java | 复用 Intent 和退出生命周期逻辑。DEX 分支通过 Guest 声明的 AppComponentFactory 实例化 Application 和 Activity。Service、通用 Provider 和广播路由尚未实现。 |
| native/restored/libnative/src/0033502c、00335138、00333c80 | 对照 Ghidra 还原 TSYNC 安装、调用号分支、指令地址匹配和 TRAP 分发。将代码区间缩为每条调用的一个返回地址。并非直接编译整个还原库。 |
| xrdroid 923a288e 的 XrGuestLayout | NativeActivity 使用 virtual/default/包名。DEX 存档沿用 Android 应用目录。 |

Ghidra 中 0x0034e8d8 的 17 项表前两项为 56 和 79。0x0034e9e8 的六项表属于身份查询，未采用。两个分支都先安装基础限制。DEX 分支在 Activity 创建前再安装文件过滤器，内核通过 SIGSYS 分发只读 openat 和 newfstatat。按设备号和 inode 识别宿主 APK，返回所选游戏 APK 的文件或元数据。文件视图影响整个 stub 进程，包括框架自身重新打开宿主 APK 的操作。它没有覆盖写入、其他路径或原表其余 15 项。没有修改系统权限、模拟身份或替代平台授权。

验证时分别检查 XRdroid 的 TSYNC 日志、APK inode 与普通文件及错误码自检、Unity 的产品名和 XR 会话。NativeActivity 样例只覆盖基础过滤层和 XR 回归，不能用它证明 DEX 文件映射或真实游戏通过。

## 启动过程和限制

GameStore 从 Venture 游戏库准备 APK，GuestArchive 发布只读文件、组件名称和原生库。UnityOpenXR 会通过 dladdr 拼接相邻库路径，因此启动时更新指向 Android nativeLibraryDir 的 XR 适配库链接。原生入口和 PlatformInit 共用类加载器，避免重复载入平台库。

GuestFactory 在 DEX 模式下使用应用声明的组件工厂。attachBaseContext 时尚未挂载游戏资源。PlatformInit 初始化 XR 后，Startup 挂载资源并调用 AndroidX Startup 的内部方法 discoverAndInitialize(Bundle)，不同版本可能不兼容。系统随后调用 Application.onCreate，在 onActivityPreCreated 安装只读 APK 映射。

GuestArchive 排除固定名称的 Frida Gadget 库、配置及关联脚本，不改写原始 APK。依赖这些库的 Cubism MR-Fix 在初始化阶段报告缺失依赖，不能用它判断原版的兼容性。

## 真机回归

在 PICO B3110 上使用 Venture 已下载的 4XVR（5936567899722707）进行测试。日志文件位于本地 build 目录，不随源码提交。

- 旧版在导入时报告 No enabled game entry。按 Sanbuff 的做法在整个 Activity 或别名范围累计 MAIN 与启动类别后，已进入 Main4XActivity。
- 4xvr-restart-questlayer.log 记录了模拟关闭时的双眼独立投影和位置、方向追踪。243.8 秒共 21759 帧，平均 89.3 fps，报告 205 次掉帧。
- 4xvr-platform.log 中 PlatformService 拒绝了游戏身份（-20005），内购查询返回未初始化（-20007）。未验证付费权益、实际视频播放或真实手柄交互。
- 4xvr-controller-questlayer.log 中应用查询右手姿态时没有有效方向。启用虚拟控制器后，左右手均读取了模拟姿态并自动释放。该测试不证明物理输入可用。空手部追踪句柄返回 XR_ERROR_HANDLE_INVALID。

### 离线回归

构建测试 APK 后，将 probe.apk 和 ARM64 测试游戏导入 Venture 游戏库。测试脚本会重启 Venture，依次检查原生渲染、DEX 生命周期和冷启动存档。测试 APK 不需要安装到系统。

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

在 on 和 off 之间使用 `send <动作名> --hand right --ms 200 --x 1 --y 0`，动作名从 list 选择。手别默认为 any。持续 30 至 2000 毫秒。按键使用 x 是否为正，标量使用 x，摇杆使用 x 和 y，姿态动作在已有有效方向上叠加偏航和俯仰（弧度）。手势需应用提供对应动作。不会生成手部骨骼、原始眼动数据或开放设备未授权的追踪功能。模拟只在成功的 OpenXR 调用上生效，日志带 DEBUG input 标记，不能用作物理输入验收。

以下示例在没有有效物理方向时使用显式虚拟手柄。该模式只用于指定手的姿态动作，不设置真实追踪标志。支持单个及批量空间查询。

```powershell
python -m tools.android.xr_input --serial $env:ANDROID_SERIAL on
try {
    python -m tools.android.xr_input --serial $env:ANDROID_SERIAL send aim_pose --controller --hand right --x 0.04 --y 0 --ms 400
} finally {
    python -m tools.android.xr_input --serial $env:ANDROID_SERIAL off
}
```
