// SPDX-License-Identifier: AGPL-3.0-only
import { bundleManager } from '@kit.AbilityKit'
import { tr } from './Language'
import { writeLocalText } from './ClipboardSync'
import { BUILD_COMMIT, BUILD_DATE } from 'BuildProfile'
import { TEAL, INK, BODY, PAPER, LINE, BANNER_START } from './Colors'
import { Font, Radius, Space } from './Theme'
import { DetailRow, TextAction } from './UiParts'

export function selfInfo(): bundleManager.BundleInfo | undefined {
  try {
    return bundleManager.getBundleInfoForSelfSync(bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_APPLICATION)
  } catch {
    // Keep the guide accessible even if the package service is unavailable.
    return undefined
  }
}

@Component
export struct AboutPanel {
  @Prop language: string = 'zh'
  private info: bundleManager.BundleInfo | undefined = selfInfo()

  private versionLabel(): string {
    if (!this.info) { return tr('版本信息暂不可用', this.language) }
    return tr('版本 ', this.language) + this.info.versionName + tr('  ·  提交 ', this.language) + BUILD_COMMIT
  }

  private async copyVersion(): Promise<void> {
    if (!this.info) { return }
    const text = tr('开鸿无界', this.language) + ' ' + this.info.versionName + ' (' + BUILD_COMMIT + ')\n' +
      tr('构建日期 ', this.language) + BUILD_DATE + '\n' +
      this.info.name + '\n' + (this.info.appInfo.debug ? tr('调试版', this.language) : tr('发布版', this.language)) +
      ' · OpenHarmony API ' + this.info.targetVersion
    let result = tr('已复制版本信息', this.language)
    try {
      await writeLocalText(text)
    } catch {
      result = tr('无法复制版本信息，请手动记录。', this.language)
    }
    try {
      this.getUIContext().getPromptAction().showToast({ message: result })
    } catch {
      // Ignore toast failures when the window is closing.
    }
  }

  @Builder
  HeroCard() {
    Column({ space: Space.M }) {
      Row({ space: Space.M }) {
        Image($r('app.media.app_icon')).width(56).height(56).borderRadius(Radius.M).accessibilityLevel('no')
        Column({ space: Space.XS }) {
          Text(tr('开鸿无界（OHDesk）', this.language))
            .fontSize(Font.Headline).fontWeight(FontWeight.Bold).fontColor(INK)
          Text(this.versionLabel()).fontSize(Font.Body).fontColor(BODY)
        }.alignItems(HorizontalAlign.Start).layoutWeight(1)
      }.width('100%')
      Text(tr('天下青山都一样，不负人间不负卿。', this.language))
        .width('100%').fontSize(Font.BodyL).fontWeight(FontWeight.Medium).fontColor(TEAL)
      Text(tr('开鸿无界（OHDesk）是面向开源鸿蒙系统的远程桌面软件，支持远程控制、屏幕共享和无人值守访问。', this.language))
        .width('100%').fontSize(Font.Body).lineHeight(22).fontColor(BODY)
      Divider().color(LINE)
      Text(tr('「在这个混乱的世界中，用心创作！」—— RustDesk', this.language))
        .width('100%').padding(Space.M).borderRadius(Radius.M)
        .fontSize(Font.BodyL).fontWeight(FontWeight.Bold).fontColor(TEAL).backgroundColor(BANNER_START)
    }.width('100%').padding(Space.L).alignItems(HorizontalAlign.Start)
      .backgroundColor(PAPER).border({ width: 1, color: LINE }).borderRadius(Radius.L)
  }

  @Builder
  DetailCard() {
    Column({ space: Space.S }) {
      DetailRow({ label: tr('构建日期', this.language), value: BUILD_DATE })
      DetailRow({ label: tr('适用平台', this.language), value: 'KaihongOS 6.1 · x86_64' })
      if (this.info) {
        DetailRow({ label: tr('应用包名', this.language), value: this.info.name })
        DetailRow({ label: tr('构建类型', this.language), value:
          (this.info.appInfo.debug ? tr('调试版', this.language) : tr('发布版', this.language)) +
          ' · OpenHarmony API ' + this.info.targetVersion })
      }
      DetailRow({ label: tr('开源许可', this.language), value: 'AGPL-3.0-only' })
    }.width('100%').padding(Space.L).alignItems(HorizontalAlign.Start)
      .backgroundColor(PAPER).border({ width: 1, color: LINE }).borderRadius(Radius.L)
  }

  build() {
    Column({ space: Space.M }) {
      this.HeroCard()
      this.DetailCard()
      Row() {
        TextAction({ label: tr('复制版本信息', this.language), icon: $r('app.media.ic_clipboard'),
          onPress: () => { this.copyVersion() } })
      }.width('100%').padding({ left: Space.S, right: Space.S, top: 2, bottom: 2 })
        .backgroundColor(PAPER).border({ width: 1, color: LINE }).borderRadius(Radius.L)
    }.width('100%').alignItems(HorizontalAlign.Start)
  }
}
