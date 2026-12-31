// SPDX-License-Identifier: AGPL-3.0-only
export enum ZoomMode { Fit, Original, Fill }

export interface ContentRect {
  x: number
  y: number
  w: number
  h: number
  scale: number
}

export function computeContentRect(viewportW: number, viewportH: number, streamW: number, streamH: number,
  mode: ZoomMode, pixelSize: number, panX: number, panY: number): ContentRect | undefined {
  if (viewportW <= 0 || viewportH <= 0 || streamW <= 0 || streamH <= 0) { return undefined }
  const fit = Math.min(viewportW / streamW, viewportH / streamH)
  const scale = mode === ZoomMode.Original ? pixelSize :
    (mode === ZoomMode.Fill ? Math.max(viewportW / streamW, viewportH / streamH) : fit)
  if (!(scale > 0)) { return undefined }
  const w = streamW * scale
  const h = streamH * scale
  const maxX = mode === ZoomMode.Original ? Math.max(0, (w - viewportW) / 2) : 0
  const maxY = mode === ZoomMode.Original ? Math.max(0, (h - viewportH) / 2) : 0
  const x = (viewportW - w) / 2 + Math.max(-maxX, Math.min(maxX, panX))
  const y = (viewportH - h) / 2 + Math.max(-maxY, Math.min(maxY, panY))
  return { x: x, y: y, w: w, h: h, scale: scale }
}
