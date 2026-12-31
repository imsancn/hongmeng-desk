// SPDX-License-Identifier: AGPL-3.0-only
export class LayoutState {
  compact: boolean
  narrow: boolean
  short: boolean
  tiny: boolean

  constructor(width: number = 800, height: number = 600) {
    this.compact = width < 780
    this.narrow = width < 560
    this.short = height < (this.compact ? 560 : 510)
    this.tiny = height < 360
  }
}
