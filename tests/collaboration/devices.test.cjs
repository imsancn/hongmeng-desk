// SPDX-License-Identifier: AGPL-3.0-only
const assert = require('node:assert/strict')
const test = require('node:test')
const { load } = require('./arkts.cjs')
const card = load('shared/InviteCard')
const first = { networkId: 'peer.1', deviceId: 'dev.1', deviceName: 'Tablet', deviceType: 'tablet' }
const second = { networkId: 'peer.2', deviceId: 'dev.2', deviceName: 'PC', deviceType: 'pc' }
const bundle = 'org.hmdesk.host'
const permission = 'ohos.permission.DISTRIBUTED_DATASYNC'

function setup() {
  const t = { supported: true, granted: true, allow: true, prompts: 0, created: 0, released: 0,
    local: 'local', devices: [first, second], launches: [] }
  const ctx = { startAbility: async want => {
    if (t.launchError) throw new Error('internal peer.1')
    t.launches.push(want)
  } }
  const access = {
    requestPermissionsFromUser: async (where, permissions) => {
      assert.equal(where, ctx)
      assert.deepEqual(permissions, [permission])
      t.prompts++
      if (t.promptError) throw new Error('no service')
      t.granted = t.allow && !t.revoked
      return { authResults: [t.allow ? 0 : -1] }
    }
  }
  const manager = {
    getLocalDeviceNetworkId: () => t.local,
    getAvailableDeviceList: async () => {
      if (t.fail) throw new Error('internal peer.1')
      t.duringList?.()
      return t.devices
    }
  }
  const dm = {
    createDeviceManager: name => {
      assert.equal(name, bundle)
      t.created++
      return manager
    },
    releaseDeviceManager: m => {
      assert.equal(m, manager)
      t.released++
      if (t.releaseError) throw new Error('gone')
    }
  }
  const api = load('host/TrustedDevices', {
    '@kit.AbilityKit': { abilityAccessCtrl: {
      createAtManager: () => access, GrantStatus: { PERMISSION_GRANTED: 0 }
    } },
    '@kit.DistributedServiceKit': { distributedDeviceManager: dm },
    '../shared/HostPermissions': { hasGrant: (where, perm) => {
      assert.equal(where, ctx)
      assert.equal(perm, permission)
      return t.granted
    } },
    '../shared/InviteCard': card
  }, { canIUse: cap => {
    assert.equal(cap, 'SystemCapability.DistributedHardware.DeviceManager')
    return t.supported
  } })
  return { t, ctx, api }
}

test('only an explicit picker action requests the optional user permission', async () => {
  const { t, ctx, api } = setup()
  t.granted = false
  t.supported = false
  assert.equal(await api.allowPicker(ctx), false)
  assert.deepEqual(await api.onlinePeers(ctx), [])
  t.supported = true
  assert.deepEqual(await api.onlinePeers(ctx), [])
  assert.equal(t.created, 0)
  assert.equal(t.prompts, 0)
  t.allow = false
  assert.equal(await api.allowPicker(ctx), false)
  t.allow = true
  t.revoked = true
  assert.equal(await api.allowPicker(ctx), false)
  t.revoked = false
  t.promptError = true
  assert.equal(await api.allowPicker(ctx), false)
  t.promptError = false
  assert.equal(await api.allowPicker(ctx), true)
  assert.equal(await api.allowPicker(ctx), true)
  assert.equal(t.prompts, 4)
  assert.equal(t.created, 0)
})

test('one-shot discovery excludes local, missing, duplicate and conflicting routes', async () => {
  const { t, ctx, api } = setup()
  t.devices = [first, first, { ...first, networkId: undefined }, { ...first, networkId: '' },
    { ...first, networkId: 'local' }, { ...first, networkId: 'route\nid' },
    { ...first, networkId: 'x'.repeat(256) }, { ...first, networkId: 'peer.0', deviceId: '' },
    { ...second, deviceName: '  D\u202Eesk\u200B   PC  ' },
    { ...first, networkId: 'ambiguous' }, { ...second, networkId: 'ambiguous' }]
  assert.deepEqual((await api.onlinePeers(ctx)).map(p => [p.label, p.networkId]), [
    ['Tablet', 'peer.1'], ['Desk PC', 'peer.2']
  ])
  t.local = ''
  assert.deepEqual(await api.onlinePeers(ctx), [])
  assert.equal(t.created, 2)
  assert.equal(t.released, t.created)
  assert.equal(t.prompts, 0)
})

test('recheck route, identity, name, ambiguity, permission and invitation after the async lookup', async () => {
  const { t, ctx, api } = setup()
  const [selected] = await api.onlinePeers(ctx)
  let resolved = 0
  const resolve = () => { resolved++; return 'public-card' }
  const twins = [first, { ...second, deviceName: 'Tablet' }]
  for (t.devices of [[], [second], [{ ...first, deviceName: 'new name' }], twins,
    [{ ...first, deviceId: 'rebound' }], [{ ...first, networkId: 'new-route' }]]) {
    assert.equal(await api.sendToPeer(ctx, selected, resolve), false)
  }
  assert.equal(await api.sendToPeer(ctx, new api.TrustedPeer(), resolve), false)
  t.devices = twins
  assert.ok(api.ambiguousPeer(await api.onlinePeers(ctx), selected))
  t.devices = [first]
  t.duringList = () => { t.granted = false }
  assert.equal(await api.sendToPeer(ctx, selected, resolve), false)
  assert.equal(resolved, 0)
  t.granted = true
  let valid = true
  t.duringList = () => { valid = false }
  assert.equal(await api.sendToPeer(ctx, selected, () => valid ? resolve() : ''), false)
  assert.equal(resolved, 0)
  assert.deepEqual(t.launches, [])
  assert.equal(t.created, t.released)
  assert.equal(t.prompts, 0)
})

test('successful dispatch uses an explicit remote ability and exactly one public parameter', async () => {
  const { t, ctx, api } = setup()
  const [selected] = await api.onlinePeers(ctx)
  const raw = card.makeInvite('10.0.0.5:21118', '123456789', Buffer.alloc(32, 7).toString('base64'),
    200, 1800000000000, () => 0)
  assert.ok(raw)
  assert.equal(await api.sendToPeer(ctx, selected, () => raw), true)
  assert.equal(t.created, 2)
  assert.equal(t.released, 2)
  assert.deepEqual(t.launches, [{ bundleName: bundle, moduleName: 'entry', abilityName: 'EntryAbility',
    deviceId: first.networkId, action: bundle + '.action.INVITE', parameters: { ohdeskInvite: raw } }])
})

test('service and launch failures do not expose system details and always release the manager', async () => {
  const { t, ctx, api } = setup()
  const [selected] = await api.onlinePeers(ctx)
  t.fail = t.releaseError = true
  await assert.rejects(api.onlinePeers(ctx), { message: 'Device list unavailable' })
  t.fail = false
  t.launchError = true
  await assert.rejects(api.sendToPeer(ctx, selected, () => 'public-card'), { message: 'Remote launch unavailable' })
  assert.equal(t.released, 3)
  assert.equal(t.created, t.released)
  assert.equal(t.launches.length, 0)
})
