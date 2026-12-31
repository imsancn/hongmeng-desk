// SPDX-License-Identifier: AGPL-3.0-only
// Run with node --test tests/clipboard/sync.test.cjs and HMDESK_TOOL_HOME set.
// Only in-memory test values. No system pasteboard, app or device access.
const assert = require('node:assert/strict')
const test = require('node:test')
const { readFileSync } = require('node:fs')
const path = require('node:path')
const root = path.resolve(__dirname, '../..')
const home = process.env.HMDESK_TOOL_HOME || path.join(root, '.local')
const ts = require(path.join(home, 'sdk/23/ets/build-tools/ets-loader/node_modules/typescript'))
function compile(name) {
  const source = readFileSync(path.join(root, 'ohos/entry/src/main/ets/shared', name + '.ets'), 'utf8')
  return ts.transpileModule(source, {
    compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS }
  }).outputText
}
const language = {}
new Function('exports', 'AppStorage', compile('Language'))(language, { get: () => 'zh' })
const js = compile('ClipboardSync')
const tick = () => new Promise(resolve => setImmediate(resolve))
const context = { applicationInfo: { accessTokenId: 12 } }
function text(value, scope = 1) {
  let props = { tag: '', shareOption: scope }
  return { hasType: () => true, getPrimaryText: () => value,
    getProperty: () => props, setProperty: p => { props = p } }
}
function setup(allowBackground = false) {
  const t = { granted: false, live: true, calls: 0, reads: 0, sent: [], events: [], logs: [],
    data: text('before'), change: 10, plain: true, source: 'local.editor', busy: false }
  const manager = {
    checkAccessTokenSync: () => t.granted ? 0 : -1,
    requestPermissionsFromUser: async (_, permissions) => {
      assert.deepEqual(permissions, ['ohos.permission.READ_PASTEBOARD'])
      t.calls++
      t.granted = !t.deny
      return { authResults: [t.granted ? 0 : -1] }
    }
  }
  const board = {
    getChangeCount: () => t.change, getDataSource: () => t.source, hasDataType: () => t.plain,
    on: (event, callback) => { assert.equal(event, 'update'); t.listener = callback },
    off: (_, callback) => { assert.equal(callback, t.listener); t.listener = null },
    getData: async () => {
      t.reads++
      if (t.code) throw { code: t.code }
      return t.data
    },
    setData: async data => { t.data = data; t.change++; t.listener?.() }
  }
  const kits = {
    './Language': language,
    '@kit.AbilityKit': { abilityAccessCtrl: { createAtManager: () => manager,
      GrantStatus: { PERMISSION_GRANTED: 0 } } },
    '@kit.BasicServicesKit': { pasteboard: { getSystemPasteboard: () => board,
      MIMETYPE_TEXT_PLAIN: 'text/plain', ShareOption: { INAPP: 0, LOCALDEVICE: 1 },
      createData: (_, value) => text(value) } },
    '@kit.ArkTS': { util: { TextEncoder: { create: () => ({ encodeInto: s => Buffer.from(s) }) } } },
    '@kit.PerformanceAnalysisKit': { hilog: { warn: (...args) => t.logs.push(args) } }
  }
  const api = {}
  new Function('exports', 'require', js)(api, id => kits[id])
  t.api = api
  t.sync = new api.ClipboardSync(() => t.live, value => {
    if (t.busy) return false
    t.sent.push(value)
    return true
  }, (mode, info) => { t.mode = mode; t.events.push(info) }, allowBackground)
  t.copy = async value => { await board.setData(text(value)); await tick() }
  api.clipboardForeground(true)
  return t
}
test('no startup read, no prompt outside eligible session, denial leaves manual fallback', async () => {
  const t = setup()
  t.live = false
  await t.sync.enable(context)
  assert.equal(t.calls, 0)
  t.live = true
  t.deny = true
  await t.sync.enable(context)
  assert.equal(t.calls, 1)
  assert.equal(t.mode, t.api.SyncMode.Off)
  assert.match(t.events.at(-1), /粘贴/)
  assert.equal(t.reads, 0)
  assert.ok(!t.listener)
})
test('cancellation ignores late system grant and never re-enables on its own', async () => {
  const t = setup()
  const pending = t.sync.enable(context)
  t.sync.stop()
  await pending
  assert.equal(t.mode, t.api.SyncMode.Off)
  assert.ok(!t.listener)
  await t.sync.enable(context)
  assert.equal(t.calls, 1)
  assert.equal(t.reads, 0)
})
test('unattended approval waits for the session, skips old data and expires on stop', async () => {
  const t = setup()
  t.live = false
  await t.sync.enable(context, true)
  assert.equal(t.mode, t.api.SyncMode.Armed)
  await t.copy('while waiting')
  assert.equal(t.reads, 0)
  t.live = true
  t.sync.start()
  t.listener()
  assert.equal(t.reads, 0)
  await t.copy('after connection')
  t.sync.stop()
  t.sync.start()
  await t.copy('after disconnect')
  assert.deepEqual(t.sent, ['after connection'])
  assert.ok(!t.listener)
})
test('change number deduplicates events but permits deliberate recopy and failed retries', async () => {
  const t = setup()
  await t.sync.enable(context)
  t.busy = true
  await t.copy('test')
  assert.match(t.events.at(-1), /失败/)
  t.busy = false
  t.listener()
  await tick()
  t.listener()
  await tick()
  await t.copy('test')
  assert.deepEqual(t.sent, ['test', 'test'])
  assert.equal(t.calls, 1)
})
test('local writes and remote replies are tagged and cannot bounce back', async () => {
  const t = setup()
  await t.sync.enable(context)
  await t.api.writeLocalText('from peer')
  await tick()
  assert.equal(t.data.getProperty().shareOption, 1)
  t.source = 'org.hmdesk.host'
  await t.copy('internal')
  t.source = 'other'
  t.change++
  t.data = text('private', 0)
  t.listener()
  await tick()
  assert.deepEqual(t.sent, [])
})
test('only UTF-8 plain text up to 8192 bytes', async () => {
  const t = setup()
  await t.sync.enable(context)
  t.plain = false
  await t.copy('image')
  assert.equal(t.reads, 0)
  t.plain = true
  await t.copy('中'.repeat(2731))
  await t.copy('a\0b')
  await t.copy('')
  await t.copy('中'.repeat(2730) + 'ab')
  assert.equal(t.sent.length, 1)
  assert.equal(Buffer.byteLength(t.sent[0]), 8192)
})
test('no hidden read, only latest change on return, no send after disconnect', async () => {
  const t = setup()
  await t.sync.enable(context)
  t.api.clipboardForeground(false)
  await t.copy('one')
  await t.copy('two')
  assert.equal(t.reads, 0)
  t.api.clipboardForeground(true)
  await tick()
  t.live = false
  await t.copy('offline')
  assert.deepEqual(t.sent, ['two'])
})
test('authorized host sends new copies from another app without a paste click', async () => {
  const t = setup(true)
  await t.sync.enable(context)
  t.api.clipboardForeground(false)
  await t.copy('中文\n😀')
  await t.api.writeLocalText('from peer')
  await tick()
  t.api.clipboardForeground(true)
  await tick()
  assert.deepEqual(t.sent, ['中文\n😀'])
  t.sync.stop()
  await t.copy('after disconnect')
  assert.deepEqual(t.sent, ['中文\n😀'])
})
test('restricted background reads resume with only the latest copy when foregrounded', async () => {
  const t = setup(true)
  await t.sync.enable(context)
  t.api.clipboardForeground(false)
  t.code = 201
  await t.copy('first')
  await t.copy('latest')
  assert.deepEqual(t.sent, [])
  assert.match(t.events.at(-1), /切回窗口/)
  t.code = 0
  t.api.clipboardForeground(true)
  await tick()
  assert.deepEqual(t.sent, ['latest'])
  assert.equal(t.calls, 1)
})
test('stale result cannot cross stop, session change, or a more recent update', async () => {
  const t = setup()
  await t.sync.enable(context)
  let done
  t.data = new Promise(resolve => { done = resolve })
  t.change++
  t.listener()
  await t.copy('new')
  done(text('old'))
  await tick()
  const pending = t.copy('late')
  t.sync.stop()
  await pending
  assert.deepEqual(t.sent, ['new'])
})
test('revocation and error 201 unsubscribe, diagnostic contains no text', async () => {
  for (const denied of [true, false]) {
    const t = setup()
    await t.sync.enable(context)
    if (denied) t.code = 201
    else t.granted = false
    await t.copy('private-test-value')
    assert.equal(t.mode, t.api.SyncMode.Off)
    assert.ok(!t.listener)
    assert.equal(t.calls, 1)
    assert.ok(!JSON.stringify(t.logs).includes('private-test-value'))
    assert.deepEqual(t.sent, [])
  }
})
test('encrypted reconnect drops pending reads and standby changes, no repeat dialog', async () => {
  const t = setup()
  await t.sync.enable(context, true)
  t.sync.start()
  await t.copy('first')
  const pending = t.copy('disconnected')
  t.live = false
  t.sync.pauseForReconnect()
  await pending
  assert.equal(t.mode, t.api.SyncMode.Armed)
  assert.ok(!t.listener)
  const count = t.reads
  await t.copy('while waiting')
  t.live = true
  t.sync.start()
  t.listener()
  await tick()
  assert.equal(t.reads, count)
  await t.copy('second')
  assert.deepEqual(t.sent, ['first', 'second'])
  assert.equal(t.calls, 1)
  t.sync.stop()
  t.sync.pauseForReconnect()
  t.sync.start()
  assert.ok(!t.listener)
})
test('revoked permission during standby cancels resume and never auto-prompts', async () => {
  const t = setup()
  t.granted = true
  await t.sync.enable(context, true, false)
  t.sync.start()
  t.sync.pauseForReconnect()
  t.granted = false
  t.sync.start()
  await t.sync.enable(context, true, false)
  assert.equal(t.mode, t.api.SyncMode.Off)
  assert.equal(t.calls, 0)
  assert.ok(!t.listener)
})
function permissions() {
  const t = { grant: false, status: 1, prompts: [], saved: new Map() }
  const store = {
    getSync: (key, fallback) => t.saved.get(key) ?? fallback,
    putSync: (key, value) => t.saved.set(key, value),
    flushSync: () => {}
  }
  const manager = {
    getSelfPermissionStatus: () => t.status,
    checkAccessTokenSync: () => t.grant ? 0 : -1,
    openPermissionOnSetting: async (_, name) => t.prompts.push(name),
    requestPermissionsFromUser: async () => t.prompts.push('request'),
    requestPermissionOnSetting: async () => t.prompts.push('settings')
  }
  const api = {}
  const kits = {
    '@kit.AbilityKit': { abilityAccessCtrl: {
      createAtManager: () => manager, GrantStatus: { PERMISSION_GRANTED: 0 },
      PermissionStatus: { DENIED: -1, INVALID: 2, RESTRICTED: 3 }
    } },
    '@kit.ArkData': { preferences: { getPreferencesSync: () => store } }
  }
  new Function('exports', 'require', compile('HostPermissions'))(api, id => kits[id])
  t.api = api
  return t
}
test('preferences retain only the selected ID and cannot stand in for a system grant', () => {
  const t = permissions()
  assert.equal(t.api.saveTarget(context, '111222333'), false)
  t.grant = true
  assert.equal(t.api.saveTarget(context, 'bad id'), false)
  assert.equal(t.api.saveTarget(context, '111222333'), true)
  assert.deepEqual([...t.saved.values()], ['111222333'])
  assert.equal(t.api.savedTarget(context), '111222333')
  t.grant = false
  assert.equal(t.api.hasGrant(context, t.api.CLIP), false)
  assert.equal(t.api.saveTarget(context, ''), true)
  assert.equal(t.api.savedTarget(context), '')
})
test('manual screen settings, clipboard denial and existing grant use distinct routes', async () => {
  const t = permissions()
  await t.api.managePermission(context, true)
  assert.equal(t.api.hasGrant(context, t.api.SCREEN), false)
  await t.api.managePermission(context, false)
  t.status = -1
  await t.api.managePermission(context, false)
  t.grant = true
  await t.api.managePermission(context, false)
  assert.deepEqual(t.prompts, ['ohos.permission.CUSTOM_SCREEN_RECORDING', 'request', 'settings'])
})
test('unsupported recording permissions never report a grant', () => {
  const t = permissions()
  for (const status of [2, 3]) {
    t.status = status
    assert.equal(t.api.screenRestricted(), true)
    assert.equal(t.api.hasGrant(context, t.api.SCREEN), false)
  }
  t.status = 1
  assert.equal(t.api.screenRestricted(), false)
  assert.equal(t.prompts.length, 0)
})
