// SPDX-License-Identifier: AGPL-3.0-only
import type { CtrlStatus } from 'libentry.so'

export const DEFAULT_TRANSPARENCY: number = 20
export const MAX_TRANSPARENCY: number = 80
export const TRANSPARENCY_STEP: number = 5

export function monitorTransparency(value: number): number {
  if (typeof value !== 'number' || !Number.isFinite(value)) { return DEFAULT_TRANSPARENCY }
  const stepped = Math.round(value / TRANSPARENCY_STEP) * TRANSPARENCY_STEP
  return Math.max(0, Math.min(MAX_TRANSPARENCY, stepped))
}

function twoDigits(n: number): string {
  return (n < 10 ? '0' : '') + n.toString()
}

function elapsedClock(ms: number): string {
  const seconds = Math.floor(ms / 1000)
  return twoDigits(Math.floor(seconds / 3600)) + ':' +
    twoDigits(Math.floor(seconds / 60) % 60) + ':' + twoDigits(seconds % 60)
}

export class StreamReading {
  elapsed: string = '00:00:00'
  decFps: string = '—'
  submitFps: string = '—'
  mbps: string = '—'
  frameMs: string = '—'
  dropped: number = 0
}

// One sampler for both the detail drawer and overlay. It reuses the controller's
// status poll and never reads or retains video buffers.
export class StreamMeter {
  private started: number = -1
  private last: number = 0
  private previous: CtrlStatus | undefined = undefined

  reset(): void {
    this.started = -1
    this.previous = undefined
  }

  read(now: number, next: CtrlStatus): StreamReading | undefined {
    const prev = this.previous
    const dt = now - this.last
    if (this.started < 0 || dt < 0) { this.started = now }
    const same = prev !== undefined && prev.generation === next.generation && dt >= 0 &&
      next.dec >= prev.dec && next.uiSubmitted >= prev.uiSubmitted && next.bytes >= prev.bytes
    if (same && dt < 1000) { return undefined }

    const reading = new StreamReading()
    reading.elapsed = elapsedClock(now - this.started)
    reading.dropped = next.dropped
    if (same && prev !== undefined) {
      const submitted = next.uiSubmitted - prev.uiSubmitted
      reading.decFps = ((next.dec - prev.dec) * 1000 / dt).toFixed(1)
      reading.submitFps = (submitted * 1000 / dt).toFixed(1)
      reading.mbps = ((next.bytes - prev.bytes) * 8 / dt / 1000).toFixed(2)
      // Mean submission interval, not end-to-end latency or network RTT.
      if (submitted > 0) { reading.frameMs = (dt / submitted).toFixed(1) }
    }
    this.previous = next
    this.last = now
    return reading
  }
}
