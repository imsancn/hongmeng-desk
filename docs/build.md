# 从源码构建 OHDesk

## 本机快速构建

在 Windows PowerShell 7.2 以上版本中，从仓库根目录运行。当前电脑的工具链位于旧实验目录下的 `.local`，新工程不依赖旧工程的页面、Rust 源码或已编译应用。

```powershell
Set-Location -LiteralPath E:\github\hongmeng-desk
$env:HMDESK_TOOL_HOME = 'E:\github\hmdesk\.local'
$env:JAVA_HOME = 'E:\app\Android\Android Studio\jbr'
.\tools\Build-App.ps1
```

`Build-App.ps1` 构建统一的 OHDesk 单包（`org.hmdesk.host`，API 23，`x86_64`）。

- 每个构建目录独立递增版本。脚本分别取源码基准和该目录最近一次成功构建的版本号、版本码中的较大值，再将补丁号和版本码各加 1。以 1.2.0（10200）为基准，首次打包得到 1.2.1（10201），下次得到 1.2.2（10202）。
- 新版本写入隔离工程的应用和包清单，源码保留基准版本。构建失败时沿用上一次成功的清单。`-StatusOnly` 和重新签名均沿用现有版本。需要连续升级同一台设备时请使用同一构建目录。

- 使用 Cargo 离线编译 Rust 静态库（`--no-default-features --features host,controller`）。
- 使用 API 23 Clang 编译 `entry.cpp`、`host/host_napi.cpp`、`controller/controller_napi.cpp` 并链接单个 `libentry.so` 与统一的 `libvpx.a`（含 VP8 编码与解码）。
- 在隔离目录 `.build\stage\app-<随机标识>` 中准备新的 Hvigor 工程并执行 ArkTS 编译与 SDK 打包，产物写入 `.build\artifacts\HMDesk-<版本号>-api23-x86_64-unsigned.hap`。
- `Confirm-AppPackage` 校验单个 `EntryAbility`、单个 `libs/x86_64/libentry.so` 和四项声明权限 `ohos.permission.INTERNET`、`ohos.permission.READ_PASTEBOARD`、`ohos.permission.CUSTOM_SCREEN_RECORDING`、`ohos.permission.DISTRIBUTED_DATASYNC`。同时检查主控、被控、地址簿、值守、「关于」、邀请卡和显示时钟组件。
- 分布式数据同步权限仅在主动选择可信设备时申请。未授权时可使用复制邀请卡。现有调试 ACL 不增加分布式特权。运行 [邀请、设备发现与显示测试](distributed-invite.md#自动化测试) 时使用和打包相同的 SDK。
- 构建脚本在编译 ArkTS 前按北京时间生成 `yyyy-MM-dd` 格式的构建日期。Hvigor 将其写入 `BuildProfile.BUILD_DATE`，交付清单记录同一值 `buildDate`。直接用 Hvigor 构建时也按北京时间生成。打包和签名都会核对日期，重新签名或安装不会改变应用显示的日期。
- 将版本、产物摘要与全部构建输入文件的 SHA-256 写入 `.build\app.json`（`format: 2`）。若构建期间源文件发生变化，脚本会列出文件并中止。此脚本不会运行测试、签名、安装或提交。

可用 `-BuildRoot` 指定独立的输出根目录，签名时使用同一目录。`out\` 是当前本地交付副本目录，Git 会忽略它。重新构建不会覆盖此处保留的交付副本。旧版 1.0.1 双包源码和历史产物归档在本地 `.build\archive\split-1.0.1\` 中（Git 忽略）。

## 调试签名

仅在本地开发环境中执行。指定一个已有、只绑定该授权设备的调试 profile JSON 文件。脚本只复制其单个 UDID 字段，使用 `host-signing\` 中的开发证书（`org.hmdesk.host`，`CN=HMDesk Host Debug`），并以 OpenHarmony SDK 示例 CA 签署 normal APL 调试包。不会连接 HDC，不会读设备或安装软件。

```powershell
$profilePath = Read-Host '本机单设备调试 profile.json 的完整路径'
.\tools\Sign-App.ps1 -DeviceProfile $profilePath
```

- 签名包位于 `.build\artifacts\HMDesk-<版本号>-api23-x86_64-debug.hap`。签名脚本从 `.build\app.json` 读取本次构建的版本，校验包名、版本、API、权限声明和源码清单，并核对嵌入的 profile 与本次签名使用的文件一致。
- 复用 `host-signing\` 证书可使已安装 `org.hmdesk.host` 1.0.0/1.0.1 的测试机直接覆盖升级，保留设备身份文件 `host-v1.identity` 与 Preferences `host-addresses-v1`。双机联调时，请分别使用各自目标机的授权 profile 生成对应调试包。
- profile 从签名时起有效 7 天。SDK 示例密钥口令是公开信息，只能用于本地调试。调试 HAP 内含设备绑定信息，不要上传到公开仓库。上架或向其他设备分发须另走正式签名流程。
- 避免把密钥、签名材料、设备配置或签名日志提交到 Git。
- 调试包使用 normal APL。按 [OpenHarmony 调试 ACL 流程](https://raw.githubusercontent.com/openharmony/docs/master/zh-cn/application-dev/security/AccessToken/declare-permissions-in-acl.md)，为 `READ_PASTEBOARD` 和 `CUSTOM_SCREEN_RECORDING` 配置申请资格。后者需系统支持并由用户在设置中手动允许。实际读取仍须系统用户授权。商用签名需另行申请受限权限。可设置 `HMDESK_TOOL_HOME` 为工具目录后运行 `node --test tests/clipboard/sync.test.cjs`。API 23 的本机 Hvigor 校验器拒绝 `pc` 作为 `deviceTypes`，因此沿用原型的 `default` 和 `2in1`。实际能否在设备类型为 `pc` 的 KaihongOS 物理机安装须独立确认。

## 工具链布局

`-ToolHome` 优先于环境变量 `HMDESK_TOOL_HOME`，两者均未设置时使用本仓库的 `.local`。`-Jdk` 优先于 `JAVA_HOME`。本机采用 Node.js 24.22.3、JBR 25、Rust 1.101.0 和 Native SDK 6.1.0.31。建议工具链使用不含空格的目录。

| 工具根目录内的路径 | 构建所需内容 |
| --- | --- |
| `sdk\23\` | OpenHarmony API 23 的 ets、js、native、toolchains，含 SDK 的 packer 和签名工具 |
| `rust\` | Windows GNU 工具链、Cargo、主机标准库、`x86_64-unknown-linux-ohos` 标准库 |
| `cargo\` | 与 [Cargo.lock](../core/Cargo.lock) 对应的 Cargo 缓存。首次联网准备可在设置 `CARGO_HOME` 后执行 `cargo fetch --locked --manifest-path core/Cargo.toml` |
| `msys\ucrt64\bin` | GNU binutils 和运行库。旧环境另在 `qemu` 中放有配套 DLL，构建不启动虚拟机 |
| `oh-build\node_modules\@ohos\` | `hvigor` 和 `hvigor-ohos-plugin` 均为 `6.23.7`，从 OpenHarmony 软件源安装。系统 PATH 中须有 `node.exe` |
| `vpx-ohos-dec\include\vpx`、`vpx-ohos-dec\lib\libvpx.a` | 统一的 libvpx 1.16.0 静态库和头文件（含 VP8 编码器与解码器；保留历史目录名），由 `bash tools/build-vpx.sh` 构建 |

本地已有交叉编译的 libvpx 时无须重复构建。准备新工具链时，把 libvpx 1.16.0 源码放在 `source/libvpx-1.16.0`、MSYS make 放在 `msys/usr/bin/make.exe`，在配置相同 `HMDESK_TOOL_HOME` 的 Git Bash 下运行 `bash tools/build-vpx.sh`。脚本同时编译 VP8 编码器与解码器，禁用示例、单元测试和 VP9。`tools/build-vpx-dec.sh` 已改为转发至 `tools/build-vpx.sh`。

## 媒体与性能构建开关

`tools/Build-App.ps1` 兼容 Windows PowerShell 5.1 与 PowerShell 7.2+，默认构建启用稳定性护栏与 `perf.v1` 观测，其余候选优化路径按需开启以便对照实测：

| 参数 | 可选值 / 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `-CapturePath` | `AutoCpu` / `GlReadback` / `EncoderSurface` / `GpuBlit` | `AutoCpu` | 被控端采屏与读回/直通路径 |
| `-GpuBlitSwapRb` | 开关 | 关 | 启用 `GpuBlit` 时交换 R/B 通道 |
| `-RenderPath` | `PixelMap` / `DecoderSurface` | `PixelMap` | 主控端首次运行的默认输出。用户在「设置 → 常规 → 远程画面输出」保存的偏好优先生效。测试时在会话详情中确认实际路径 |
| `-DecLowLatency` | 开关 | 关 | 开启解码器低延迟提示 |
| `-QueueAgePolicy` | 开关 | 关 | 开启 Rust `queue-age-policy` 帧年龄策略特性 |
| `-AdaptBitrate` | 开关 | 关 | 开启 5 档（2–12 Mbps）滞回式动态码率调整 |
| `-EncBitrateBps` | `2000000` / `3000000` / `5000000` / `8000000` / `12000000` | `5000000` | 初始编码目标码率（bps） |
| `-EncGopMs` | `2000` / `5000` | `5000` | 关键帧间隔（ms） |
| `-IdleThrottle` | 开关 | 关 | 开启静态桌面降采样节流（与无人值守零外发隔离） |
| `-Nv12Ways` | `1` / `2` / `4` | `4` | RGBA/BGRA → NV12 并行线程数 |
| `-EncWaitMs` | `1` / `2` / `3` | `2` | 编码输入等待预算（ms） |
| `-FenceTimeoutMs` | `4` / `8` / `16` / `100` | `100` | 采屏 Fence 等待超时（ms） |
| `-DisablePerfObs` | 开关 | 关（即默认启用） | 关闭 `perf.v1` 直方图观测 |
| `-CandidateTag` | 字符串（`^[A-Za-z0-9._-]{1,64}$`） | 空 | 写入 `.build\app.json` 的对照标记 |

## 常见构建问题

- Cargo 离线缺包时检查 `CARGO_HOME` 和锁文件对应版本。代码生成走 Rust protobuf-codegen，无须安装 protoc。
- 若原生链接缺少 `.so` 或头文件，先确认 Native SDK 的 API 版本与架构。ArkTS 工程单独打开时不会自动构建 Rust 或链接 libvpx，请使用仓库构建脚本。
- Hvigor 报错请检查 `hv-compile.log`，打包报错请检查 `pack-hap.log`。JDK 25 运行 SDK 打包工具时可能显示 `sun.misc.Unsafe` 弃用警告。
- 调试签名失败时检查单设备 profile 的类型和本机 SDK 的示例证书。签名日志可能包含设备信息，仅保留在本机。

## 版本发布（GitHub Actions）

推送 `v<版本号>` 标签（如 `v1.2.24`）时，`.github/workflows/release.yml` 会自动执行并发布 GitHub Release：

```powershell
git tag v1.2.24
git push origin v1.2.24
```

- 校验标签格式不低于 `core/Cargo.toml` 的基准版本，并运行 `cargo test --manifest-path core/Cargo.toml --locked`。
- 自动从 `docs/release-notes.md` 提取对应版本的「版本演进」更新内容，附上自上一个版本标签以来的提交列表、权限声明与构建说明，作为 Release 正文。
- 附带源码归档（`.tar.gz` / `.zip`）与 `SHA256SUMS.txt`。
- 云端没有 OpenHarmony API 23 SDK 与设备绑定调试 profile，无法直接产出 HAP；安装包仍按上文在本机执行 `Build-App.ps1` / `Sign-App.ps1` 生成，调试 HAP 不上传公开仓库。
- 也可在 GitHub Actions 页面手动触发 `Release` 工作流。
