// SPDX-License-Identifier: AGPL-3.0-only
export const INK = '#152E35'
export const BODY = '#364F58'
export const MUTED = '#60747D'
export const PAPER = '#FFFFFF'
export const WASH = '#F5F8F9'
export const LINE = '#DFE7EA'
export const TEAL = '#00796D'
export const SOFT = '#DBF4EE'
export const RED = '#B52F40'
export const CONTENT_WIDTH = 840

// Tint the rendered alpha mask. SVG fillColor would also fill the open line icons.
export function iconTint(color: string): ColorFilter {
  return new ColorFilter([
    0, 0, 0, 0, parseInt(color.slice(1, 3), 16) / 255,
    0, 0, 0, 0, parseInt(color.slice(3, 5), 16) / 255,
    0, 0, 0, 0, parseInt(color.slice(5, 7), 16) / 255,
    0, 0, 0, 1, 0
  ])
}
