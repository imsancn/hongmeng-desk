# 被控端实现说明

## 代码入口

| 位置 | 责任 |
| --- | --- |
| [Index.ets](../ohos/entry/src/main/ets/pages/Index.ets)、[HostPanel.ets](../ohos/entry/src/main/ets/host/HostPanel.ets) 和 [HostModel.ets](../ohos/entry/src/main/ets/host/HostModel.ets) | 单包导航切换、邀请、接入审批、键鼠授权入口、剪贴板、诊断和错误提示 |
| [DeskStore.ets](../ohos/entry/src/main/ets/shared/DeskStore.ets) 和 [AddressBookPanel.ets](../ohos/entry/src/main/ets/shared/AddressBookPanel.ets) | 双角色共用的服务器配置、设备书签、联系人备注与脱敏记录 |
| [EntryAbility.ets](../ohos/entry/src/main/ets/entryability/EntryAbility.ets) | 后台切换和销毁时停止不应继续的会话 |
| [entry.cpp](../ohos/entry/src/main/cpp/entry.cpp)、[host_napi.cpp](../ohos/entry/src/main/cpp/host/host_napi.cpp)、[host.h](../ohos/entry/src/main/cpp/host/host.h) 及 [ffi.rs](../core/src/ffi.rs) | 统一 `libentry.so` 的 `host` N-API 绑定、C ABI、环境清理钩子（`&desktop` 唯一键）、当前会话和媒体线程边界 |
| [host.rs](../core/src/host.rs) | 状态、随机邀请、设备身份、队列限制、终态清理 |
| [unattended.rs](../core/src/unattended.rs)、[Unattended.ets](../ohos/entry/src/main/ets/host/Unattended.ets) | 本机预授权、截止时间、核对主控和应答、失败计数、重连与状态提示 |
| [screen_guard.h](../ohos/entry/src/main/cpp/host/screen_guard.h) | 订阅系统锁屏和熄屏事件，原生回调关闭授权 |
| [network.rs](../core/src/network.rs) 和 [transport.rs](../core/src/transport.rs) | IPv4 监听、会合注册、中继响应、RustDesk 分帧与超时 |
| [crypto.rs](../core/src/crypto.rs) 和 [protocol.rs](../core/src/protocol.rs) | KX v1、口令挑战应答、视频协商、权限与消息收发 |
| [capture.h](../ohos/entry/src/main/cpp/host/capture.h)、[capture_path.h](../ohos/entry/src/main/cpp/host/capture_path.h)、[display_surface.h](../ohos/entry/src/main/cpp/host/display_surface.h)、[pixels.h](../ohos/entry/src/main/cpp/host/pixels.h) | 主屏授权、采屏路径选择与回退、Surface/GPU 读回、4 路并行跨距 NV12/I420 转换 |
| [pacer.h](../ohos/entry/src/main/cpp/host/pacer.h)、[rate_state.h](../ohos/entry/src/main/cpp/host/rate_state.h)、[enc_watchdog.h](../ohos/entry/src/main/cpp/host/enc_watchdog.h)、[oh_h264_enc.h](../ohos/entry/src/main/cpp/host/oh_h264_enc.h) | 无漂移有理数帧节拍、采屏帧率提示状态机、编码卡死看门狗、AVCodec 首帧监控与释放 |
| [bitrate_ctrl.h](../ohos/entry/src/main/cpp/host/bitrate_ctrl.h)、[idle_throttle.h](../ohos/entry/src/main/cpp/host/idle_throttle.h) | 可选构建开关控制的滞回式码率自适应与静帧降采样节流（默认关闭，与无人值守零外发隔离） |
| [perf_obs.h](../ohos/entry/src/main/cpp/shared/perf_obs.h) 和 [perf.rs](../core/src/perf.rs) | `perf.v1` 214 有限桶 + 1 溢出桶零隐私性能直方图与双端 ABI 常量 |
| [input.rs](../core/src/input.rs)、[input.h](../ohos/entry/src/main/cpp/host/input.h) 和 [input_worker.h](../ohos/entry/src/main/cpp/host/input_worker.h) | RustDesk 到 OpenHarmony 键码映射、授权、输入队列、独立消费线程与按键释放 |
| [tests/native/](../tests/native/) | 10 组原生 C++ 测试，覆盖帧率状态机、节拍器、看门狗、跨距像素、Surface、自适应码率、输入线程与跨进程回环桥接 |

## 逐次确认时序

公钥直连支持[跨设备邀请卡](distributed-invite.md)。机主可在准备页手动选择系统可信设备，进入等待阶段后另行发送。卡片只传输私网端点、设备 ID、公钥和有效期。分布式拉起与本机手动粘贴共用同一套校验，连接码、身份验证、本机审批和采屏授权仍需分别完成。

1. **准备** 本地用户发起邀请。读主屏尺寸及方向，创建独立会话。直连只绑定指定的 RFC 1918 地址或回环 IPv4，端口 1024 至 65535，拒绝任意地址绑定。自建中继只访问用户填写的 hbbs 和 hbbr。
2. **等待** 监听或注册成功后开始 5 分钟倒计时。仅接收一个对端。更换连接码会使旧码失效并重置倒计时。接入后验证时间最多 60 秒，始终受原连接码截止时间约束。
3. **验证** 公钥直连和中继必须完成签名身份与 KX v1 交换，协商失败即关闭。双方使用不同方向的会话密钥。局域网兼容入口使用未加密的 RustDesk IP 直连。两种通道都执行口令挑战应答。拒绝非桌面请求和系统登录凭据。三次错误结束邀请。
4. **审批** 验证成功立即清除连接码并向主控发出等待同意提示。本机有 60 秒决定接受或拒绝。离开前台时，尚未获本机审批的邀请结束。
5. **系统授权** 用户同意后才创建采屏对象，系统确认和启动总时限 60 秒。收到系统开始回调、编码器交付所协商格式的首个关键帧后，才发送桌面资料与画面。系统开始后 6 秒仍未发送首帧则停止。
6. **共享** 切换到其他应用可以继续共享主屏。单次最长 30 分钟。网络线程每 5 秒发送延迟探测，连续 30 秒无响应、主屏改变、系统停止、隐私场景、用户关闭窗口等情况结束会话。会话在 Rust 侧先撤销授权、清空队列、关闭套接字，媒体线程再释放按键、采屏和编码资源。上一轮释放完成前拒绝新邀请。

## 无人值守时序

操作方法见[无人值守说明](unattended.md)。本机使用不同的状态路径，远端协议消息没有准备、开启或续期接口。

| 阶段 | 可以进行的操作 | 边界 |
| --- | --- | --- |
| `Setup` | 校验连接配置、主控 ID 和时长（1 至 10080 分钟或永久有效 -1），生成 6 位数字访问码 | 最多 5 分钟，无采屏、监听、注册或 DNS 请求。切入后台取消准备 |
| `Arming` | 配置通过后直接申请采屏，丢弃探测关键帧，准备期间不展示访问码 | 等待系统开始回调和当前编码器关键帧，限时 60 秒。没有画面进入网络队列 |
| `Ready` | 自动申请一次剪贴板权限，可拒绝或重试。默认只读，键鼠另行申请。机主核对后手动开启 | 最多 2 分钟。系统状态与界面不一致时须重新确认 |
| `Registering → Waiting` | 展示可复制的本轮访问码，启动原期限倒计时后监听指定私网地址或注册自建服务器，单一主控接入 | 使用单调时钟和系统时间中更短的剩余期限。待机请求降低采屏帧率，忽略编码输出和 VP8 像素读回 |
| `Authenticating → Capturing → Sharing` | 每次接入验证随机挑战和主控 ID，申请新的关键帧。公钥直连与自建中继还须完成 KX v1，已确认的局域网直连未加密 | 画面只在授权有效时提交。首帧发送后按本机权限上限、当前系统授权和远端限制决定是否操作。双方同意后可交换剪贴板文本 |
| `Reconnecting` | 清队列，关连接，释放按键和鼠标按钮，重新监听或注册 | 同一轮继续用原截止时间和累计失败次数。已共享后等待 1 秒，连续接入失败按 2/4/8/16/32 秒退避，最长 32 秒，第 8 次停止 |

系统随机生成 6 位数字访问码，每位取 0 至 9，保留前导零。校验材料与口令等价，需要同等保护。Rust 用 `Zeroizing` 管理这些字段，结束时清除。每次握手都生成新的挑战，要求对方给出与本轮访问码和本次挑战相符的应答。ID 或应答错误统一返回普通失败提示，单连接最多 3 次，整轮累计 5 次关闭。首个空口令探测只返回输入密码提示。系统仅接受桌面请求，不接受系统登录信息。

原生层使用 [OpenHarmony 采屏接口](https://github.com/openharmony/docs/blob/master/zh-cn/application-dev/reference/apis-media-kit/capi-native-avscreen-capture-h.md) 和 [输入授权接口](https://github.com/openharmony/docs/blob/master/zh-cn/application-dev/reference/apis-input-kit/capi-oh-input-manager-h.md)。开始无人值守前通过 [公共事件接口](https://github.com/openharmony/docs/blob/master/zh-cn/application-dev/reference/apis-basic-services-kit/capi-oh-commonevent-h.md) 订阅锁屏和熄屏。系统组件缺失或订阅失败时不开放无人值守。锁屏、熄屏、私密场景、系统结束采屏、主屏变化、机主取消或到期会撤销整轮授权。程序不请求改变系统自动息屏策略，不尝试保持锁屏下的访问。

## 中继与信任边界

会合流程按 [rustdesk-server 的 hbbs 实现](https://github.com/rustdesk/rustdesk-server/blob/1.1.16/src/rendezvous_server.rs) 和 [hbbr 实现](https://github.com/rustdesk/rustdesk-server/blob/1.1.16/src/relay_server.rs) 对接。使用连接到指定 hbbs 地址的 UDP 套接字发送 `RegisterPk`、`RegisterPeer` 与心跳，处理 `PunchHole`、`FetchLocalAddr` 或安全的 `RequestRelay`。通过 TCP 返回 `RelayResponse`，再使用相同 UUID 加入用户配置的 hbbr。即使收到打洞请求，也选择中继传输。

主控负责用可信服务器公钥校验设备签名身份，公钥直连由主控直接核对本机设备公钥。被控端校验服务器公钥格式并用于中继接入。UDP 注册自身不提供经过签名的服务器身份保证。对方的名称和 ID 为自报字段，地址簿仅匹配备注。不能把签名设备身份、加密传输或本机备注当作操作者身份的证明。

## 媒体与交互

- H.264 路径将系统屏幕采集输出的原始画面直接送入 `OH_VideoEncoder_GetSurface` 提供的 Surface。优先选用 `OMX.kaihong.video_encoder.avc`，打开失败时尝试软件 AVC。零拷贝指原始画面路径。压缩码流仍需进入有界队列、序列化及按会话模式加密。
- VP8 路径通过 [NativeImage 和 EGL](../ohos/entry/src/main/cpp/host/display_surface.h) 读取 RGBA，转为 I420 后交给 libvpx 软件编码。两条路径均使用系统采屏与用户授权，不混用数据回调和手工取帧。
- 视频队列最多两帧，单帧上限 8 MiB。队列溢出或主控要求刷新时清空旧帧并请求关键帧，在下一关键帧前跳过依赖旧帧的画面。统计为编码后的视频负载，不含协议开销。
- 会话向主控声明 Linux 键盘布局，按 X11 键位和 OpenHarmony 键码映射。键鼠须已发送首帧、本机主动申请且系统报告 `AUTHORIZED`。授权和撤权消息与 `PeerInfo` 显示信息一起发送，静止画面也能切换光标。每次授权时通过 `CursorData` 发送一次固定的箭头形状，Windows RustDesk 在本地绘制，移动时无需等待坐标或视频回传。箭头不随远端控件改变形状。
- 可控制时默认从采屏中隐藏开鸿指针。主控明确要求显示远程光标时，或系统无法隐藏光标时，视频中可能同时出现远端位置。只读时由画面显示开鸿指针。
- 每轮采屏首次申请键鼠时启动一个输入线程。队列从空变为非空就唤醒该线程，采屏检查和编码器重建无需占用它。线程创建失败时回退到采屏监控线程。输入队列上限 128 件，只合并尚未取出、按键状态相同的相邻移动，保留最新坐标，不定时攒批。按下、松开、滚轮和键盘事件保持顺序。系统撤销、断开或队列溢出后释放按住的按钮和键，清空队列，回到只读。
- 服务端下发的键鼠与剪贴板禁用策略优先。主控会话选项也能关闭这些功能。外部选项不能代替本机授权。对于不支持的控制消息，不调用系统命令或系统管理接口。
- 仅收发文本剪贴板，保留一条待发送和一条最近收到的消息。接收支持普通文本和单帧 Zstandard 压缩文本，使用 [ruzstd 的窗口限制接口](https://docs.rs/ruzstd/0.9.1/ruzstd/decoding/struct.StreamingDecoder.html) 并限制输出长度。关闭交换或结束会话清除应用暂存内容。用户已经复制到系统剪贴板的内容由系统管理。通过验证后的会话对超过 128 KiB 控制帧上限的帧（例如 RustDesk 主控同步的截图图像剪贴板）只做丢弃排空，不按声明长度分配整帧缓冲，也不因此关闭连接；握手与登录阶段仍执行 128 KiB 严格上限。

## 存储与发布

设备身份仅在使用加密模式时写入应用私有目录的 `host-v1.identity`，以独占创建方式写入 52 字节随机记录，包含签名种子、注册 UUID 和 ID 派生材料。记录损坏时停止操作，避免悄悄替换身份。普通直连不持久化设备身份。

统一应用共用 Preferences `host-addresses-v1`：保留原被控端联系人备注、服务器配置及 `access-history`（最近 16 条带时间和脱敏主控 ID 的状态变化，界面暂停或异常退出可能遗漏记录），并同时保存主控角色的设备书签（最多 40 条）与按需生成的 `controller-id`。应用不保存连接码、访问码、校验材料、会话密钥、自动信任列表、画面或剪贴板历史。系统版本决定采屏、输入授权及后台调度的实际可用性，须按[统一验收清单](acceptance.md)记录。
