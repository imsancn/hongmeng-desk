// SPDX-License-Identifier: AGPL-3.0-only
import { power } from '@kit.BasicServicesKit'
import { HostStatus } from 'libentry.so'
import { Phase, reason } from './HostModel'

export const DURATIONS: number[] = [30, 120, 480, 1440, 10080, -1]
export const DURATION_NAMES: string[] = ['30 分钟', '2 小时', '8 小时', '24 小时', '7 天', '永久有效']
export const STANDBY_ENCODERS: string[] = ['硬编优先', '软件 H.264', '仅 VP8']
export const ENCRYPTED_LINKS: string[] = ['公钥直连', '自建中继']

export function formatAccessCode(code: string): string {
  return code.length === 6 ? code.slice(0, 3) + ' ' + code.slice(3) : code
}

export function stageTitle(s: HostStatus): string {
  switch (s.phase) {
    case Phase.Registering: return '正在连接服务'
    case Phase.Waiting: return '无人值守中'
    case Phase.Authenticating: return '正在验证主控'
    case Phase.Capturing: return '正在发送首帧'
    case Phase.Sharing: return s.control === 1 ? '远程操作中' : '远程观看中'
    case Phase.Reconnecting: return '准备恢复待机'
    case Phase.Setup: return '核对访问码'
    case Phase.Arming: return '采屏授权'
    case Phase.Ready: return '待本机开启'
    default: return '已停止'
  }
}

export function lastIssue(code: number): string {
  switch (code) {
    case 0: return ''
    case 10: return '主控 ID 或访问码不匹配。请在可信渠道核对，累计 5 次失败将关闭。'
    case 12: return '主控不支持当前编码。请在主控开启对应解码，或在本机改用 VP8 重新授权。'
    case 13: return '上次连接验证超时。'
    case 14: return '上次连接长时间没有响应。'
    case 16: return '上次连接已断开。'
    default: return reason(code)
  }
}

function two(n: number): string { return (n < 10 ? '0' : '') + n.toString() }

export function historyLine(target: string, event: string): string {
  const now = new Date()
  const stamp = two(now.getMonth() + 1) + '/' + two(now.getDate()) + ' ' +
    two(now.getHours()) + ':' + two(now.getMinutes()) + ':' + two(now.getSeconds())
  const masked = target.length > 4 ? '••••' + target.slice(-4) : '••••'
  return stamp + '  ' + masked + '  ' + event
}

// A synchronous preflight in addition to the native lock/off subscription.
export function screenActive(): boolean {
  try { return power.isActive() }
  catch { return false }
}
