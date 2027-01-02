// SPDX-License-Identifier: AGPL-3.0-only
import { common } from '@kit.AbilityKit'
import { controller, host } from 'libentry.so'
import { HostPanel } from '../host/HostPanel'
import { ControllerPanel } from '../controller/ControllerPanel'
import { AddressBookPanel } from '../shared/AddressBookPanel'
import { selfInfo } from '../shared/AboutPanel'
import { SettingsPanel } from '../shared/Appearance'
import { writeLocalText } from '../shared/ClipboardSync'
import { dismissInvite } from '../shared/InviteInbox'
import { tr } from '../shared/Language'
import { AddressBook, formatControllerId, OpenRequest, DeskPage } from '../shared/DeskStore'
import { TEAL, SOFT, INK, BODY, MUTED, PAPER, WASH, LINE, BANNER_START, BANNER_END, iconTint } from '../shared/Colors'
import { LayoutState } from '../shared/LayoutState'
import { Font, Radius, Space } from '../shared/Theme'
import { ChoiceBar, TextAction } from '../shared/UiParts'

@Entry
@Component
struct Index {
  @State private page: DeskPage = DeskPage.Control
  @State private active: boolean = false
  @StorageProp('pendingInvite') private pendingInvite: string = ''
  @StorageProp('language') private language: string = 'zh'
  @Provide layout: LayoutState = new LayoutState()
  @State private localIp: string = ''
  @State private localId: string = ''
  @State private idFailed: boolean = false
  private version: string = selfInfo()?.versionName ?? ''
  private previous: DeskPage = DeskPage.Control
  private request: OpenRequest = new OpenRequest()
  private book: AddressBook | undefined

  aboutToAppear(): void {
    this.refreshAddress()
    this.loadLocalId()
  }

  private refreshAddress(): void {
    this.localIp = host.addresses()[0] || ''
  }

  private async loadLocalId(): Promise<void> {
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext
      if (!this.book) { this.book = new AddressBook(context) }
      this.localId = await this.book.controllerId()
      this.idFailed = false
    } catch {
      this.idFailed = true
    }
  }

  private async copyLocalId(): Promise<void> {
    if (!this.localId) { return }
    let message = tr('已复制本机 ID')
    try {
      await writeLocalText(this.localId)
    } catch {
      message = tr('无法复制，请手动记录。')
    }
    try {
      this.getUIContext().getPromptAction().showToast({ message })
    } catch {
      // Ignore toast failures when the window is closing.
    }
  }

  private open(target: DeskPage, request: OpenRequest = new OpenRequest()): void {
    if (target === this.page || this.active) { return }
    // Never unmount an active role, even between native startup and the next UI refresh.
    if (host.status().phase !== 0 || controller.status().phase !== 0) { return }
    if (target === DeskPage.Book || target === DeskPage.Settings) {
      this.previous = this.page === DeskPage.Settings || this.page === DeskPage.Book ? DeskPage.Control : this.page
    }
    if (target === DeskPage.Control) { this.refreshAddress() }
    this.request = request
    this.page = target
  }

  onBackPress(): boolean {
    if (this.active || this.page === DeskPage.Control) { return false }
    this.open(this.page === DeskPage.Book || this.page === DeskPage.Settings ? this.previous : DeskPage.Control)
    return true
  }

  private sessionChanged(value: boolean): void {
    this.active = value
    if (value) { dismissInvite() }
  }

  private section(): DeskPage {
    if (this.page === DeskPage.Share) { return DeskPage.Control }
    if (this.page === DeskPage.Access) { return DeskPage.Standby }
    return this.page
  }

  @Builder
  Brand() {
    Row({ space: 6 }) {
      if (!this.layout.compact) {
        Image($r('app.media.app_icon')).height(30).width(30)
      }
      Column({ space: this.layout.compact ? 0 : 2 }) {
        Text(tr('开鸿无界', this.language)).fontWeight(FontWeight.Bold).fontSize(this.layout.compact ? 16 : 18).fontColor(INK)
        if (this.version) {
          Text('v' + this.version).fontSize(Font.Caption).fontColor(MUTED).maxLines(1)
        }
      }.alignItems(HorizontalAlign.Start)
    }.height(this.layout.compact ? 36 : 48).padding({ left: 4 })
  }

  @Builder
  TabItem(target: DeskPage, label: string, icon?: Resource) {
    Button({ type: ButtonType.Normal }) {
      Row({ space: this.layout.compact ? 6 : 12 }) {
        if (!this.layout.narrow && icon) {
          Image(icon).width(20).height(20).colorFilter(iconTint(this.getUIContext(), this.section() === target ? TEAL : BODY))
        }
        Text(tr(label, this.language)).maxLines(1).minFontSize(11).maxFontSize(this.layout.compact ? 14 : 16)
          .fontWeight(this.section() === target ? FontWeight.Bold : FontWeight.Regular)
          .fontColor(this.section() === target ? TEAL : BODY)
      }.width('100%').justifyContent(this.layout.compact ? FlexAlign.Center : FlexAlign.Start)
        .padding({ left: this.layout.compact ? 0 : 12, right: this.layout.compact ? 0 : 12 })
    }.hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).height(this.layout.compact ? 36 : 46)
      .width(this.layout.compact ? (target === DeskPage.Settings ? 68 : '32%') : '100%')
      .borderRadius(Radius.M)
      .backgroundColor(this.section() === target ? SOFT : Color.Transparent)
      .accessibilityText(tr(label, this.language) + (this.section() === target ? tr('，已选中') : ''))
      .onClick(() => { this.open(target) })
  }

  @Builder
  Tabs() {
    this.TabItem(DeskPage.Control, '远程协助', $r('app.media.ic_nav_control'))
    this.TabItem(DeskPage.Standby, '无人值守', $r('app.media.ic_unattended'))
    this.TabItem(DeskPage.Book, '地址簿', $r('app.media.ic_nav_book'))
  }

  @Builder
  Sidebar() {
    Column({ space: 6 }) {
      Scroll() {
        Column({ space: this.layout.tiny ? 8 : 30 }) {
          this.Brand()
          Column({ space: 6 }) {
            this.Tabs()
          }.width('100%')
        }.width('100%').alignItems(HorizontalAlign.Start)
      }.width('100%').layoutWeight(1).align(Alignment.Top).scrollBar(BarState.Auto)
      Divider().color(LINE)
      this.TabItem(DeskPage.Settings, '设置')
    }.width(188).height('100%').padding({ top: this.layout.tiny ? 8 : 22, left: 14, right: 14, bottom: 10 })
      .alignItems(HorizontalAlign.Start).backgroundColor(WASH)
      .border({ width: { right: 1 }, color: LINE })
  }

  @Builder
  Topbar() {
    Row({ space: 6 }) {
      this.Brand()
      Row() {
        this.Tabs()
      }.layoutWeight(1).justifyContent(FlexAlign.SpaceBetween)
      Divider().vertical(true).height(18).color(LINE)
      this.TabItem(DeskPage.Settings, '设置')
    }.width('100%').padding({ left: 10, right: 10, top: 5, bottom: 5 })
      .justifyContent(FlexAlign.SpaceBetween).backgroundColor(WASH)
      .border({ width: { bottom: 1 }, color: LINE })
  }

  @Builder
  ShareButton() {
    Button({ type: ButtonType.Normal }) {
      Row({ space: 7 }) {
        Image($r('app.media.ic_nav_share')).width(18).height(18).colorFilter(iconTint(this.getUIContext(), TEAL))
        Text(tr('共享本机')).fontColor(TEAL).fontSize(15).fontWeight(FontWeight.Medium)
      }
    }.hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).height(this.layout.tiny ? 34 : 38).borderRadius(9).backgroundColor(PAPER)
      .margin({ top: this.layout.short || this.layout.narrow ? 0 : 12 })
      .padding({ left: 14, right: 14 }).accessibilityText(tr('共享本机'))
      .onClick(() => { this.open(DeskPage.Share) })
  }

  @Builder
  RefreshAddress() {
    Button({ type: ButtonType.Normal }) {
      Image($r('app.media.ic_refresh')).width(16).height(16).colorFilter(iconTint(this.getUIContext(), BODY))
    }.hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).width(28).height(26).backgroundColor(Color.Transparent).borderRadius(6)
      .accessibilityText(tr('刷新本机地址')).onClick(() => { this.refreshAddress() })
  }

  @Builder
  CopyId() {
    Button({ type: ButtonType.Normal }) {
      Image($r('app.media.ic_clipboard')).width(15).height(15).colorFilter(iconTint(this.getUIContext(), BODY))
    }.hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } })
      .width(26).height(24).backgroundColor(Color.Transparent).borderRadius(6)
      .accessibilityText(tr('复制本机 ID')).onClick(() => { this.copyLocalId() })
  }

  @Builder
  IdBlock(compact: boolean) {
    Column({ space: 2 }) {
      Text(tr('本机 ID')).fontSize(compact ? Font.Caption : Font.Body).fontColor(BODY)
      Row({ space: 4 }) {
        Text(this.localId ? formatControllerId(this.localId) : (this.idFailed ? tr('暂不可用') : tr('正在准备…')))
          .fontWeight(FontWeight.Bold).fontColor(INK).maxLines(1)
          .minFontSize(13).maxFontSize(compact ? 19 : 24).textOverflow({ overflow: TextOverflow.Ellipsis })
        if (this.localId.length > 0) { this.CopyId() }
      }.alignItems(VerticalAlign.Center)
    }.alignItems(HorizontalAlign.Start)
  }

  @Builder
  IpBlock(compact: boolean) {
    Column({ space: 2 }) {
      Row({ space: 5 }) {
        Text(tr('本机 IP')).fontSize(compact ? Font.Caption : Font.Body).fontColor(BODY)
        this.RefreshAddress()
      }.alignItems(VerticalAlign.Center)
      Text(this.localIp || tr('暂无局域网地址')).fontWeight(FontWeight.Bold).fontColor(INK)
        .maxLines(1).minFontSize(14).maxFontSize(this.localIp ? (compact ? 19 : 24) : 16)
        .textOverflow({ overflow: TextOverflow.Ellipsis })
    }.alignItems(HorizontalAlign.Start)
  }

  @Builder
  LocalDevice() {
    Row({ space: Space.M }) {
      if (this.layout.tiny) {
        Column({ space: 2 }) {
          Row({ space: 6 }) {
            Text(tr('本机 ID')).fontSize(Font.Caption).fontColor(BODY)
            Text(this.localId ? formatControllerId(this.localId) : (this.idFailed ? tr('暂不可用') : tr('正在准备…')))
              .fontWeight(FontWeight.Bold).fontColor(INK).maxLines(1)
              .minFontSize(12).maxFontSize(15).layoutWeight(1)
            if (this.localId.length > 0) { this.CopyId() }
          }.width('100%')
          Row({ space: 6 }) {
            Text(tr('本机 IP')).fontSize(Font.Caption).fontColor(BODY)
            Text(this.localIp || tr('暂无地址')).fontWeight(FontWeight.Bold).fontColor(INK)
              .maxLines(1).minFontSize(12).maxFontSize(15).layoutWeight(1)
            this.RefreshAddress()
          }.width('100%')
        }.layoutWeight(1)
      } else {
        Column({ space: this.layout.short ? 4 : 8 }) {
          if (this.layout.narrow) {
            Column({ space: 6 }) {
              this.IdBlock(true)
              this.IpBlock(true)
            }.width('100%').alignItems(HorizontalAlign.Start)
          } else {
            Row({ space: 24 }) {
              this.IdBlock(this.layout.short)
              Column() { this.IpBlock(this.layout.short) }.layoutWeight(1).alignItems(HorizontalAlign.Start)
            }.width('100%').alignItems(VerticalAlign.Bottom)
          }
          if (!this.layout.short && !this.layout.narrow) { this.ShareButton() }
        }.alignItems(HorizontalAlign.Start).layoutWeight(1)
      }
      if (this.layout.short || this.layout.narrow) { this.ShareButton() }
      if (!this.layout.narrow && !this.layout.tiny) {
        Image($r('app.media.local_devices')).width(this.layout.short ? '32%' : '44%')
          .height(this.layout.short ? 76 : 152).objectFit(ImageFit.Contain).accessibilityLevel('no')
      }
    }.width('100%').padding({ left: this.layout.short || this.layout.narrow ? 16 : 30, right: this.layout.short || this.layout.narrow ? 14 : 26,
      top: this.layout.tiny ? 5 : (this.layout.short ? 8 : 16), bottom: this.layout.tiny ? 5 : (this.layout.short ? 8 : 16) })
      .borderRadius(this.layout.short ? 12 : 18).linearGradient({ angle: 110, colors: [[BANNER_START, 0], [BANNER_END, 1]] })
  }

  @Builder
  Subnavigation() {
    if (this.page === DeskPage.Share) {
      Row({ space: Space.S }) {
        if (this.layout.compact) { this.Brand() }
        TextAction({ label: tr('‹  返回远程协助'), color: BODY, onPress: () => { this.open(DeskPage.Control) } })
        if (this.layout.compact) {
          Blank()
          this.TabItem(DeskPage.Settings, '设置')
        }
      }.width('100%').constraintSize({ maxWidth: 700 }).padding({ left: 14, right: 10, top: this.layout.short ? 3 : 14 })
    } else if (this.section() === DeskPage.Standby) {
      Column() {
        ChoiceBar({ labels: [tr('本机值守'), tr('连接值守设备')], selected: this.page === DeskPage.Standby ? 0 : 1,
          onSelect: (index: number) => { this.open(index === 0 ? DeskPage.Standby : DeskPage.Access) } })
      }.width('100%').constraintSize({ maxWidth: 390 }).padding({ left: 18, right: 18, top: this.layout.short ? 8 : 20 })
    }
  }

  build() {
    Row() {
      if (!this.active && !this.layout.compact) { this.Sidebar() }
      Column() {
        if (!this.active) {
          if (this.layout.compact && this.page !== DeskPage.Share) { this.Topbar() }
          if (this.pendingInvite && this.page !== DeskPage.Control) {
            Row({ space: 8 }) {
              Text(tr('收到公钥直连邀请卡')).layoutWeight(1).fontSize(Font.Body).fontColor(INK)
              TextAction({ label: tr('忽略'), color: BODY, onPress: () => { dismissInvite() } })
              TextAction({ label: tr('查看'), onPress: () => { this.open(DeskPage.Control) } })
            }.width('100%').padding({ left: 16, right: 12 }).backgroundColor(SOFT)
          }
          this.Subnavigation()
        }
        // Keep the role component mounted while the navigation is hidden.
        Column() {
          if (this.page === DeskPage.Control) {
            ControllerPanel({ request: this.request, onSession: (value: boolean) => { this.sessionChanged(value) } }) {
              this.LocalDevice()
            }
          } else if (this.page === DeskPage.Share) {
            HostPanel({ request: this.request, onSession: (value: boolean) => { this.sessionChanged(value) } })
          } else if (this.page === DeskPage.Standby) {
            HostPanel({ request: this.request, unattended: true, onSession: (value: boolean) => { this.sessionChanged(value) } })
          } else if (this.page === DeskPage.Access) {
            ControllerPanel({ request: this.request, unattended: true, onSession: (value: boolean) => { this.sessionChanged(value) } })
          } else if (this.page === DeskPage.Settings) {
            SettingsPanel()
          } else {
            AddressBookPanel({ onOpen: (page: DeskPage, request: OpenRequest) => { this.open(page, request) } })
          }
        }.width('100%').layoutWeight(1)
      }.height('100%').layoutWeight(1)
    }.width('100%').height('100%').backgroundColor(PAPER)
      .onAreaChange((_old: Area, area: Area) => {
        this.layout = new LayoutState(Number(area.width), Number(area.height))
      })
  }
}
