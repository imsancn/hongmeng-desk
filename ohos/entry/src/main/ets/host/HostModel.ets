// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from '../shared/Language'
export enum Phase {
  Idle = 0, Registering, Waiting, Authenticating, Pending, Capturing, Sharing, Ended, Failed,
  Setup, Arming, Ready, Reconnecting
}

export enum Field { Password = 0, DeviceId, Peer, PublicKey, ReceivedText, PeerId }
export const ENCODERS: string[] = ['自动', '软件 H.264', '仅 VP8']
export const PHASES: string[] = ['未开启', '正在准备', '等待连接', '验证连接码', '待你确认', '等待采屏', '共享中',
  '已结束', '连接失败', '核对访问码', '采屏授权', '待本机开启', '重连等待']

export function timeLeft(seconds: number): string {
  if (seconds === -1) { return tr('永久有效') }
  if (seconds >= 86400) {
    return Math.floor(seconds / 86400).toString() + tr(' 天 ') + timeLeft(seconds % 86400)
  }
  const min = Math.floor(seconds / 60)
  const sec = seconds % 60
  const m = min % 60
  return (min >= 60 ? Math.floor(min / 60).toString() + ':' : '') +
    (m < 10 ? '0' : '') + m.toString() + ':' + (sec < 10 ? '0' : '') + sec.toString()
}

export function reason(code: number): string {
  const messages: string[] = [
    '本次邀请已结束，连接码已失效。',
    '请检查地址和端口。直连需填写本机私网 IPv4，端口范围为 1024 至 65535。',
    '上一次邀请仍在运行或正在释放采屏资源，请稍后再试。',
    '无法监听此地址。请确认是本机网卡，并检查端口是否被占用。',
    '无法读取本机身份，请检查应用存储和系统随机数服务。',
    '网络连接中断，请检查网络和服务器地址。',
    '注册未成功，请检查 hbbs 的 UDP 端口和服务器状态。',
    '服务器报告设备 ID 冲突，请联系服务器管理员核对注册记录。',
    '无法连接指定的 hbbr，请检查中继地址、端口和公钥。',
    '加密握手未完成，请核对公钥及主控是否支持 KX v1。',
    '连接码连续错误 3 次。请核实对方身份后重新生成。',
    '本版本只接受桌面协助请求。',
    '双方没有可用的共同编码，请尝试自动模式或在主控启用 VP8。',
    '本阶段已超时，连接已关闭。',
    '对方长时间没有响应，共享已停止。',
    '系统中止了屏幕共享，或编码器未能启动。请检查授权或切换编码方式。',
    '对方已断开，屏幕共享已停止。',
    '显示器、方向或分辨率发生变化，或无法读取主屏。请重新开始。',
    '首帧超时或编码器没有输出。可改用软件 H.264 或仅 VP8 重新邀请。',
    '服务器公钥格式无效，请填写 id_ed25519.pub 中的完整公钥。',
    '系统检测到隐私窗口，已停止共享。请先关闭敏感内容，再重新发起邀请。',
    '请填写对方的主控 ID 并选择有效时长。不能填写本机 ID。',
    '主控 ID 或访问码累计验证失败 5 次，无人值守已关闭。请重新核实身份。',
    '无人值守已到期。采屏和远程访问已停止，访问码已失效。',
    '连续 8 次连接未成功，无人值守已关闭。请检查网络、服务器与主控设置。',
    '系统已锁屏或熄屏，无人值守已关闭。',
    '无法建立系统锁屏保护，未开启无人值守。请检查设备系统服务或改用逐次确认。'
  ]
  return code >= 0 && code < messages.length ? tr(messages[code]) : tr('会话已停止，请重新发起邀请。')
}
