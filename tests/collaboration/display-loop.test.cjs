// SPDX-License-Identifier: AGPL-3.0-only
const assert = require('node:assert/strict')
const test = require('node:test')
const { load, timers } = require('./arkts.cjs')

function setup(fail = '') {
  const time = timers()
  const t = { draws: 0, polls: 0, clocks: [], scoped: 0, inside: false }
  function check(step) {
    if (step === fail) throw new Error(step)
  }
  const ui = {
    runScopedTask: action => {
      check('scope')
      t.scoped++
      t.inside = true
      try { action() } finally { t.inside = false }
    }
  }
  const displaySync = {
    create: () => {
      check('create')
      const clock = {
        starts: 0, stops: 0, detached: 0,
        setExpectedFrameRateRange: range => {
          check('range')
          clock.range = range
        },
        on: (event, draw) => {
          check('on')
          assert.equal(event, 'frame')
          clock.draw = draw
        },
        off: event => {
          assert.equal(event, 'frame')
          clock.detached++
          check('off')
        },
        start: () => {
          check('start')
          assert.ok(t.inside)
          clock.starts++
        },
        stop: () => {
          clock.stops++
          check('stop')
        }
      }
      t.clocks.push(clock)
      return clock
    }
  }
  const { DisplayMode, DisplayLoop } = load('controller/DisplayLoop',
    { '@kit.ArkGraphics2D': { displaySync } }, time.globals)
  const loop = new DisplayLoop(() => { t.polls++; t.onPoll?.() }, () => { t.draws++ })
  const update = mode => loop.update(DisplayMode[mode], ui)
  const rates = () => [...time.live.values()].map(x => x.ms)
  const tick = ms => [...time.live.values()].find(x => x.ms === ms).fn()
  return { t, loop, update, rates, tick, time }
}

test('only visible PixelMap playback subscribes to system frames', () => {
  const { t, loop, update, rates, tick } = setup()
  assert.equal(loop.active(), false)
  for (const [mode, ms] of [['Connecting', 32], ['Surface', 64], ['Hidden', 250]]) {
    update(mode)
    assert.equal(loop.active(), true)
    assert.deepEqual(rates(), [ms])
    tick(ms)
    assert.equal(t.draws, 0)
    assert.equal(t.clocks.length, 0)
  }
  assert.equal(t.polls, 3)
  update('Frames')
  update('Frames')
  assert.equal(t.draws, 1)
  assert.equal(t.scoped, 1)
  const [clock] = t.clocks
  assert.equal(clock.starts, 1)
  assert.equal(loop.followsDisplay(), false)
  assert.deepEqual(clock.range, { min: 0, expected: 60, max: 60 })
  for (let i = 0; i < 60; ++i) {
    clock.draw()
    if (i % 4 === 3) tick(64)
  }
  assert.equal(t.draws, 61)
  assert.equal(loop.followsDisplay(), true)
  assert.equal(t.polls, 18)
  assert.deepEqual(rates(), [64])
  update('Idle')
  assert.equal(clock.stops, 1)
  assert.equal(clock.detached, 1)
  assert.equal(loop.followsDisplay(), false)
  assert.deepEqual(rates(), [])
  assert.equal(loop.active(), false)
})

test('backgrounding, mode changes and teardown invalidate queued callbacks', () => {
  const { t, loop, update, time, rates } = setup()
  update('Frames')
  const old = t.clocks[0]
  const oldTimer = time.first()
  update('Hidden')
  assert.deepEqual(rates(), [250])
  old.draw()
  oldTimer.fn()
  assert.equal(t.draws, 1)
  assert.equal(t.polls, 0)
  update('Frames')
  const current = t.clocks[1]
  assert.equal(t.draws, 2)
  old.draw()
  assert.equal(t.draws, 2)
  current.draw()
  assert.equal(t.draws, 3)
  update('Surface')
  current.draw()
  assert.equal(t.draws, 3)
  assert.equal(current.detached, 1)
  loop.stop()
  loop.stop()
  assert.deepEqual(rates(), [])
})

test('a stalled display clock falls back once, a resumed window retries display sync', () => {
  const { t, loop, update, tick, rates, time } = setup()
  update('Frames')
  tick(64)
  tick(64)
  t.clocks[0].draw()
  tick(64)
  tick(64)
  assert.deepEqual(rates(), [64])
  tick(64)
  assert.deepEqual(rates(), [64, 16])
  assert.equal(loop.followsDisplay(), false)
  assert.equal(t.clocks[0].detached, 1)
  t.clocks[0].draw()
  assert.equal(t.draws, 2)
  tick(16)
  tick(64)
  assert.equal(t.draws, 3)
  const late = [...time.live.values()].find(x => x.ms === 16)
  update('Hidden')
  late.fn()
  assert.equal(t.draws, 3)
  update('Frames')
  assert.equal(t.clocks.length, 2)
  assert.deepEqual(rates(), [64])
  loop.stop()
})

test('clock setup and cleanup failures leave at most one presentation timer', () => {
  for (const step of ['create', 'range', 'on', 'scope', 'start', 'stop', 'off']) {
    const { t, loop, update, rates, tick } = setup(step)
    update('Frames')
    if (step === 'stop' || step === 'off') {
      tick(64)
      tick(64)
      tick(64)
    }
    assert.deepEqual(rates(), [64, 16], step)
    assert.equal(t.draws, 1)
    tick(16)
    assert.equal(t.draws, 2)
    loop.stop()
    assert.deepEqual(rates(), [])
  }
})

test('a status callback that disconnects cannot restart rendering', () => {
  const { t, loop, update, tick, rates } = setup()
  update('Frames')
  tick(64)
  tick(64)
  t.onPoll = () => loop.stop()
  tick(64)
  t.clocks[0].draw()
  assert.deepEqual(rates(), [])
  assert.equal(t.draws, 1)
})

test('a temporary rebind can recover, a visible missing Surface gets a bounded wait', () => {
  const { SurfaceStartup } = load('controller/DisplayLoop', { '@kit.ArkGraphics2D': {} })
  const watcher = new SurfaceStartup()
  assert.equal(watcher.timedOut(true, 10), false)
  assert.equal(watcher.timedOut(true, 2009), false)
  assert.equal(watcher.timedOut(false, 2010), false) // bound or background
  assert.equal(watcher.timedOut(true, 12000), false)
  assert.equal(watcher.timedOut(true, 14000), true)
  watcher.reset()
  assert.equal(watcher.timedOut(true, 15000), false)
  assert.equal(watcher.timedOut(false, 18000), false)
})

test('PixelMap fallback explains a VP8 session and other native failures in both languages', () => {
  let locale = 'zh'
  const lang = load('shared/Language', {}, { AppStorage: { get: () => locale } })
  const { renderReason } = load('controller/CtrlModel', { '../shared/Language': lang })
  const messages = Array.from({ length: 7 }, (_, code) => renderReason(code))
  assert.equal(new Set(messages).size, messages.length)
  assert.match(messages[5], /VP8/)
  locale = 'en'
  for (let i = 0; i <= 6; ++i) assert.notEqual(renderReason(i), messages[i])
  assert.equal(renderReason(5), 'VP8 requires PixelMap')
  assert.equal(renderReason(-1), renderReason(0))
})
