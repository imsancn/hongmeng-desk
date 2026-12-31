# OHDesk 1.2.0 正式版说明

| 项目 | 信息 |
| --- | --- |
| 应用名称 | 开鸿无界（OHDesk） |
| 口号 | 天下青山都一样，不负人间不负卿。 |
| 版本号 / Version Code | `1.2.0` / `10200` |
| 构建日期 | 在「设置 → 关于」标签页中查看，按北京时间记录，与该包清单的 `buildDate` 一致 |
| 应用包名 | `org.hmdesk.host`（统一单包，含主控与被控双角色） |
| 目标平台 | KaihongOS 6.1 物理 PC（OpenHarmony API 23，`x86_64`） |
| 权限声明 | `ohos.permission.INTERNET` 和 `ohos.permission.READ_PASTEBOARD` |
| 协议兼容 | RustDesk 1.5.5 桌面协议 · 自建 `hbbs / hbbr` 1.1.16 |
| 开源许可 | `AGPL-3.0-only` |
| 交付形态 | `HMDesk-1.2.0-api23-x86_64-debug.hap`（本地 `out\`，不入库） |

> 正式版文档反映当前仓库已合入的架构与功能实现。物理 PC 真机回归、Windows RustDesk 1.5.5 互通、自建中继及 1080p 连续性能数据仍以[统一验收清单](acceptance.md)与[主控端验收清单](controller-acceptance.md)的实际记录为准。

---

## 版本演进：1.2.25 更新内容

1. **权限流程简化与集中管理**：新增 `HostPermissions.ets`，统一处理屏幕录制与剪贴板权限的状态检查、系统授权入口和单一主控的剪贴板同步偏好；`module.json5` 声明 `ohos.permission.CUSTOM_SCREEN_RECORDING`。
2. **无人值守开启流程调整**：先申请屏幕权限，授权成功后自动申请剪贴板权限，开启值守后可随时查看和复制本轮 6 位访问码。
3. **本机 ID 展示与复制**：首页顶部展示九位数字本机 ID，支持一键复制。
4. **大剪贴板帧容错**：主机认证通过后跳过超大帧，避免图片等大剪贴板内容导致会话断开；握手与登录阶段仍保持严格帧长限制。
5. **版本发布自动化**：推送 `v*` 标签时由 GitHub Actions 自动校验、运行 Rust 核心测试并发布附带更新内容的 GitHub Release。

---

## 版本演进：1.2.0 更新内容

1. **局域网直连双向剪贴板**：三种连接方式（含局域网直连逐次确认与无人值守）均支持手动双向 UTF-8 纯文本剪贴板（上限 8 KiB）。局域网兼容直连仅支持手动发送。加密会话可按次授权自动发送，收到的文本会自动写入系统剪贴板。
2. **无人值守自定义时长**：授权时长调整为 **1 小时（默认）/ 1 天 / 永久有效 / 自定义**（支持 `1 分钟` 至 `7 天`，可按分钟、小时或天设置）。
3. **统一 6 位数字连接码与访问码**：逐次确认连接码与无人值守访问码统一为系统随机生成的 **6 位纯数字**（3+3 分组展示，输入免空格）。
4. **设置页重构与「关于」标签页**：设置页改为标题 + 水平标签（常规 / 安全 / 使用指南 / 关于）+ 卡片式设置行；「关于」不再使用弹窗，直接作为设置页标签展示软件说明、口号、版本与构建信息、脱敏「复制版本信息」及 RustDesk 英文原句引语（Made with heart in this chaotic world! — RustDesk）。

---

## 版本演进：1.1.0 更新内容

1. **「关于开鸿无界」与构建日期展示**：新增宽/窄窗统一「关于」入口，展示版本、Git 提交号、按北京时间注入的 `BUILD_DATE`、包名、构建类型与目标 API，并提供使用指南与脱敏「复制版本信息」。
2. **无人值守体验与选项扩展**：
   - 访问码调整为系统随机 **6 位**（3+3 分组展示，输入免空格），进入采屏前明文立即清零。
   - 授权时长新增 **24 小时 / 7 天 / 永久有效**（永久有效仅取消时间上限，锁屏、熄屏、退出或手动结束仍立即失效）。
   - 公钥直连与自建中继的无人值守加密会话支持手动双向纯文本剪贴板（默认关闭，上限 8 KiB）。
3. **构建与校验增强**：`Build-App.ps1` 与 `hvigorfile.ts` 自动按北京时间生成并写入 `BUILD_DATE`，`App-Inputs.ps1` 与 `Sign-App.ps1` 在打包和签名阶段核对设置/关于组件与 `buildDate`。

---

## 版本演进：从 1.0.1 双包到 1.0.2 统一版

OHDesk 1.0.2 完成了双包合一、交互重构、原生媒体流水线加固、无人值守模式增强以及观测/测试体系建设：

1. **统一入口与共享库**：合并 `org.hmdesk.host` 与 `org.hmdesk.controller` 为单个 `EntryAbility`、单个 `libentry.so` 与统一 `libvpx 1.16.0`（VP8 编解码）静态库；通过 `START_SESSION` 原生互斥锁与独立 `napi_add_env_cleanup_hook` 上下文键确保双角色严格隔离。
2. **响应式桌面 UI 与图标套件**：宽窗（`≥ 780 vp`）左侧导航、窄窗（`< 780 vp`）顶部标签，兼容矮屏与超矮屏；首页默认「远程协助」支持自动识别 IP/设备 ID，并提供一键「共享本机」；配套 API 23 分层应用图标与 16 枚线性功能图标（见 [preview.png](design/icons/preview.png)）。
3. **媒体与渲染链路重构（默认启用项）**：
   - 新增 `capture_path.h`：统一管理多采屏路径选择、回退原因与 Surface 进度监控。
   - 新增 `pacer.h`：无漂移有理数帧节拍器，防止空唤醒推进与补帧突发。
   - 新增 `rate_state.h`：采屏帧率提示状态机，按 OpenHarmony 错误码分级退避。
   - 新增 `enc_watchdog.h`：编码卡死看门狗，覆盖启动无输出、无输入槽与运行态停滞，静默场景不误报。
   - 升级 `pixels.h`：默认 **4 路并行 NV12** 转换（`HMDESK_NV12_WAYS=4`），补齐跨距（stride）与目标缓冲区边界校验。
   - 新增 `frame_snapshot.h`：主控端有界 3 槽不可变帧快照池，降低解码与 UI 提交耦合。
   - 升级 `oh_h264_dec.h`：适配 Intel UHD 630 `height=0` 与对齐裁剪，强化 HW→SW 自动回退。
   - 新增 `perf_obs.h` 与 `core/src/perf.rs`：默认启用 `perf.v1` 结构化观测（214 个有限桶 + 1 个溢出桶），零隐私字段。
4. **候选优化路径开关（默认关闭，按需构建验证）**：
   - 通过 `tools/Build-App.ps1` 提供 `-CapturePath`（`AutoCpu` / `GlReadback` / `EncoderSurface` / `GpuBlit`）、`-GpuBlitSwapRb`、`-RenderPath`（`PixelMap` / `DecoderSurface`）、`-DecLowLatency`、`-AdaptBitrate`（`bitrate_ctrl.h`）、`-IdleThrottle`（`idle_throttle.h`）与 `-QueueAgePolicy`（Cargo 特性）。
   - 详见[构建说明](build.md#媒体与性能构建开关)。
5. **无人值守能力增强**：
   - 访问码调整为系统随机 **6 位**（3+3 分组展示，输入免空格），进入采屏前明文立即清零。
   - 在 **公钥直连** 与 **自建中继**（均强制 `KX v1`）基础上，新增经机主显式勾选可信局域网确认的 **局域网直连** 无人值守模式，方便与原版 Windows RustDesk 直接输入 `IP:端口` + 6 位访问码互通。
   - 保留硬性护栏：默认只读、禁剪贴板、30 分钟 / 2 小时 / 8 小时有限租期、锁屏/熄屏/隐私场景自动撤销、累计 5 次验证失败熔断、最近 16 条脱敏审计记录。
6. **测试与工程可复现性**：
   - 扩展 Rust 核心测试（协议、加密、会话、主控、无人值守、双角色互斥）。
   - 新增 `tests/native/` 下 **9 组原生 C++ 测试**，覆盖状态机、节拍器、快照池、编码看门狗、跨距像素转换、被控/主控 Surface、码率自适应与跨进程 TCP 桥接。
   - `Build-App.ps1` 记录 `format: 2` 源码输入摘要与构建开关 `buildOptions`，兼容 Windows PowerShell 5.1 与 PowerShell 7.2+。

---

## 核心优势回顾

- **原生 API 23 架构**：不依赖桌面端移植或提权常驻服务，声明 `ohos.permission.INTERNET` 和 `ohos.permission.READ_PASTEBOARD`。
- **严格 Fail-Closed 安全模型**：加密模式无明文回退，`Zeroizing` 管理敏感校验材料，受限 `ruzstd` 解压。
- **开放生态互通**：直接兼容 RustDesk 1.5.5 与自建 `hbbs/hbbr`，无厂商云绑定或商业限速。
- **可控的无人值守**：以限时授权、本轮随机码与系统事件撤权取代长期固定密码。

详见 `README.md` 中的[与其他同类远程桌面软件的对比与优势](../README.md#与其他同类远程桌面软件的对比与优势)。

---

## 升级说明

- **从 `org.hmdesk.host` 1.0.0 / 1.0.1 覆盖升级**：包名与调试签名证书保持一致，保留 `host-v1.identity` 与 Preferences `host-addresses-v1`（新增设备书签与主控 ID）。请勿卸载或清除数据。
- **从独立 `org.hmdesk.controller` 1.0.1 迁移**：不同沙箱无法自动迁移书签与旧主控 ID，请在统一应用「地址簿」重新保存设备，并向无人值守机主提供新的 `ctrl-` 主控 ID。

---

## 已知边界与待完成项

- 单主屏、同时只接待一个主控；主屏尺寸、方向或显示器变化会结束共享。
- 暂不支持文件传输、音频/语音、远程终端与端口转发。
- 无人值守不修改系统自动息屏/锁屏策略，不开机自启，不恢复重启前的授权。
- API 23 本机 Hvigor 校验器当前沿用 `default` 与 `2in1` 作为 `deviceTypes`，物理 PC 安装兼容性按验收清单确认。
- 尚未经过物理 ARM64 板卡验证。

---

## 相关文档

- [项目首页与对比说明](../README.md)
- [构建与本机调试签名](build.md)
- [单包架构与协同开发](integration.md)
- [被控端实现说明](architecture.md) · [主控端实现说明](controller-architecture.md)
- [无人值守使用说明](unattended.md)
- [统一验收清单](acceptance.md) · [主控端集中验收清单](controller-acceptance.md)
