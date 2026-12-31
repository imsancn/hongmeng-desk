// SPDX-License-Identifier: AGPL-3.0-only
import { bundleManager } from '@kit.AbilityKit'
import { pasteboard } from '@kit.BasicServicesKit'
import { BUILD_DATE } from 'BuildProfile'
import { TEAL, INK, BODY, MUTED, PAPER, LINE, BANNER_START, BANNER_END, DIALOG_MASK, iconTint } from './Colors'
import { Font, Radius, Space } from './Theme'
import { ChoiceBar, DetailRow, TextAction } from './UiParts'

function selfInfo(): bundleManager.BundleInfo | undefined {
  try {
    return bundleManager.getBundleInfoForSelfSync(bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_APPLICATION)
  } catch {
    // Keep the guide accessible even if the package service is unavailable.
    return undefined
  }
}

@CustomDialog
struct AboutDialog {
  controller?: CustomDialogController
  info?: bundleManager.BundleInfo
  @State private tab: number = 0

  private versionLabel(): string {
    if (!this.info) { return '版本信息暂不可用' }
    return '版本 ' + this.info.versionName + '  ·  构建号 ' + this.info.versionCode
  }

  private async copyVersion(): Promise<void> {
    if (!this.info) { return }
    const text = 'HMDesk ' + this.info.versionName + ' (' + this.info.versionCode + ')\n' +
      '构建日期 ' + BUILD_DATE + '\n' +
      this.info.name + '\n' + (this.info.appInfo.debug ? '调试版' : '发布版') + ' · OpenHarmony API ' + this.info.targetVersion
    const prompt = this.getUIContext().getPromptAction()
    let result = '已复制版本信息'
    try {
      await pasteboard.getSystemPasteboard().setData(pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text))
    } catch {
      result = '无法复制版本信息，请手动记录。'
    }
    try {
      prompt.showToast({ message: result })
    } catch {
      // The dialog may have closed while the pasteboard write was pending.
    }
  }

  @Builder
  Header() {
    Row({ space: Space.M }) {
      Image($r('app.media.app_icon')).width(44).height(44).accessibilityLevel('no')
      Column({ space: Space.XS }) {
        Text('关于 HMDesk').fontWeight(FontWeight.Bold).fontSize(20).fontColor(INK)
        Text(this.versionLabel()).fontSize(Font.Body).fontColor(BODY)
      }.alignItems(HorizontalAlign.Start).layoutWeight(1)
      Button({ type: ButtonType.Normal }) {
        Image($r('app.media.ic_close')).width(20).height(20).colorFilter(iconTint(this.getUIContext(), BODY))
      }.hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).width(34).height(34).borderRadius(9).backgroundColor(Color.Transparent)
        .accessibilityText('关闭').onClick(() => { this.controller?.close() })
    }.width('100%').padding({ left: 20, right: 12, top: 16, bottom: 16 })
      .linearGradient({ angle: 110, colors: [[BANNER_START, 0], [BANNER_END, 1]] })
  }

  @Builder
  Description() {
    Column({ space: Space.S }) {
      Text($r('app.string.app_description')).width('100%').fontSize(15).lineHeight(23).fontColor(BODY)
      Divider().color(LINE).margin({ top: 3, bottom: 3 })
      DetailRow({ label: '构建日期', value: BUILD_DATE })
      DetailRow({ label: '适用平台', value: 'KaihongOS 6.1 · x86_64' })
      if (this.info) {
        DetailRow({ label: '应用包名', value: this.info.name })
        DetailRow({ label: '构建类型', value: (this.info.appInfo.debug ? '调试版' : '发布版') +
          ' · OpenHarmony API ' + this.info.targetVersion })
      }
      DetailRow({ label: '开源许可', value: 'AGPL-3.0-only' })
      if (this.info) {
        TextAction({ label: '复制版本信息', icon: $r('app.media.ic_clipboard'), onPress: () => { this.copyVersion() } })
      }
    }.width('100%').padding({ top: 12, right: 8, bottom: 14 })
  }

  @Builder
  GuideItem(icon: Resource, title: string, detail: string) {
    Row({ space: 10 }) {
      Image(icon).width(19).height(19).colorFilter(iconTint(this.getUIContext(), TEAL)).accessibilityLevel('no')
      Column({ space: 3 }) {
        Text(title).fontSize(15).fontWeight(FontWeight.Medium).fontColor(INK)
        Text(detail).fontSize(Font.Body).lineHeight(21).fontColor(BODY)
      }.layoutWeight(1).alignItems(HorizontalAlign.Start)
    }.width('100%').alignItems(VerticalAlign.Top)
  }

  @Builder
  Guide() {
    Column({ space: Space.M }) {
      this.GuideItem($r('app.media.ic_nav_control'), '控制远端',
        '填入对方的设备 ID 或 IP 地址和连接码，点击「开始远控」。')
      this.GuideItem($r('app.media.ic_nav_share'), '共享本机',
        '将一次性连接码发给对方，核实身份后再同意共享屏幕。')
      this.GuideItem($r('app.media.ic_unattended'), '无人值守',
        '指定主控 ID 和授权时长，按提示开启。可随时结束值守。')
      this.GuideItem($r('app.media.ic_nav_book'), '地址簿',
        '管理常用设备、联系人和自建服务器，查看值守记录。')
      this.GuideItem($r('app.media.ic_shield_lock'), '连接安全',
        '局域网直连未加密。需要加密时，选择公钥直连或自建中继。')
    }.width('100%').padding({ top: 14, right: 8, bottom: 16 })
  }

  build() {
    Column() {
      this.Header()
      Column() {
        ChoiceBar({ labels: ['软件说明', '使用指南'], selected: this.tab,
          onSelect: (index: number) => { this.tab = index } })
        if (this.tab === 0) {
          Scroll() {
            this.Description()
          }.width('100%').layoutWeight(1).align(Alignment.Top).scrollBar(BarState.Auto)
        } else {
          Scroll() {
            this.Guide()
          }.width('100%').layoutWeight(1).align(Alignment.Top).scrollBar(BarState.Auto)
        }
      }.width('100%').layoutWeight(1).padding({ left: 20, right: 20, top: 14 })
    }.width('92%').height('92%').constraintSize({ maxWidth: 500, maxHeight: 430 })
      .backgroundColor(PAPER).borderRadius(18).clip(true)
  }
}

@Component
export struct AboutButton {
  compact: boolean = false
  private info: bundleManager.BundleInfo | undefined = selfInfo()
  private dialog: CustomDialogController = new CustomDialogController({
    builder: AboutDialog({ info: this.info }),
    alignment: DialogAlignment.Center,
    customStyle: true,
    autoCancel: true,
    maskColor: DIALOG_MASK
  })

  build() {
    Button({ type: ButtonType.Normal }) {
      Row({ space: this.compact ? 5 : 10 }) {
        Image($r('app.media.ic_info')).width(18).height(18).colorFilter(iconTint(this.getUIContext(), BODY))
        if (!this.compact) {
          Text('关于').fontSize(15).fontColor(BODY)
          Blank()
        }
        if (this.info || this.compact) {
          Text(this.info ? 'v' + this.info.versionName : '关于').fontSize(Font.Caption).fontColor(MUTED)
            .maxLines(1).minFontSize(11).maxFontSize(13)
        }
      }.width('100%').justifyContent(FlexAlign.Center)
    }.hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).height(this.compact ? 36 : 42).width(this.compact ? 78 : '100%').borderRadius(9)
      .padding({ left: this.compact ? 4 : 16, right: this.compact ? 4 : 12 })
      .backgroundColor(Color.Transparent)
      .accessibilityText('关于 HMDesk' + (this.info ? '，版本 ' + this.info.versionName : ''))
      .onClick(() => { this.dialog.open() })
  }
}
