// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from './Language'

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
