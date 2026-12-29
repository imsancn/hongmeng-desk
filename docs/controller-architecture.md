# 主控端实现说明

在 HMDesk 1.0.2 单包（`org.hmdesk.host`，OpenHarmony API 23、`x86_64`）中，主控角色作为 `libentry.so` 的 `exports.controller` 子模块与被控角色打包在同一应用内，复用同一份 [core/](../core/) 协议与加密库，并通过导航与原生互斥锁隔离两个运行角色。

## 角色边界与隔离

- 应用清单仅声明 `ohos.permission.INTERNET`。
- `controller_napi.cpp` 不调用屏幕采集或系统输入注入接口；H.264 系统解码器通过 `dlopen` 动态加载 `libnative_media_{core,codecbase,vdec}.so`。
- `entry.cpp` 在同一 `napi_env` 中分别为 `host` 与 `controller` 绑定独立清理钩子键（`&desktop` 与 `&running`）。
- 界面层 [Index.ets](../ohos/entry/src/main/ets/pages/Index.ets) 仅在双端原生 `phase === 0` 时允许切换页面，Rust 侧 `START_SESSION` 互斥锁保证 `hm_begin` 与 `ctrl_connect` 无法并发运行。此外，[core/Cargo.toml](../core/Cargo.toml) 仍保留 `--no-default-features --features controller` 独立特性构建能力。

## 代码入口

| 位置 | 责任 |
| --- | --- |
| [Index.ets](../ohos/entry/src/main/ets/pages/Index.ets)、[ControllerPanel.ets](../ohos/entry/src/main/ets/controller/ControllerPanel.ets) 与 [CtrlModel.ets](../ohos/entry/src/main/ets/controller/CtrlModel.ets) | 单包导航、三模式连接表单、等比缩放视口坐标映射、控制栏（窄窗固定「断开」）、剪贴板/快捷输入/诊断抽屉 |
| [DeskStore.ets](../ohos/entry/src/main/ets/shared/DeskStore.ets) 与 [AddressBookPanel.ets](../ohos/entry/src/main/ets/shared/AddressBookPanel.ets) | 共用 Preferences `host-addresses-v1` 的服务器配置、设备书签与主控 ID 存储 |
| [InputMap.ets](../ohos/entry/src/main/ets/controller/InputMap.ets) | OpenHarmony API 23 键码、修饰键与鼠标按钮到 RustDesk 1.5.5 枚举映射 |
| [EntryAbility.ets](../ohos/entry/src/main/ets/entryability/EntryAbility.ets) | 窗口销毁/应用退出时断开会话并释放解码线程 |
| [entry.cpp](../ohos/entry/src/main/cpp/entry.cpp)、[controller_napi.cpp](../ohos/entry/src/main/cpp/controller/controller_napi.cpp) 与 [ctrl.h](../ohos/entry/src/main/cpp/controller/ctrl.h) | 统一 `libentry.so` 的 `controller` N-API 绑定、解码线程、帧缓冲发布与资源回收 |
| [oh_h264_dec.h](../ohos/entry/src/main/cpp/controller/oh_h264_dec.h) 与 [yuv_rgba.h](../ohos/entry/src/main/cpp/controller/yuv_rgba.h) | 动态 `OH_AVCodec` H.264 硬/软解、自动回退、UHD 630 兼容性处理及 YUV→RGBA 转换 |
| [controller.rs](../core/src/controller.rs) 与 [ctrl_ffi.rs](../core/src/ctrl_ffi.rs) | 三种连接模式、KX v1 握手、单通道分帧、双向剪贴板、权限同步、RTT 探测与 C ABI |
| [transport.rs](../core/src/transport.rs) | 主被控共用的分帧通道、受限 `ruzstd` 文本解码、端点校验与 UUID v4 生成 |

## 三种连接模式与安全边界

| 模式 | 入口参数 | 加密与校验 |
| --- | --- | --- |
| 局域网直连 (`method=0`) | IPv4 + 端口（默认 `21118`）+ 一次性连接码/密码 | **未加密**，需用户勾选确认可信隔离网；剪贴板强制禁用。兼容原版 Windows RustDesk 1.5.5 IP 直连 |
| 公钥直连 (`method=1`) | IPv4 + 端口 + 设备 ID + 设备 Ed25519 公钥 + 连接码 | 强制等待 `SignedId`，严格验签且要求 `id` 匹配与 `kx_version >= 1`，fail-closed，无明文降级 |
| 自建中继 (`method=2`) | `hbbs`（默认 `:21116`）+ 可选 `hbbr`（默认 `:21117`）+ 服务器公钥 + 设备 ID + 连接码 | 始终直连本机配置的 `hbbr`（忽略对端回报地址）。兼容 `hbbs 1.1.16` 两种应答（直接含 `uuid` 的 `RelayResponse`，以及 `PunchHoleResponse` → `RequestRelay`）。验证服务器与设备双签名，强制 KX v1 |

- **单通道分帧**：握手、口令挑战应答与正式会话复用同一个 `transport::Channel`，避免 TCP 粘包丢失握手后的首帧密文。
- **密码清零**：`LoginRequest` 发出后立即对明文密码执行 `zeroize()`；会话结束或关闭剪贴板时立即清空暂存文本。
- **剪贴板** 仅逐次确认的加密会话支持。由主控先允许，被控端再手动开启，双方均同意后可发送 UTF-8 纯文本。上限 8 KiB，接收单帧 `zstd` 压缩文本时限制解压窗口 128 KiB 与输出 8 KiB。不自动读取或改写系统剪贴板。
- **本地存储** 共用 Preferences `host-addresses-v1`，保存手动添加的服务器配置（最多 12 组）、设备书签（最多 40 条）及用户选择无人值守后生成的主控 ID。不保存密码、访问码、会话密钥或剪贴板历史。

## 连接无人值守被控端

公钥直连或自建中继可以在页面中勾选「连接已授权的无人值守设备」。首次选择时，`AddressBook.controllerId` 随机生成并保存带 `ctrl-` 前缀的本机标识。每次连接经 `ctrl_connect` 传给 `CtrlSession::connect_as`，用于 RustDesk `LoginRequest.my_id` 字段。设备 ID 仍用于对端签名校验。默认的逐次确认连接继续独立生成临时主控 ID。切换连接模式或使用其他书签会清空输入框中的口令。

主控 ID 是自报的筛选字段。持久化 ID 不提供认证能力，不能凭 ID 免密进入。每次连接仍需通过加密握手和 20 位访问码挑战。无人值守时键鼠权限从禁用开始，主控等待被控端明确开放。手动切为只读会让被控端收回本轮预授权。主控端和被控端均禁用剪贴板通道。详见[使用步骤](unattended.md)。

## 视频解码策略

- **解码偏好**：`自动`（优先硬件 `OMX.kaihong.video_decoder.avc`，打开失败或 ≥4 包且 ≥800 ms 无输出时自动回退软件 `OH.Media.Codec.Decoder.Video.AVC` 并请求关键帧）、`软件 H.264`、`仅 VP8`（静态链接 `libvpx` 1.16.0 统一编解码库）。
- **UHD 630 适配**：`onStreamChanged` 返回 `height=0` 时保留配置高度；解码输出宽高相对远端逻辑宽高存在 ≤64 px 对齐填充时按逻辑宽高裁剪显示；远端分辨率变化时重建解码器并请求关键帧。
- **渲染与坐标**：1080p 及以下保持全分辨率渲染，高于 1080p（如 4K）执行 2× 降采样以提升预览流畅度；鼠标坐标始终基于 `ImageFit.Contain` 实际绘制矩形映射回远端逻辑像素，黑边区域点击会被忽略。
