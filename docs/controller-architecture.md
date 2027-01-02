# 主控端实现说明

在 OHDesk 1.2.0 单包（`org.hmdesk.host`，OpenHarmony API 23、`x86_64`）中，主控角色作为 `libentry.so` 的 `exports.controller` 子模块与被控角色打包在同一应用内，复用同一份 [core/](../core/) 协议与加密库，并通过导航与原生互斥锁隔离两个运行角色。

## 角色边界与隔离

- 当前统一包声明 `INTERNET`、`READ_PASTEBOARD`、`CUSTOM_SCREEN_RECORDING` 和 `DISTRIBUTED_DATASYNC`。主控接收邀请卡或手动连接时不会主动申请分布式权限。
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
| [InviteInbox.ets](../ohos/entry/src/main/ets/shared/InviteInbox.ets) 与 [InviteReview.ets](../ohos/entry/src/main/ets/controller/InviteReview.ets) | 处理单张限时邀请，校验已收藏的设备公钥，由用户决定是否填入 |
| [DisplayLoop.ets](../ohos/entry/src/main/ets/controller/DisplayLoop.ets) 与 [yuv_sse2.h](../ohos/entry/src/main/cpp/controller/yuv_sse2.h) | 将界面取帧和会话轮询分开，使用显示时钟与 x86_64 向量化预览转换。详见[刷新策略和验证](distributed-invite.md#画面刷新) |
| [entry.cpp](../ohos/entry/src/main/cpp/entry.cpp)、[controller_napi.cpp](../ohos/entry/src/main/cpp/controller/controller_napi.cpp) 与 [ctrl.h](../ohos/entry/src/main/cpp/controller/ctrl.h) | 统一 `libentry.so` 的 `controller` N-API 绑定、解码线程、帧缓冲发布与资源回收 |
| [oh_h264_dec.h](../ohos/entry/src/main/cpp/controller/oh_h264_dec.h)、[yuv_rgba.h](../ohos/entry/src/main/cpp/controller/yuv_rgba.h) | 动态 `OH_AVCodec` H.264 硬/软解、自动回退、UHD 630 兼容性处理及 YUV→RGBA 转换 |
| [frame_snapshot.h](../ohos/entry/src/main/cpp/controller/frame_snapshot.h)、[surface_renderer.h](../ohos/entry/src/main/cpp/controller/surface_renderer.h) | 有界 3 槽不可变帧快照池；可选 `XComponent` Surface 直渲染与共享视口矩形计算 |
| [perf_obs.h](../ohos/entry/src/main/cpp/shared/perf_obs.h) 和 [perf.rs](../core/src/perf.rs) | `perf.v1` 214 有限桶 + 1 溢出桶零隐私性能直方图与双端 ABI 常量 |
| [controller.rs](../core/src/controller.rs) 与 [ctrl_ffi.rs](../core/src/ctrl_ffi.rs) | 三种连接模式、KX v1 握手、单通道分帧、双向剪贴板、权限同步、RTT 探测与 C ABI |
| [transport.rs](../core/src/transport.rs) | 主被控共用的分帧通道、受限 `ruzstd` 文本解码、端点校验与 UUID v4 生成 |
| [tests/native/](../tests/native/) | 主控侧帧快照（`test_t04_snapshot.cpp`）、Surface 渲染（`test_t07_surface_render.cpp`）与跨进程桥接测试 |

## 三种连接模式与安全边界

| 模式 | 入口参数 | 加密与校验 |
| --- | --- | --- |
| 局域网直连 (`method=0`) | IPv4 + 端口（默认 `21118`）+ 一次性连接码/密码 | **未加密**，需用户勾选确认可信隔离网。剪贴板默认关闭。兼容原版 Windows RustDesk 1.5.5 IP 直连 |
| 公钥直连 (`method=1`) | IPv4 + 端口 + 设备 ID + 设备 Ed25519 公钥 + 连接码 | 强制等待 `SignedId`，严格验签且要求 `id` 匹配与 `kx_version >= 1`，fail-closed，无明文降级 |
| 自建中继 (`method=2`) | `hbbs`（默认 `:21116`）+ 可选 `hbbr`（默认 `:21117`）+ 服务器公钥 + 设备 ID + 连接码 | 始终直连本机配置的 `hbbr`（忽略对端回报地址）。兼容 `hbbs 1.1.16` 两种应答（直接含 `uuid` 的 `RelayResponse`，以及 `PunchHoleResponse` → `RequestRelay`）。验证服务器与设备双签名，强制 KX v1 |

- **单通道分帧**：握手、口令挑战应答与正式会话复用同一个 `transport::Channel`，避免 TCP 粘包丢失握手后的首帧密文。
- **密码清零**：`LoginRequest` 发出后立即对明文密码执行 `zeroize()`；会话结束或关闭剪贴板时立即清空暂存文本。
- **剪贴板** 逐次确认和无人值守均支持。双方同意后可发送 UTF-8 纯文本。上限 8 KiB，接收单帧 `zstd` 压缩文本时限制解压窗口 128 KiB 与输出 8 KiB。点击「粘贴」手动发送，收到的文本自动写入本机剪贴板。加密会话可在系统授权后按次打开自动发送。
- **本地存储** 共用 Preferences `host-addresses-v1`，保存手动添加的服务器配置（最多 12 组）、设备书签（最多 40 条）及用户选择无人值守后生成的主控 ID。不保存密码、访问码、会话密钥或剪贴板历史。

## 连接无人值守被控端

首次进入「无人值守」的「连接值守设备」时，`AddressBook.controllerId` 生成并保存九位数字主控 ID。旧版 `ctrl-` 标识在首次使用时转换为稳定的数字 ID。界面每三位分组，复制和连接均使用连续数字。每次连接经 `ctrl_connect` 传给 `CtrlSession::connect_as`，用于 RustDesk `LoginRequest.my_id` 字段。加密连接另用设备 ID 校验对端签名。「远程协助」使用临时主控 ID。切换连接模式或使用其他书签会清空输入框中的口令。

主控 ID 是自报的筛选字段。每次连接都须验证本轮 6 位访问码。公钥直连和自建中继还须完成加密握手。局域网直连须手动确认可信网络，画面、键鼠和剪贴板数据未加密。无人值守时键鼠权限从禁用开始，主控等待被控端明确开放。选择「仅观看」会让被控端收回本轮键鼠预授权。文本交换和自动发送分开授权，自动发送仅限本次加密连接。详见[使用步骤](unattended.md)。

## 视频解码策略

- **解码偏好**。「自动」优先尝试 `OMX.kaihong.video_decoder.avc`，打开失败则尝试 `OH.Media.Codec.Decoder.Video.AVC`。也可指定「软件 H.264」或「仅 VP8」。VP8 使用静态链接的 `libvpx` 1.16.0。
- [首帧恢复](../ohos/entry/src/main/cpp/controller/decoder_startup.h)按成功提交至解码器的包数和单调时间判断。前台等待首帧满 300 ms 且只收到 1 至 3 包时，每次打开解码器最多额外请求一次关键帧。静止桌面无需等待鼠标移动。已有输出后不再触发这项检查。
- 首个带关键帧标记的包及后续包合计达到 8 包，且距该关键帧至少 350 ms 仍无输出时，兼容模式的自动硬解切到软解并请求关键帧。优先直渲染保留 800 ms 等待时间。低帧率时，首个关键帧后 800 ms 仍无输出也可切换。无关键帧标记的码流沿用 4 包、800 ms 条件。窗口隐藏时暂停首帧探测，解码器报错仍可触发回退。
- `ctrl_wait_video` 收包或断开即唤醒。前台只有最近 100 ms 内收到数据、且正在等待解码缓冲输出时才用 1 ms 等待。静止 500 ms 后等待上限为 32 ms，后台为 50 ms。此等待与 ArkUI 的状态轮询独立。
- 返回前台或手动刷新时，已出图的 H.264 解码器记录请求后第一个输入包的本地时间戳。部分解码器会先输出缓存的上一帧。如果 300 ms 内既没有更新的输入，也没有达到目标时间戳的输出，主控至多再请求一次关键帧。窗口再次隐藏或解码器重建后清除检查状态。VP8 无需此处理。
- **UHD 630 适配**：`onStreamChanged` 返回 `height=0` 时保留配置高度；解码输出宽高相对远端逻辑宽高存在 ≤64 px 对齐填充时按逻辑宽高裁剪显示；远端分辨率变化时重建解码器并请求关键帧。
- **渲染与坐标**：1080p 及以下保持全分辨率渲染，高于 1080p（如 4K）执行 2× 降采样以提升预览流畅度；鼠标坐标始终基于 `ImageFit.Contain` 实际绘制矩形映射回远端逻辑像素，黑边区域点击会被忽略。
