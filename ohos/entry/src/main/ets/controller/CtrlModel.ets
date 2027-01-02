// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from '../shared/Language'
export enum CtrlPhase {
  Idle = 0,
  Connecting,
  Handshaking,
  Authenticating,
  WaitingApproval,
  Streaming,
  Ended,
  Failed
}

export enum CtrlField {
  PeerLabel = 0,
  ReceivedText
}

export const DECODERS: string[] = ['自动', '软件 H.264', '仅 VP8']
export const PHASES: string[] = [
  '未连接',
  '正在连接',
  '安全握手',
  '验证连接码',
  '等待对方同意',
  '已连接',
  '已结束',
  '连接失败'
]

// Matches hm_ctrl::RenderFallbackReason in surface_renderer.h. A UI-side
// timeout can also force compatibility mode without a native error code.
export function renderReason(code: number): string {
  switch (code) {
    case 1: return tr('无法绑定显示窗口')
    case 2: return tr('解码器无法直渲染')
    case 3: return tr('直渲染中断')
    case 4: return tr('显示窗口已断开')
    case 5: return tr('VP8 使用兼容模式')
    case 6: return tr('画面输出设置无效')
    default: return tr('直渲染未就绪')
  }
}

export function reason(code: number): string {
  const messages: string[] = [
    '会话已结束。',
    '请检查地址、端口、设备 ID 和公钥格式。',
    '已有会话正在运行或正在释放，请稍后再试。',
    'TCP 连接失败，请检查网络、防火墙或服务器端口。',
    '公钥格式无效，请填写完整的 Ed25519 Base64 公钥。',
    '会合服务器签名校验失败，已拒绝连接。',
    '远端设备身份签名不匹配，已拒绝连接。',
    '目标设备离线或 ID 不存在。',
    '中继服务拒绝了本次连接请求。',
    '安全握手失败，请确认对方支持 KX v1（拒绝降级为明文）。',
    '连接码错误或为空，请向对方确认当前一次性连接码。',
    '双方没有可用的共同视频编码，请尝试切换编码偏好。',
    '远端拒绝登录或仅接受桌面协助。',
    '远端长时间未响应，连接已断开。',
    '连接已断开。'
  ]
  return code >= 0 && code < messages.length ? tr(messages[code]) : tr('连接失败，请重试。')
}

export function codecLabel(codec: number, decoder: number): string {
  if (decoder === 1) { return tr('H.264 · 硬件解码') }
  if (decoder === 2) { return tr('H.264 · 软件解码') }
  if (decoder === 3) { return tr('VP8 · 软件解码') }
  if (codec === 264) { return 'H.264' }
  if (codec === 8) { return 'VP8' }
  return tr('等待首帧')
}
