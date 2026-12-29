// SPDX-License-Identifier: AGPL-3.0-only
import { UIAbility } from '@kit.AbilityKit'
import { window } from '@kit.ArkUI'
import { controller, host } from 'libentry.so'

export default class EntryAbility extends UIAbility {
  private closeSessions(): void {
    host.stop()
    controller.disconnect()
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    try {
      stage.loadContent('pages/Index').catch(() => { this.closeSessions() })
    } catch { this.closeSessions() }
  }

  onBackground(): void { host.background() }
  onWindowStageDestroy(): void { this.closeSessions() }
  onDestroy(): void { this.closeSessions() }
}
