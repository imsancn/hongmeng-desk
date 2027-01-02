// SPDX-License-Identifier: AGPL-3.0-only
// Run directly under Node.js without a browser or native libraries.
const test = require('node:test')
const assert = require('node:assert/strict')
const FilePair = require('../../docs/design/previews/file-pair-model.js')

function fixture(mode = 'files') {
  let time = 0
  const pair = new FilePair(mode, () => time)
  const advance = ms => { time += ms }
  function connect() {
    if (pair.desktop) {
      pair.requestPermission()
      pair.decidePermission(true)
    } else {
      pair.connect(pair.code)
      pair.decideConnection(true)
    }
    assert.ok(pair.canCopy)
  }
  function finish() {
    const job = pair.job
    assert.ok(job && job.phase !== 'approval')
    for (let i = 0; i < 16 && pair.job; i++) pair.step(job)
    assert.equal(pair.job, null)
    return job
  }
  return { pair, advance, connect, finish }
}

test('An invite does not expose a listing and a stale or mismatched code cannot start a session', () => {
  const {pair, advance} = fixture()
  const original = pair.code
  pair.share(pair.defaultGrant)
  pair.start('files')
  assert.equal(pair.grants.size, 0, 'rotating the code must preserve an empty draft')
  assert.notEqual(pair.code, original)
  for (let i = 0; i < 3; i++) pair.connect(original)
  assert.equal(pair.phase, 'closed')
  assert.equal(pair.code, '')
  pair.start('files')
  advance(300000)
  pair.connect(pair.code)
  assert.equal(pair.phase, 'closed')
  pair.start('files')
  pair.connect(pair.code)
  assert.equal(pair.phase, 'review')
  pair.refresh()
  assert.equal(pair.listing.length, 0)
  pair.copy('h', pair.defaultGrant)
  assert.equal(pair.clip, null)
  advance(60000)
  pair.decideConnection(true)
  assert.equal(pair.phase, 'closed')
})

test('A copied file remains a reference until accepted, including on late or denied approval', () => {
  const {pair, advance, connect} = fixture()
  connect()
  for (const response of ['timeout', 'cancel', 'refuse']) {
    pair.copy('c', pair.files.c[1].id)
    assert.equal(pair.job, null)
    pair.paste('h')
    const pending = pair.job
    pair.step(pending)
    assert.equal(pending.done, 0)
    assert.equal(pending.bytes, undefined)
    if (response === 'timeout') advance(60001)
    if (response === 'cancel') pair.cancel()
    pair.decideUpload(response !== 'refuse')
    assert.ok(pair.ready)
    assert.equal(pair.job, null)
    assert.equal(pair.inbox.h.length, 0)
    pair.step(pending)
    assert.equal(pair.result, null)
  }
})

test('Binary bytes survive explicit re-sharing, a second private receipt and a same-name save', () => {
  const {pair, connect, finish} = fixture()
  connect()
  const original = pair.files.c[1]
  pair.copy('c', original.id)
  pair.paste('h')
  pair.decideUpload(true)
  const job = finish()
  assert.equal(job.blocks, 5)
  assert.equal(job.done, 524289)
  const first = pair.inbox.h[0]
  assert.notEqual(first.bytes.buffer, original.bytes.buffer)
  assert.deepEqual(first.bytes, original.bytes)
  pair.save('h', first, first.name)
  const saved = pair.files.h[0]
  assert.equal(pair.inbox.h.length, 0)
  assert.ok(!pair.grants.has(saved.id))
  pair.copy('h', saved.id)
  assert.equal(pair.clip, null)
  pair.share(saved.id)
  pair.copy('h', saved.id)
  assert.equal(pair.clip, null, 'not in controller listing yet')
  pair.refresh()
  pair.copy('h', saved.id)
  pair.paste('c')
  finish()
  const back = pair.inbox.c[0]
  assert.deepEqual(back.bytes, original.bytes)
  assert.notEqual(back.bytes.buffer, first.bytes.buffer)
  pair.save('c', back, original.name)
  assert.equal(pair.inbox.c.length, 1, 'overwrite was refused')
  pair.save('c', back, pair.nextName('c', back.name))
  assert.equal(pair.files.c[0].name, '采样数据 (2).bin')
  assert.ok(pair.files.c.includes(original))
  pair.stop()
  pair.start('files')
  connect()
  assert.deepEqual(pair.listing.map(f => f.id), [pair.defaultGrant])
  assert.ok(pair.files.h.includes(saved))
  assert.ok(!pair.grants.has(saved.id), 'a private receipt cannot become the next default grant')
})

test('Withdraw and re-add does not authorize stale copies or let delayed chunks finish a new job', () => {
  const {pair, connect, finish} = fixture()
  connect()
  const file = pair.files.h[1]
  const id = file.id
  pair.share(id)
  pair.refresh()
  pair.copy('h', id)
  pair.share(id)
  assert.equal(pair.clip, null)
  pair.share(id)
  pair.copy('h', id)
  assert.equal(pair.clip, null)
  pair.refresh()
  pair.copy('h', id)
  pair.paste('c')
  const old = pair.job
  pair.step(old)
  assert.equal(old.done, 131072)
  pair.share(id)
  assert.equal(pair.job, null)
  pair.share(id)
  pair.refresh()
  pair.copy('h', id)
  pair.paste('c')
  pair.step(old)
  assert.equal(pair.job.done, 0)
  finish()
  assert.equal(pair.inbox.c.length, 1)
  assert.deepEqual(pair.inbox.c[0].bytes, file.bytes)
})

test('A zero byte file still needs approval and creates a valid receipt without a data block', () => {
  const {pair, connect, finish} = fixture()
  connect()
  pair.copy('c', pair.files.c[2].id)
  pair.paste('h')
  assert.equal(pair.job.phase, 'approval')
  pair.decideUpload(true)
  finish()
  assert.deepEqual(pair.result, { from:'c', to:'h', equal:true, size:0, received:0, blocks:0 })
  assert.equal(pair.inbox.h[0].bytes.length, 0)
  pair.stop()
  const receipt = pair.inbox.h[0]
  pair.save('h', receipt, receipt.name)
  assert.equal(pair.inbox.h.length, 0)
  assert.equal(pair.files.h[0].bytes.length, 0)
})

test('Content or length mismatch discards only the destination and one-shot fault, then allows retry', () => {
  for (const mode of ['desktop', 'files']) {
    for (const source of [1, 2]) {
      const {pair, connect, finish} = fixture(mode)
      connect()
      const file = pair.files.c[source]
      const original = file.bytes.slice()
      const attempt = () => {
        pair.copy('c', file.id)
        if (!pair.desktop) { pair.paste('h'); pair.decideUpload(true) }
        finish()
      }
      pair.distort = true
      attempt()
      assert.equal(pair.result.equal, false)
      assert.equal(pair.clip, null)
      assert.equal(pair.inbox.h.length, 0)
      assert.equal(pair.files.h.length, 3)
      assert.deepEqual(file.bytes, original)
      attempt()
      assert.equal(pair.result.equal, true)
      assert.deepEqual(pair.desktop ? pair.clip.bytes : pair.inbox.h[0].bytes, original)
    }
  }
})

test('Desktop waits for both grants, prepares in 64 KiB ranges and never replays an early paste', () => {
  const {pair, advance, connect, finish} = fixture('desktop')
  const id = pair.files.h[1].id
  pair.requestPermission()
  pair.copy('h', id)
  assert.equal(pair.job, null)
  advance(60000)
  pair.decidePermission(true)
  assert.equal(pair.canCopy, false)
  connect()
  pair.copy('h', id)
  pair.paste('c')
  assert.equal(finish().blocks, 3)
  assert.equal(pair.files.c.length, 3)
  assert.ok(pair.clip)
  pair.paste('c')
  assert.equal(pair.files.c.length, 4)
  assert.equal(pair.clip, null)
  pair.copy('h', id)
  finish()
  assert.equal(pair.paste('c'), 'rename')
  const pending = pair.clip
  advance(600001)
  pair.commit(pending, '测试数据 (2).bin')
  assert.equal(pair.files.c.length, 4)
  assert.equal(pair.clip, null)
})

test('Revocation, session replacement and idle timeout reject late desktop callbacks', () => {
  const {pair, advance, connect, finish} = fixture('desktop')
  connect()
  const file = pair.files.c[1]
  pair.copy('c', file.id)
  const old = pair.job
  pair.step(old)
  pair.revoke()
  pair.step(old)
  assert.equal(pair.job, null)
  assert.equal(pair.clip, null)
  connect()
  pair.copy('c', file.id)
  advance(30000)
  pair.step(pair.job)
  assert.equal(pair.job, null)
  assert.equal(pair.clip, null)
  assert.ok(pair.canCopy)
  pair.copy('c', file.id)
  finish()
  const pending = pair.clip
  pair.start('desktop')
  connect()
  pair.commit(pending, file.name)
  assert.equal(pair.files.h.length, 3)
  advance(1800000)
  pair.copy('c', file.id)
  assert.equal(pair.phase, 'closed')
  assert.equal(pair.job, null)
})

test('Receipt capacity is checked before allocation and recovers after an explicit discard', () => {
  const {pair, connect, finish} = fixture()
  connect()
  const download = () => {
    pair.copy('h', pair.defaultGrant)
    pair.paste('c')
  }
  for (let i = 0; i < 16; i++) { download(); finish() }
  download()
  assert.equal(pair.job, null)
  assert.equal(pair.inbox.c.length, 16)
  const old = pair.inbox.c[5]
  pair.discard('c', old)
  download()
  finish()
  pair.discard('c', old)
  assert.equal(pair.inbox.c.length, 16)
})
