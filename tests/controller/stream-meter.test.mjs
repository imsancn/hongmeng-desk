// SPDX-License-Identifier: AGPL-3.0-only
// Node >= 22.13. Load the actual ArkTS model without an OHOS device or a native module.
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { stripTypeScriptTypes } from 'node:module'
import test from 'node:test'

const source = new URL('../../ohos/entry/src/main/ets/controller/StreamMeter.ets', import.meta.url)
const js = stripTypeScriptTypes(readFileSync(source, 'utf8'))
const { StreamMeter, monitorTransparency } = await import('data:text/javascript;base64,' +
  Buffer.from(js).toString('base64'))

const status = (extra = {}) => ({
  generation: 1, dec: 0, uiSubmitted: 0, bytes: 0, dropped: 0, ...extra
})

test('first sample leaves rates unknown and a subsecond tick does not shift the baseline', () => {
  const meter = new StreamMeter()
  const first = meter.read(0, status())
  assert.equal(first.elapsed, '00:00:00')
  for (const key of ['decFps', 'submitFps', 'mbps', 'frameMs']) assert.equal(first[key], '—')
  assert.equal(meter.read(999, status({ dec: 17, uiSubmitted: 14 })), undefined)
  const r = meter.read(1000, status({ dec: 25, uiSubmitted: 22, bytes: 350000, dropped: 3 }))
  assert.equal(r.elapsed, '00:00:01')
  assert.equal(r.decFps, '25.0')
  assert.equal(r.submitFps, '22.0')
  assert.equal(r.mbps, '2.80')
  assert.equal(r.frameMs, '45.5')
  assert.equal(r.dropped, 3)
})

test('irregular polling uses elapsed time and deltas, independent of the rendering path', () => {
  const meter = new StreamMeter()
  meter.read(2000, status({ dec: 101, uiSubmitted: 95, bytes: 4000000 }))
  const r = meter.read(3250, status({ dec: 151, uiSubmitted: 120, bytes: 4500000, renderPath: 1 }))
  assert.equal(r.decFps, '40.0')
  assert.equal(r.submitFps, '20.0')
  assert.equal(r.mbps, '3.20')
  assert.equal(r.frameMs, '50.0')
})

test('no submissions means zero fps and no frame interval', () => {
  const meter = new StreamMeter()
  meter.read(100, status())
  const idle = meter.read(1100, status())
  assert.equal(idle.submitFps, '0.0')
  assert.equal(idle.mbps, '0.00')
  assert.equal(idle.frameMs, '—')
})

test('a decoder generation or counter reset does not mix samples across generations', () => {
  const meter = new StreamMeter()
  meter.read(0, status({ dec: 20, uiSubmitted: 19, bytes: 8000 }))
  const switched = meter.read(1500, status({ generation: 2, dec: 60, uiSubmitted: 45, bytes: 9000 }))
  assert.equal(switched.submitFps, '—')
  assert.equal(switched.elapsed, '00:00:01')
  const cleared = meter.read(2500, status({ generation: 2 }))
  assert.equal(cleared.mbps, '—')
  assert.equal(cleared.elapsed, '00:00:02')
  assert.equal(meter.read(3500, status({ generation: 2, dec: 14, uiSubmitted: 12 })).submitFps, '12.0')
})

test('session timer counts past midnight and restarts on disconnect', () => {
  const meter = new StreamMeter()
  meter.read(800, status())
  assert.equal(meter.read(800 + 90061000, status()).elapsed, '25:01:01')
  meter.reset()
  const next = meter.read(90065000, status({ bytes: 900000 }))
  assert.equal(next.elapsed, '00:00:00')
  assert.equal(next.mbps, '—')
  assert.equal(meter.read(100, status()).elapsed, '00:00:00')
})

test('transparency is bounded, step-aligned and resilient to bad saved values', () => {
  for (const [input, output] of [[-20, 0], [0, 0], [12, 10], [18, 20], [80, 80],
    [100, 80], [NaN, 20], [Infinity, 20], ['60', 20], [null, 20]]) {
    assert.equal(monitorTransparency(input), output)
  }
})
