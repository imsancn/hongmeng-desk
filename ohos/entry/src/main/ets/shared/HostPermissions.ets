// SPDX-License-Identifier: AGPL-3.0-only
import { abilityAccessCtrl, common, Permissions } from '@kit.AbilityKit'
import { preferences } from '@kit.ArkData'

export const SCREEN: Permissions = 'ohos.permission.CUSTOM_SCREEN_RECORDING'
export const CLIP: Permissions = 'ohos.permission.READ_PASTEBOARD'

export function hasGrant(ctx: common.UIAbilityContext, permission: Permissions): boolean {
  try {
    return abilityAccessCtrl.createAtManager().checkAccessTokenSync(ctx.applicationInfo.accessTokenId,
      permission) === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED
  } catch {
    return false
  }
}

export function screenRestricted(): boolean {
  try {
    const status = abilityAccessCtrl.createAtManager().getSelfPermissionStatus(SCREEN)
    return status === abilityAccessCtrl.PermissionStatus.INVALID ||
      status === abilityAccessCtrl.PermissionStatus.RESTRICTED
  } catch {
    return false
  }
}

// Only user actions open system UI. A return from Settings is never proof of consent.
export async function managePermission(ctx: common.UIAbilityContext, screen: boolean): Promise<boolean> {
  try {
    const manager = abilityAccessCtrl.createAtManager()
    if (screen) {
      await manager.openPermissionOnSetting(ctx, SCREEN)
    } else if (!hasGrant(ctx, CLIP)) {
      if (manager.getSelfPermissionStatus(CLIP) === abilityAccessCtrl.PermissionStatus.DENIED) {
        await manager.requestPermissionOnSetting(ctx, [CLIP])
      } else {
        await manager.requestPermissionsFromUser(ctx, [CLIP])
      }
    }
    return true
  } catch {
    return false
  }
}

// One local preset only. A controller ID selects a preference, never authenticates a peer.
const KEY = 'clipboard-target-v1'
export function savedTarget(ctx: common.UIAbilityContext): string {
  try {
    const store = preferences.getPreferencesSync(ctx, { name: 'host-consent' })
    const id = store.getSync(KEY, '') as string
    return /^[a-zA-Z0-9_-]{1,32}$/.test(id) ? id : ''
  } catch {
    return ''
  }
}

export function saveTarget(ctx: common.UIAbilityContext, id: string): boolean {
  if (id && (!/^[a-zA-Z0-9_-]{1,32}$/.test(id) || !hasGrant(ctx, CLIP))) { return false }
  try {
    const store = preferences.getPreferencesSync(ctx, { name: 'host-consent' })
    store.putSync(KEY, id)
    store.flushSync()
    return true
  } catch {
    return false
  }
}
