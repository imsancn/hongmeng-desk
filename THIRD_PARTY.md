# 第三方来源

项目采用 [GNU Affero General Public License v3](LICENSE)。以下是本地实现引用的源文件和构建依赖。

| 本仓库内容 | 上游与说明 |
| --- | --- |
| [message.proto](core/upstream/message.proto) | [RustDesk](https://github.com/rustdesk/rustdesk) 的 `libs/base/protos/message.proto`，本机源树版本字段为 1.5.5 |
| [rendezvous.proto](core/upstream/rendezvous.proto) | [hbb_common](https://github.com/rustdesk/hbb_common) 的 `protos/rendezvous.proto` |
| [bytes_codec.rs](core/upstream/bytes_codec.rs) | [hbb_common](https://github.com/rustdesk/hbb_common) 的 `src/bytes_codec.rs`，用于 RustDesk 长度分帧 |
| [Rust 核心](core/src) 和 [被控适配](ohos/entry/src/main/cpp/host)、[主控适配](ohos/entry/src/main/cpp/controller) | 在 HMDesk 实验工程的协议、密码认证、编码和采集适配基础上重构。会话控制、授权和正式应用入口在本仓库维护 |
| VP8 编码与解码共用一份静态库 | [libvpx v1.16.0](https://chromium.googlesource.com/webm/libvpx/+/refs/tags/v1.16.0/)，请保留 [LICENSE](third_party/libvpx/LICENSE) 和 [PATENTS](third_party/libvpx/PATENTS) |
| Rust 组件 | 直接依赖及选项见 [Cargo.toml](core/Cargo.toml)，解析版本及校验和见 [Cargo.lock](core/Cargo.lock)。包含 protobuf、bytes、tokio-util、RustCrypto 相关库、ed25519-dalek、curve25519-dalek、base64、zeroize、subtle、ruzstd 等 |
| 平台与工具 | OpenHarmony API 23 SDK、系统 H.264 编解码器、ArkUI、Hvigor、Clang/LLVM。调试签名工具和 SDK 示例材料只在本地使用 |

上述三份协议与分帧源文件从本机 HMDesk 原型移入，逐一与本地 RustDesk 源树对应文件核对。为避免混淆不同时间的上游分支，记录导入时的原始 SHA-256。

```text
7017ed73671c1b2920a2858c77b2a554ad64bab17c82bf7d61823955f1140c4d  message.proto
f5fac24cd1167dc6018729672aace5ac7d2311b8a13555062cbaf161010a5448  rendezvous.proto
7c5fe622b8a6576f6b0a3ed016c89a2443f0256b87d9fea2ef15caf65cdc5a18  bytes_codec.rs
```

本仓库不包含 RustDesk 服务端可执行文件、RustDesk 主控安装包、SDK 私钥或物理设备配置。
