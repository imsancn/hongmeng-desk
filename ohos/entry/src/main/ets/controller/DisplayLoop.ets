// SPDX-License-Identifier: AGPL-3.0-only
import { displaySync } from '@kit.ArkGraphics2D'

export enum DisplayMode { Idle, Connecting, Frames, Surface, Hidden }

// A resize may briefly unbind the XComponent. Allow a new Surface to arrive,
// but a desktop that never creates a usable window must not stay blank.
export class SurfaceStartup {
  private since: number = -1

  reset(): void { this.since = -1 }

  timedOut(waiting: boolean, now: number): boolean {
    if (!waiting) { this.reset(); return false }
    if (this.since < 0) { this.since = now }
    return now - this.since >= 2000
  }
}

// The decoder produces immutable snapshots independently. Only the foreground
// PixelMap path needs a display clock. Keep connection and permission updates
// alive even on desktops that stop delivering VSync to an occluded window.
export class DisplayLoop {
  private mode: DisplayMode = DisplayMode.Idle
  private epoch: number = 0
  private statusTimer: number = -1
  private fallbackTimer: number = -1
  private clock: displaySync.DisplaySync | undefined = undefined
  private missed: number = 0
  private ticking: boolean = false
  private poll: () => void
  private draw: () => void

  constructor(poll: () => void, draw: () => void) {
    this.poll = poll
    this.draw = draw
  }

  active(): boolean { return this.mode !== DisplayMode.Idle }
  // An allocated clock isn't evidence that the desktop delivers callbacks.
  followsDisplay(): boolean { return this.ticking }

  private releaseClock(): void {
    const clock = this.clock
    this.clock = undefined
    this.ticking = false
    if (!clock) { return }
    try { clock.stop() } catch { /* Already detached. */ }
    try { clock.off('frame') } catch { /* Window may already be gone. */ }
  }

  stop(): void {
    this.epoch++
    this.mode = DisplayMode.Idle
    clearInterval(this.statusTimer)
    clearInterval(this.fallbackTimer)
    this.statusTimer = -1
    this.fallbackTimer = -1
    this.releaseClock()
  }

  private fallback(epoch: number): void {
    if (epoch !== this.epoch || this.fallbackTimer !== -1) { return }
    this.releaseClock()
    this.fallbackTimer = setInterval(() => {
      if (epoch === this.epoch) { this.draw() }
    }, 16)
  }

  update(mode: DisplayMode, ui: UIContext): void {
    if (this.mode === mode) { return }
    this.stop()
    if (mode === DisplayMode.Idle) { return }
    this.mode = mode
    const epoch = this.epoch
    this.missed = 0
    this.statusTimer = setInterval(() => {
      if (epoch !== this.epoch) { return }
      this.poll()
      // poll() can change modes or disconnect. Invalidate late callbacks too.
      if (epoch === this.epoch && this.clock && ++this.missed >= 3) { this.fallback(epoch) }
    }, mode === DisplayMode.Hidden ? 250 : (mode === DisplayMode.Connecting ? 32 : 64))
    if (mode !== DisplayMode.Frames) { return }
    try {
      const clock = displaySync.create()
      this.clock = clock
      clock.setExpectedFrameRateRange({ min: 0, expected: 60, max: 60 })
      clock.on('frame', () => {
        if (epoch !== this.epoch || this.clock !== clock) { return }
        this.ticking = true
        this.missed = 0
        this.draw()
      })
      ui.runScopedTask(() => {
        if (this.clock === clock && epoch === this.epoch) { clock.start() }
      })
    } catch { this.fallback(epoch) }
    // Show the first available picture immediately, even during clock startup.
    this.draw()
  }
}
