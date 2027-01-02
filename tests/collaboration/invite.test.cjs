// SPDX-License-Identifier: AGPL-3.0-only
const assert = require('node:assert/strict')
const test = require('node:test')
const { load, timers } = require('./arkts.cjs')
const card = load('shared/InviteCard')
const now = 1800000000123
const address = '192.168.2.10:21118'
const peerId = '100020003'
const key = Buffer.alloc(32, 65).toString('base64')
const other = Buffer.alloc(32, 66).toString('base64')
const validate = value => value === key ? 0 : -1
const offer = (ttl = 300, ip = address, id = peerId, pk = key) =>
  card.makeInvite(ip, id, pk, ttl, now, validate)
const parse = value => card.parseInvite(value, now, validate)

test('only the public route and a conservatively rounded deadline travel on the wire', () => {
  const raw = offer()
  assert.equal(raw, ['OHDesk/1', '1800000299', address, peerId, key].join('|'))
  const parsed = parse(raw)
  assert.deepEqual({ ...parsed }, { address, peerId, publicKey: key, expires: 1800000299000 })
  for (const ttl of [-1, 0, 1, 3.2, 301, Infinity, NaN]) assert.equal(offer(ttl), '')
  assert.equal(card.parseInvite(raw, parsed.expires, validate), undefined)
  assert.equal(card.parseInvite(raw, parsed.expires - 1, validate).peerId, peerId)
  assert.equal(card.parseInvite(raw, now - 301000, validate), undefined)
  assert.equal(card.parseInvite(raw, NaN, validate), undefined)
  assert.ok(parse(offer(2)))
  assert.equal(offer(20, address, peerId, other), '')
})

test('only canonical private IPv4 routes and nonprivileged ports', () => {
  for (const ip of ['10.1.2.3:1024', '172.16.0.3:21118', '172.31.255.254:65535', '192.168.1.2:9999']) {
    assert.equal(parse(offer(30, ip)).address, ip)
  }
  for (const ip of ['::1', 'localhost:21118', '127.0.0.1:21118', '0.0.0.0:21118', '169.254.4.3:21118',
    '192.0.2.8:21118', '172.15.255.1:21118', '172.32.0.4:21118', '192.169.2.4:21118', '10.1.256.2:21118',
    '10.1.2.3:1023', '10.1.2.3:65536', '10.1.2.3:02118', '010.1.2.3:21118', '10.1.2:21118',
    '10.1.2.3', '10.1.2.3:21118:1', '10.1.2.3:21118/path', 'http://10.1.2.3:21118']) {
    assert.equal(offer(60, ip), '', ip)
    assert.equal(parse(offer().replace(address, ip)), undefined, ip)
  }
})

test('malformed cards, extra credentials and invalid native keys never reach the form', () => {
  const raw = offer()
  for (const value of [null, 1, false, {}, '', 'x'.repeat(111), ' ' + raw, raw + '\n', raw + '\0',
    raw + '|012345', raw.replace('|', '\u200b|'), raw.replace('/1', '/2'), raw.replace(peerId, '000000000'),
    raw.replace(peerId, '1234'), raw.replace(peerId, 'A00020003'), raw.replace('1800000299', '+800000299'),
    raw.slice(0, -1), raw.replace(key, other), raw.replace(key, 'x'.repeat(44))]) {
    assert.equal(parse(value), undefined)
  }
  let called = 0
  assert.equal(card.parseInvite(raw, now, () => { called++; return 1 }), undefined)
  assert.equal(called, 1)
  assert.equal(card.parseInvite(raw + '|123456', now, () => { called++; return 0 }), undefined)
  assert.equal(called, 1)
})

test('attended cards require a separately entered six-digit code', () => {
  for (const code of ['001234', '001 234', '001-234']) assert.equal(card.inviteCode(code), '001234')
  for (const code of ['', '123', '1234567', '123 45', '12345x', 'p@ssword', '123 456\n', offer()]) {
    assert.equal(card.inviteCode(code), '')
  }
})

function setup() {
  const time = timers()
  const state = { now, host: 0, ctrl: 0 }
  const data = new Map()
  const store = { setOrCreate: (name, value) => data.set(name, value), get: key => data.get(key) }
  const so = {
    controller: { status: () => ({ phase: state.ctrl }), validateKey: validate },
    host: { status: () => ({ phase: state.host }) }
  }
  const desk = load('shared/DeskStore', { '@kit.ArkData': {}, '@kit.ArkTS': {} })
  const inbox = load('shared/InviteInbox', { './InviteCard': card, './DeskStore': desk, 'libentry.so': so },
    { AppStorage: store, Date: { now: () => state.now }, ...time.globals })
  const Entry = load('entryability/EntryAbility', {
    '@kit.AbilityKit': { UIAbility: class {} }, '../shared/InviteCard': card, '../shared/InviteInbox': inbox,
    '../shared/ClipboardSync': { clipboardForeground: () => {} }, '../shared/Appearance': {}, 'libentry.so': so
  }, { AppStorage: store }).default
  return { inbox, time, state, desk, entry: new Entry(), pending: () => store.get('pendingInvite') }
}

test('cold and warm explicit Wants can only queue a review while both roles are idle', () => {
  const { entry, inbox, pending, time, state } = setup()
  const want = { action: card.INVITE_ACTION, parameters: { [card.INVITE_PARAM]: offer() } }
  entry.onCreate({ ...want, action: 'other' })
  entry.onNewWant({ ...want, parameters: { [card.INVITE_PARAM]: [offer()] } })
  entry.onNewWant({ action: card.INVITE_ACTION })
  entry.onNewWant({ ...want, parameters: { [card.INVITE_PARAM]: offer() + '|123456' } })
  assert.equal(pending(), undefined)
  for (const role of ['host', 'ctrl']) {
    state[role] = 2
    entry.onNewWant(want)
    assert.equal(pending(), undefined)
    state[role] = 0
  }
  entry.onCreate(want)
  assert.equal(pending(), offer())
  const expiry = time.first()
  assert.equal(expiry.ms, 298877)
  assert.equal(inbox.offerInvite(offer()), true)
  assert.equal(time.first(), expiry)
  assert.equal(inbox.offerInvite(offer(25)), false)
  assert.equal(inbox.currentInvite(offer(25)), undefined)
  state.ctrl = 3
  assert.equal(inbox.currentInvite(offer()), undefined)
  state.ctrl = 0
  assert.equal(inbox.currentInvite(offer()).address, address)
  inbox.dismissInvite()
  entry.onNewWant({ ...want, parameters: { [card.INVITE_PARAM]: offer(15) } })
  expiry.fn()
  assert.equal(pending(), offer(15))
  state.now += 15000
  assert.equal(inbox.currentInvite(offer(15)), undefined)
  time.first().fn()
  assert.equal(pending(), '')
  assert.equal(time.live.size, 0)
})

test('foregrounding after suspension invalidates expired previews before delayed timers fire', () => {
  const { entry, inbox, pending, time, state } = setup()
  assert.equal(inbox.offerInvite(offer(3)), true)
  entry.onForeground()
  assert.equal(pending(), offer(3))
  state.now += 3000
  entry.onForeground()
  assert.equal(pending(), '')
  assert.equal(time.live.size, 0)
  assert.equal(inbox.offerInvite(offer()), true)
  state.host = 2
  entry.onForeground()
  assert.equal(pending(), '')
})

test('a conflict on the saved ID or endpoint takes priority over a matching pin', () => {
  const { inbox, desk } = setup()
  const parsed = parse(offer())
  const match = { method: desk.LinkMode.Pinned, address, peerId, publicKey: key }
  const conflict = { ...match, publicKey: other }
  const { New, Match, Conflict } = inbox.PinCheck
  assert.equal(inbox.checkPin(parsed, []), New)
  assert.equal(inbox.checkPin(parsed, [{ ...conflict, method: desk.LinkMode.Lan }]), New)
  assert.equal(inbox.checkPin(parsed, [{ ...match, address: '10.2.1.9:21118' }]), Match)
  assert.equal(inbox.checkPin(parsed, [match, { ...conflict, address: '10.2.1.9:21118' }]), Conflict)
  assert.equal(inbox.checkPin(parsed, [{ ...conflict, peerId: '200010000' }, match]), Conflict)
  assert.equal(inbox.checkPin(parsed, [{ ...conflict, address: '192.168.2.10', peerId: '200010000' }]), Conflict)
  assert.equal(inbox.checkPin(parsed, [{ ...conflict, address: '', peerId: '100 020 003' }]), Conflict)
  const port = parse(offer(90, '10.0.0.3:1024'))
  assert.equal(inbox.checkPin(port, [{ ...conflict, address: '10.0.0.3:01024', peerId: '200010000' }]), Conflict)
})
