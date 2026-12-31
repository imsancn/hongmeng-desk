// SPDX-License-Identifier: AGPL-3.0-only
import { UIAbility } from '@kit.AbilityKit'
import { clipboardForeground } from '../shared/ClipboardSync'
import { restoreAppearance } from '../shared/Appearance'
import { window } from '@kit.ArkUI'
import { controller, host } from 'libentry.so'

export default class EntryAbility extends UIAbility {
  private closeSessions(): void {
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
    clipboardForeground(true)
    AppStorage.setOrCreate('permissionRefresh', Date.now())
  }
  onBackground(): void {
    clipboardForeground(false)
    host.background()
  }
  onWindowStageDestroy(): void { this.closeSessions() }
  onDestroy(): void { this.closeSessions() }
}
