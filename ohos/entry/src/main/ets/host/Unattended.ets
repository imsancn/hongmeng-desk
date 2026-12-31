// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from '../shared/Language'
import { power } from '@kit.BasicServicesKit'
import { HostStatus } from 'libentry.so'
import { Phase, reason } from './HostModel'

export const DURATION_NAMES: string[] = ['1 小时', '1 天', '永久有效', '自定义']
export const CUSTOM_DURATION = 3
export const DURATION_UNITS: string[] = ['分钟', '小时', '天']
const UNIT_MINUTES: number[] = [1, 60, 1440]
const MAX_MINUTES = 7 * 24 * 60

export function durationMinutes(index: number, amount: string, unit: number): number {
  if (index !== CUSTOM_DURATION) { return [60, 1440, -1][index] }
  if (!/^[0-9]+$/.test(amount)) { return 0 }
  const minutes = Number(amount) * UNIT_MINUTES[unit]
  return minutes >= 1 && minutes <= MAX_MINUTES ? minutes : 0
}

export function durationLimit(unit: number): string {
  return '1–' + (MAX_MINUTES / UNIT_MINUTES[unit]).toString() + ' ' + tr(DURATION_UNITS[unit])
}
export const STANDBY_ENCODERS: string[] = ['硬编优先', '软件 H.264', '仅 VP8']
export const ENCRYPTED_LINKS: string[] = ['公钥直连', '自建中继']

export function formatAccessCode(code: string): string {
  return code.length === 6 ? code.slice(0, 3) + ' ' + code.slice(3) : code
}

export function stageTitle(s: HostStatus): string {
  switch (s.phase) {
    case Phase.Registering: return tr('正在连接服务')
    case Phase.Waiting: return tr('无人值守中')
    case Phase.Authenticating: return tr('正在验证主控')
    case Phase.Capturing: return tr('正在发送首帧')
    case Phase.Sharing: return s.control === 1 ? tr('远程操作中') : tr('远程观看中')
    case Phase.Reconnecting: return tr('准备恢复待机')
    case Phase.Setup: return tr('核对访问码')
    case Phase.Arming: return tr('采屏授权')
    case Phase.Ready: return tr('待本机开启')
    default: return tr('已停止')
  }
}

export function lastIssue(code: number): string {
  switch (code) {
    case 0: return ''
    case 10: return tr('主控 ID 或访问码不匹配。请在可信渠道核对，累计 5 次失败将关闭。')
    case 12: return tr('主控不支持当前编码。请在主控开启对应解码，或在本机改用 VP8 重新授权。')
    case 13: return tr('上次连接验证超时。')
    case 14: return tr('上次连接长时间没有响应。')
    case 16: return tr('上次连接已断开。')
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
