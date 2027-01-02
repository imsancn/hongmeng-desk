// SPDX-License-Identifier: AGPL-3.0-only
import { abilityAccessCtrl, common, Permissions, Want } from '@kit.AbilityKit'
import { distributedDeviceManager } from '@kit.DistributedServiceKit'
import { hasGrant } from '../shared/HostPermissions'
import { INVITE_ACTION, INVITE_PARAM } from '../shared/InviteCard'

const SYNC: Permissions = 'ohos.permission.DISTRIBUTED_DATASYNC'
const BUNDLE = 'org.hmdesk.host'

export class TrustedPeer {
  networkId: string = ''
  deviceId: string = ''
  label: string = ''
}

export function supportsTrustedDevices(): boolean {
  return canIUse('SystemCapability.DistributedHardware.DeviceManager')
}

// Only the picker may prompt, while the host is still idle. A system dialog
// taking the app into the background can end a pending screen invitation.
export async function allowPicker(ctx: common.UIAbilityContext): Promise<boolean> {
  if (!supportsTrustedDevices()) { return false }
  if (hasGrant(ctx, SYNC)) { return true }
  try {
    const result = await abilityAccessCtrl.createAtManager().requestPermissionsFromUser(ctx, [SYNC])
    return result.authResults[0] === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED && hasGrant(ctx, SYNC)
  } catch { return false }
}

function cleanLabel(name: string): string {
  return name.replace(/[\x00-\x1F\x7F-\x9F\u061C\u200B-\u200F\u2028-\u202E\u2060-\u206F\uFEFF]/g, '')
    .trim().replace(/\s+/g, ' ').slice(0, 48)
}

// This is a one-shot query, without scanning, binding, logging or persistence.
export async function onlinePeers(ctx: common.UIAbilityContext): Promise<TrustedPeer[]> {
  if (!supportsTrustedDevices() || !hasGrant(ctx, SYNC)) { return [] }
  let manager: distributedDeviceManager.DeviceManager | undefined
  try {
    manager = distributedDeviceManager.createDeviceManager(BUNDLE)
    const local = manager.getLocalDeviceNetworkId()
    if (!local) { return [] }
    const devices = await manager.getAvailableDeviceList()
    if (!hasGrant(ctx, SYNC)) { return [] }
    const peers: TrustedPeer[] = []
    const seen = new Map<string, string>()
    for (const device of devices) {
      const id = device.networkId
      if (!id || id === local || id.length > 255 || /[^\x21-\x7E]/.test(id) || !device.deviceId) { continue }
      if (seen.has(id)) {
        // A route reported for two different identities cannot be selected.
        if (seen.get(id) !== device.deviceId) { seen.set(id, '') }
        continue
      }
      seen.set(id, device.deviceId)
      const peer = new TrustedPeer()
      peer.networkId = id
      peer.deviceId = device.deviceId
      peer.label = cleanLabel(device.deviceName) || cleanLabel(device.deviceType) || 'OpenHarmony'
      peers.push(peer)
    }
    return peers.filter((peer: TrustedPeer) => seen.get(peer.networkId) === peer.deviceId)
  } catch {
    // Do not include the system error, which may contain device identifiers.
    throw new Error('Device list unavailable')
  } finally {
    if (manager) {
      try { distributedDeviceManager.releaseDeviceManager(manager) }
      catch { /* The device service may have already exited. */ }
    }
  }
}

export function ambiguousPeer(peers: TrustedPeer[], peer: TrustedPeer): boolean {
  return peers.some((other: TrustedPeer) => other.label === peer.label && other.networkId !== peer.networkId)
}

// Never use an empty networkId: that would launch our own local ability.
// Resolve the current invitation only AFTER checking the selection again.
export async function sendToPeer(ctx: common.UIAbilityContext, selected: TrustedPeer,
  currentCard: () => string): Promise<boolean> {
  if (!selected.networkId || !selected.deviceId) { return false }
  const peers = await onlinePeers(ctx)
  const target = peers.find((peer: TrustedPeer) => peer.networkId === selected.networkId &&
    peer.deviceId === selected.deviceId && peer.label === selected.label)
  if (!target || ambiguousPeer(peers, target) || !hasGrant(ctx, SYNC)) { return false }
  const card = currentCard()
  if (!card) { return false }
  const params: Record<string, Object> = {}
  params[INVITE_PARAM] = card
  const want: Want = {
    deviceId: target.networkId, bundleName: BUNDLE, moduleName: 'entry',
    abilityName: 'EntryAbility', action: INVITE_ACTION, parameters: params
  }
  try {
    await ctx.startAbility(want)
    return true
  } catch {
    throw new Error('Remote launch unavailable')
  }
}
