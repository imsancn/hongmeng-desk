// SPDX-License-Identifier: AGPL-3.0-only
import { AbilityConstant, UIAbility, Want } from '@kit.AbilityKit'
import { INVITE_ACTION, INVITE_PARAM } from '../shared/InviteCard'
import { dismissInvite, offerInvite, pruneInvite } from '../shared/InviteInbox'
import { clipboardForeground } from '../shared/ClipboardSync'
import { restoreAppearance } from '../shared/Appearance'
import { window } from '@kit.ArkUI'
import { controller, host } from 'libentry.so'

export default class EntryAbility extends UIAbility {
  private receiveInvite(want: Want): void {
    // EntryAbility is exported. Even an explicit Want with the right action
    // may originate locally. Route it through the same review as manual paste.
    if (want.action !== INVITE_ACTION) { return }
    const value = want.parameters?.[INVITE_PARAM]
    if (typeof value === 'string') { offerInvite(value) }
  }

  onCreate(want: Want, _launch: AbilityConstant.LaunchParam): void { this.receiveInvite(want) }
  onNewWant(want: Want, _launch: AbilityConstant.LaunchParam): void { this.receiveInvite(want) }

  private closeSessions(): void {
    dismissInvite()
    clipboardForeground(false)
    host.stop()
    controller.disconnect()
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    try {
      restoreAppearance(this.context)
      stage.loadContent('pages/Index').catch(() => { this.closeSessions() })
    } catch { this.closeSessions() }
  }

  onForeground(): void {
    pruneInvite()
    AppStorage.setOrCreate('deskForeground', true)
    clipboardForeground(true)
    AppStorage.setOrCreate('permissionRefresh', Date.now())
  }
  onBackground(): void {
    clipboardForeground(false)
    AppStorage.setOrCreate('deskForeground', false)
    host.background()
  }
  onWindowStageDestroy(): void { this.closeSessions() }
  onDestroy(): void { this.closeSessions() }
}
