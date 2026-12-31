# 单包架构与协同开发

## 1.2.0 单包状态

OHDesk 1.2.0 将原被控端与主控端合并为单一入口应用（`org.hmdesk.host`，`versionName: 1.2.0`，`versionCode: 10200`，OpenHarmony API 23，`x86_64`），声明 `ohos.permission.INTERNET` 和 `ohos.permission.READ_PASTEBOARD`。

| 层次 | 已合入 | 待统一验收 |
| --- | --- | --- |
| 界面与导航 `ohos/entry/src/main/ets/` | 单一 `EntryAbility` 与 [pages/Index.ets](../ohos/entry/src/main/ets/pages/Index.ets)，在 [ControllerPanel.ets](../ohos/entry/src/main/ets/controller/ControllerPanel.ets)（控制远端）、[HostPanel.ets](../ohos/entry/src/main/ets/host/HostPanel.ets)（共享本机）与 [AddressBookPanel.ets](../ohos/entry/src/main/ets/shared/AddressBookPanel.ets)（地址簿）间切换 | 真机宽窄窗布局、覆盖升级与角色切换体验 |
| 原生层 `ohos/entry/src/main/cpp/` | 单一 `libentry.so` 由 [entry.cpp](../ohos/entry/src/main/cpp/entry.cpp) 导出 `{ host, controller }`；[host_napi.cpp](../ohos/entry/src/main/cpp/host/host_napi.cpp) 与 [controller_napi.cpp](../ohos/entry/src/main/cpp/controller/controller_napi.cpp) 使用独立的 `napi_add_env_cleanup_hook` 上下文键（`&desktop` 与 `&running`），避免同一 `napi_env` 重复注册 `nullptr` 冲突 | 真机初始化、采屏/解码及退出清理 |
| 共享 Rust `core/` | 统一开启 `host,controller` 特性（仍兼容单特性构建）；`START_SESSION` 互斥锁串行化跨角色会话启动，使 `hm_begin` 与 `ctrl_connect` 互斥返回 `Busy` | 真机联调、原版 RustDesk 1.5.5、真实 `hbbs` 和 `hbbr` |
| 构建与签名 `tools/` | `Build-App.ps1` 与 `Sign-App.ps1` 输出并校验单份 `HMDesk-1.2.0-api23-x86_64-debug.hap`，链接统一 VP8 编解码静态库 | 授权真机安装与运行；双机验收需为另一台设备单独签名 |

## 角色互斥与窄窗约束

- **空闲切换**：仅当 `this.active === false` 且 `host.status().phase === 0 && controller.status().phase === 0` 时允许切换页面。进入连接、邀请或无人值守后隐藏顶部导航栏，并由原生侧 `START_SESSION` 保证双角色无法并发启动。
- **响应式导航**　`Index.ets` 在宽窗左侧显示「远程协助 / 无人值守 / 地址簿」。宽度低于 780 vp 时改用顶部标签，进入共享页后用「返回远程协助」返回。主控 `StreamBar()` 将「断开」固定在首行右侧，其余工具在第二行横向滚动。被控 `Header()` 位于滚动区外，结束操作保持可见。

## 升级与归档说明

- **覆盖升级**：1.2.0 沿用原被控端 `org.hmdesk.host` 标识及 `host-signing\` 调试证书，保留 `filesDir/host-v1.identity` 与 Preferences `host-addresses-v1`（新增设备书签 `bookmarks` 与无人值守 `controller-id`）。覆盖升级结果待真机确认。
- **旧独立主控端**：原 `org.hmdesk.controller`（`ctrl-addresses-v1`）位于不同应用沙箱，无法自动导入。升级后请重新保存设备书签，并在无人值守前将新显示的 九位数字主控 ID 告知机主。
- **历史归档**：旧版 1.0.1 双包工程、脚本及历史构建产物保留在本地 `.build/archive/split-1.0.1/` 中（Git 忽略）。

## 协同开发后如何对照

在仓库根目录使用 PowerShell 7.2 或更新版本。对照本次交付源码清单仅读取文件，不触发构建或测试。

```powershell
.\tools\Build-App.ps1 -StatusOnly -Reference .\out\HMDesk-1.2.0-sources.json
```

- [App-Inputs.ps1](../tools/App-Inputs.ps1) 按 `Host`、`Controller`、`Shared`、`Build` 和 `Tests` 分类报告新增、删除或修改的文件。共享改动需同时核对两种角色调用者；单端 ABI 改动需同步核对 ArkTS 声明、C++ 绑定、头文件和 Rust 导出。
- 源码清单（`format: 2`）记录 Rust 源码、协议、构建脚本及 `ohos/` 工程输入的原始 SHA-256（含测试源码），不包含证书、设备信息、绝对路径或应用数据。不同换行符也会导致摘要变化。
- 合并完成后运行 `.\tools\Build-App.ps1 -ToolHome 'E:\github\hmdesk\.local'`。若构建期间源码变化，先核对差异再重构建。默认清单 `.build\app.json` 记录未签名包与调试包的尺寸、SHA-256 和源码摘要。
- 本地的 `out\` 只存放单份可安装调试 HAP、`HMDesk-1.2.0-sources.json` 及 `SHA256SUMS`。`out\` 不入库。构建与签名详情见[构建说明](build.md)。
- 统一测试建议先覆盖[无人值守 U1 至 U11](acceptance.md#无人值守真机验收)，再按[主控端清单](controller-acceptance.md)和[逐次确认清单](acceptance.md#逐次确认真机优先项)回归。所有功能结果均以实际运行记录为准。
