// SPDX-License-Identifier: AGPL-3.0-only
import { common } from '@kit.AbilityKit'
import { preferences } from '@kit.ArkData'
import { BODY, LINE, TEAL } from '../shared/Colors'
import { tr } from '../shared/Language'
import { DEFAULT_TRANSPARENCY, MAX_TRANSPARENCY, TRANSPARENCY_STEP, monitorTransparency } from './StreamMeter'

// Keep the existing session preferences when upgrading from the toolbar-only UI.
const STORE = 'controller-monitor-v1'

export function restoreMonitorSettings(context: common.UIAbilityContext): void {
  let visible = true
  let transparency = DEFAULT_TRANSPARENCY
  try {
    const prefs = preferences.getPreferencesSync(context, { name: STORE })
    visible = prefs.getSync('visible', true) !== false
    transparency = monitorTransparency(prefs.getSync('transparency', DEFAULT_TRANSPARENCY) as number)
  } catch {
    // Local preference storage is optional.
  }
  AppStorage.setOrCreate('streamMonitorVisible', visible)
  AppStorage.setOrCreate('streamMonitorTransparency', transparency)
}

export async function saveMonitorSettings(ui: UIContext): Promise<void> {
  try {
    const context = ui.getHostContext() as common.UIAbilityContext
    const prefs = preferences.getPreferencesSync(context, { name: STORE })
    prefs.putSync('visible', AppStorage.get<boolean>('streamMonitorVisible') ?? true)
    prefs.putSync('transparency', AppStorage.get<number>('streamMonitorTransparency') ?? DEFAULT_TRANSPARENCY)
    await prefs.flush()
  } catch {
    try {
      ui.getPromptAction().showToast({ message: tr('无法保存设置，请重试。') })
    } catch {
      // The window may have closed while flushing the preferences.
    }
  }
}

@Component
export struct MonitorTransparencySlider {
  @StorageProp('language') private language: string = 'zh'
  @StorageLink('streamMonitorTransparency') private transparency: number = DEFAULT_TRANSPARENCY

  build() {
    Row({ space: 8 }) {
      Text(tr('监控透明度', this.language)).fontSize(13).fontColor(BODY)
      Slider({ value: this.transparency, min: 0, max: MAX_TRANSPARENCY, step: TRANSPARENCY_STEP })
        .id('monitor-transparency').layoutWeight(1).selectedColor(TEAL).blockColor(TEAL).trackColor(LINE)
        .accessibilityText(tr('监控透明度', this.language))
        .onChange((value: number, mode: SliderChangeMode) => {
          this.transparency = monitorTransparency(value)
          if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) {
            saveMonitorSettings(this.getUIContext())
          }
        })
      Text(this.transparency + '%').fontSize(13).fontColor(TEAL).width(36).textAlign(TextAlign.End)
    }.width('100%')
  }
}
