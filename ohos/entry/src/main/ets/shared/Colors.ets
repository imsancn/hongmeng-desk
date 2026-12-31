// SPDX-License-Identifier: AGPL-3.0-only
export const TEAL = $r('app.color.primary')
export const SOFT = $r('app.color.primary_soft')
export const WARNING = $r('app.color.warning')
export const WARNING_SOFT = $r('app.color.warning_soft')
export const RED = $r('app.color.danger')
export const DANGER_SOFT = $r('app.color.danger_soft')
export const INK = $r('app.color.text_primary')
export const BODY = $r('app.color.text_secondary')
export const MUTED = $r('app.color.text_tertiary')
export const PAPER = $r('app.color.surface')
export const WASH = $r('app.color.surface_alt')
export const LINE = $r('app.color.border')
export const CANVAS = $r('app.color.canvas_dark')
export const CODE_BG = $r('app.color.code_card_bg')
export const CODE_TEXT = $r('app.color.code_card_text')
export const CODE_CAPTION = $r('app.color.code_caption')
export const CODE_ACTION = $r('app.color.code_action')
export const ON_PRIMARY = $r('app.color.on_primary')
export const ON_DANGER = $r('app.color.on_danger')
export const ON_CODE = $r('app.color.on_code')
export const BANNER_START = $r('app.color.banner_start')
export const BANNER_END = $r('app.color.banner_end')
export const DIALOG_MASK = $r('app.color.dialog_mask')
export const GOOD = $r('app.color.quality_good')
export const FAIR = $r('app.color.quality_fair')
export const POOR = $r('app.color.quality_poor')
export const CONTENT_WIDTH = 840

// Tint the alpha mask to preserve the line icons' open outlines.
export function iconTint(context: UIContext, color: Resource): ColorFilter {
  const manager = context.getHostContext()?.resourceManager
  let rgb = 0
  try {
    if (manager) { rgb = manager.getColorSync(color.id) }
  } catch {
    return new ColorFilter([1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0])
  }
  return new ColorFilter([
    0, 0, 0, 0, ((rgb >> 16) & 255) / 255,
    0, 0, 0, 0, ((rgb >> 8) & 255) / 255,
    0, 0, 0, 0, (rgb & 255) / 255,
    0, 0, 0, 1, 0
  ])
}
