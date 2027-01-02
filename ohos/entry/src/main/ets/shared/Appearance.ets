// SPDX-License-Identifier: AGPL-3.0-only
import { common, ConfigurationConstant } from '@kit.AbilityKit'
import { preferences } from '@kit.ArkData'
import { controller } from 'libentry.so'
import { BODY, INK, MUTED, PAPER, WASH, LINE, TEAL, iconTint } from './Colors'
import { Font, Radius, Space } from './Theme'
import { CLIP, SCREEN, hasGrant, managePermission, savedTarget, saveTarget, screenRestricted } from './HostPermissions'
import { ChoiceBar, DeskButton, ButtonSize, ButtonVariant } from './UiParts'
import { AboutPanel } from './AboutPanel'
import { MonitorTransparencySlider, restoreMonitorSettings, saveMonitorSettings } from '../controller/MonitorSettings'
import { tr } from './Language'

enum GeneralChoice { Theme, Language, RenderPath }

const modes: ConfigurationConstant.ColorMode[] = [
  ConfigurationConstant.ColorMode.COLOR_MODE_NOT_SET,
  ConfigurationConstant.ColorMode.COLOR_MODE_LIGHT,
  ConfigurationConstant.ColorMode.COLOR_MODE_DARK
]

export function restoreAppearance(context: common.UIAbilityContext): void {
  let language = 'zh'
  let theme = 0
  // A build can default to either path. A saved user selection takes
  // precedence only after the user explicitly changes this setting.
  let renderPath = controller.status().requestedRenderPath
  try {
    const store = preferences.getPreferencesSync(context, { name: 'appearance' })
    if (store.getSync('language', 'zh') === 'en') { language = 'en' }
    const output = store.getSync('render-path', renderPath)
    if (output === 0 || output === 1) { renderPath = output }
    const mode = store.getSync('color-mode', modes[0]) as number
    const index = modes.indexOf(mode)
    if (index > 0) {
      context.getApplicationContext().setColorMode(modes[index])
      theme = index
    }
  } catch {
    // Optional settings must never prevent the main window from opening.
  }
  AppStorage.setOrCreate('language', language)
  AppStorage.setOrCreate('theme', theme)
  AppStorage.setOrCreate('controllerRenderPath', renderPath)
  restoreMonitorSettings(context)
}

@Component
struct SettingCard {
  @Prop icon: Resource | undefined = undefined
  @Prop title: string = ''
  @Prop detail: string = ''
  @BuilderParam trailing: () => void = this.EmptyTrailing

  @Builder
  EmptyTrailing() {}

  build() {
    Row({ space: 14 }) {
      if (this.icon !== undefined) {
        Image(this.icon).width(23).height(23).colorFilter(iconTint(this.getUIContext(), TEAL)).accessibilityLevel('no')
      }
      Column({ space: 4 }) {
        Text(this.title).fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK).maxLines(2)
        if (this.detail) {
          Text(this.detail).fontSize(Font.Body).lineHeight(20).fontColor(MUTED).maxLines(3)
        }
      }.alignItems(HorizontalAlign.Start).layoutWeight(1)
      this.trailing()
    }.width('100%').padding({ left: Space.L, right: Space.L, top: 15, bottom: 15 })
      .alignItems(VerticalAlign.Center)
      .backgroundColor(PAPER).border({ width: 1, color: LINE }).borderRadius(Radius.L)
  }
}

@Component
struct ChoiceCard {
  @Prop icon: Resource | undefined = undefined
  @Prop title: string = ''
  @Prop detail: string = ''
  @Prop labels: string[] = []
  @Prop selected: number = 0
  onSelect: (index: number) => void = (_index: number) => {}

  build() {
    Column({ space: Space.M }) {
      Row({ space: 14 }) {
        if (this.icon !== undefined) {
          Image(this.icon).width(23).height(23).colorFilter(iconTint(this.getUIContext(), TEAL)).accessibilityLevel('no')
        }
        Column({ space: 4 }) {
          Text(this.title).fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK)
          if (this.detail) {
            Text(this.detail).fontSize(Font.Body).lineHeight(20).fontColor(MUTED)
          }
        }.alignItems(HorizontalAlign.Start).layoutWeight(1)
      }.width('100%')
      ChoiceBar({ labels: this.labels, selected: this.selected, onSelect: this.onSelect })
    }.width('100%').padding(Space.L).alignItems(HorizontalAlign.Start)
      .backgroundColor(PAPER).border({ width: 1, color: LINE }).borderRadius(Radius.L)
  }
}

@Component
export struct SettingsPanel {
  @StorageLink('language') private language: string = 'zh'
  @StorageLink('theme') private theme: number = 0
  @StorageLink('controllerRenderPath') private renderPath: number = 0
  @StorageLink('streamMonitorVisible') private showMonitor: boolean = true
  @State private tab: number = 0
  @State private tabLabels: string[] = []
  @State private saving: boolean = false
  @State private message: string = ''
  @StorageProp('permissionRefresh') @Watch('refreshPermissions') private refreshId: number = 0
  @State private unavailable: boolean = false
  @State private screenGranted: boolean = false
  @State private clipGranted: boolean = false
  @State private savedId: string = ''
  @State private managing: boolean = false
  @State private accessNote: string = ''

  private refreshPermissions(): void {
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    this.screenGranted = hasGrant(ctx, SCREEN)
    this.unavailable = !this.screenGranted && screenRestricted()
    this.clipGranted = hasGrant(ctx, CLIP)
    this.savedId = savedTarget(ctx)
  }

  private async manage(screen: boolean): Promise<void> {
    if (this.managing) { return }
    this.accessNote = ''
    this.managing = true
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      if (hasGrant(ctx, screen ? SCREEN : CLIP)) {
        this.accessNote = tr('如需撤销，请在系统设置的应用权限管理中关闭对应权限。')
        return
      }
      if (!await managePermission(ctx, screen)) {
        this.accessNote = screen ? tr('此系统未提供免确认入口，仍可在共享时确认录屏。') :
          tr('请在系统设置中管理剪贴板权限。')
      }
    } catch {
      this.accessNote = tr('请稍后重试。')
    } finally {
      this.refreshPermissions()
      this.managing = false
    }
  }

  private forget(): void {
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    this.accessNote = saveTarget(ctx, '') ? tr('已清除同步偏好，系统权限保持不变。') : tr('无法保存设置，请重试。')
    this.refreshPermissions()
  }

  aboutToAppear(): void {
    this.updateTabLabels()
    this.refreshPermissions()
  }

  private updateTabLabels(): void {
    this.tabLabels = [tr('常规', this.language), tr('安全', this.language),
      tr('使用指南', this.language), tr('关于', this.language)]
  }

  private async select(index: number, choice: GeneralChoice): Promise<void> {
    if (this.saving) { return }
    this.saving = true
    this.message = ''
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext
      const store = preferences.getPreferencesSync(context, { name: 'appearance' })
      if (choice === GeneralChoice.Language) {
        this.language = index === 1 ? 'en' : 'zh'
        this.updateTabLabels()
        store.putSync('language', this.language)
      } else if (choice === GeneralChoice.RenderPath) {
        this.renderPath = index === 1 ? 1 : 0
        store.putSync('render-path', this.renderPath)
      } else {
        context.getApplicationContext().setColorMode(modes[index])
        this.theme = index
        store.putSync('color-mode', modes[index])
      }
      await store.flush()
    } catch {
      this.message = tr('无法保存设置，请重试。', this.language)
    } finally {
      this.saving = false
    }
  }

  @Builder
  EnabledBadge() {
    Text(tr('已启用', this.language)).fontSize(Font.Body).fontColor(TEAL).fontWeight(FontWeight.Medium)
  }

  @Builder
  OnDemandBadge() {
    Text(tr('按需授权', this.language)).fontSize(Font.Body).fontColor(TEAL).fontWeight(FontWeight.Medium)
  }

  @Builder
  TabBar() {
    Row({ space: 28 }) {
      ForEach(this.tabLabels, (label: string, index: number) => {
        Text(label).fontSize(15)
          .fontWeight(this.tab === index ? FontWeight.Bold : FontWeight.Regular)
          .fontColor(this.tab === index ? TEAL : BODY)
          .padding({ left: 2, right: 2, bottom: 8 })
          .border({ width: { bottom: 2 }, color: this.tab === index ? TEAL : Color.Transparent })
          .onClick(() => { this.tab = index; if (index === 1) { this.refreshPermissions() } })
          .accessibilityText(label + (this.tab === index ? tr('，已选中', this.language) : ''))
      }, (label: string, index: number) => index.toString() + ':' + label)
    }.width('100%').padding({ left: 2, right: 2 })
      .border({ width: { bottom: 1 }, color: LINE })
  }

  @Builder
  MonitorCard() {
    Column({ space: Space.S }) {
      Row({ space: 14 }) {
        Image($r('app.media.ic_nav_control')).width(23).height(23)
          .colorFilter(iconTint(this.getUIContext(), TEAL)).accessibilityLevel('no')
        Column({ space: 4 }) {
          Text(tr('远程桌面监控', this.language)).fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK)
          Text(tr('在远程桌面右下角显示帧率、码率和网络延迟等信息。', this.language))
            .fontSize(Font.Body).lineHeight(20).fontColor(MUTED)
        }.alignItems(HorizontalAlign.Start).layoutWeight(1)
        Toggle({ type: ToggleType.Switch, isOn: this.showMonitor })
          .id('monitor-visible').selectedColor(TEAL).accessibilityText(tr('远程桌面监控', this.language))
          .onChange((visible: boolean) => {
            if (this.showMonitor === visible) { return }
            this.showMonitor = visible
            saveMonitorSettings(this.getUIContext())
          })
      }.width('100%')
      MonitorTransparencySlider()
    }.width('100%').padding(Space.L).backgroundColor(PAPER)
      .border({ width: 1, color: LINE }).borderRadius(Radius.L)
  }

  @Builder
  GeneralTab() {
    Column({ space: Space.M }) {
      this.MonitorCard()
      ChoiceCard({
        icon: $r('app.media.ic_nav_control'),
        title: tr('远程画面输出', this.language),
        detail: tr('下次连接生效。直渲染可减少 H.264 画面复制，VP8 自动使用兼容模式。若画面异常，请切回兼容模式。', this.language),
        labels: [tr('兼容模式', this.language), tr('优先直渲染', this.language)],
        selected: this.renderPath,
        onSelect: (index: number) => { this.select(index, GeneralChoice.RenderPath) }
      })
      ChoiceCard({
        icon: $r('app.media.ic_diagnostics'),
        title: tr('软件主题', this.language),
        detail: tr('跟随系统、浅色或深色显示。', this.language),
        labels: [tr('跟随系统', this.language), tr('浅色', this.language), tr('深色', this.language)],
        selected: this.theme,
        onSelect: (index: number) => { this.select(index, GeneralChoice.Theme) }
      })
      ChoiceCard({
        icon: $r('app.media.ic_contacts'),
        title: tr('界面语言', this.language),
        detail: tr('设置界面显示语言。', this.language),
        labels: ['简体中文', 'English'],
        selected: this.language === 'en' ? 1 : 0,
        onSelect: (index: number) => { this.select(index, GeneralChoice.Language) }
      })
      if (this.message) { Text(this.message).fontSize(Font.Body).fontColor(BODY) }
    }.width('100%')
  }

  @Builder
  SecurityTab() {
    Column({ space: Space.M }) {
      SettingCard({
        icon: $r('app.media.ic_nav_share'),
        title: tr('屏幕录制免重复确认'),
        detail: this.screenGranted ? tr('系统已允许。共享仍需在本机主动开启。') :
          (this.unavailable ? tr('此系统未提供免确认入口，仍可在共享时确认录屏。') :
          tr('未开启。支持的设备可在系统设置中允许，否则每次共享时确认。'))
      }) {
        DeskButton({ label: this.unavailable ? tr('按次确认') : (this.screenGranted ? tr('撤销说明') : tr('系统设置')), variant: ButtonVariant.Secondary,
          buttonSize: ButtonSize.S, ready: !this.managing && !this.unavailable, onPress: () => { this.manage(true) } })
      }
      SettingCard({
        icon: $r('app.media.ic_clipboard'),
        title: tr('读取剪贴板'),
        detail: this.clipGranted ? tr('当前已允许。若选择了仅本次允许，权限失效后需要重新确认。') :
          tr('未授权。拒绝授权后仍可手动发送。')
      }) {
        DeskButton({ label: this.clipGranted ? tr('撤销说明') : tr('获取剪贴板授权'), variant: ButtonVariant.Secondary,
          buttonSize: ButtonSize.S, ready: !this.managing, onPress: () => { this.manage(false) } })
      }
      if (this.accessNote) { Text(this.accessNote).fontSize(Font.Body).fontColor(BODY).width('100%') }
      SettingCard({
        icon: $r('app.media.ic_unattended'),
        title: tr('自动同步偏好'),
        detail: this.savedId ? tr('已记住主控 ID ') + this.savedId + tr('。每轮值守仍需本机开启。') :
          tr('在加密值守确认页勾选记住主控，可在重连时恢复同步。')
      }) {
        if (this.savedId) {
          DeskButton({ label: tr('清除偏好'), variant: ButtonVariant.Secondary,
            buttonSize: ButtonSize.S, onPress: () => { this.forget() } })
        }
      }
      SettingCard({
        icon: $r('app.media.ic_diagnostics'),
        title: tr('端到端加密', this.language),
        detail: tr('公钥直连与自建中继强制 KX v1 与 Ed25519 验签，失败即拒连，绝不降级明文。', this.language)
      }) { this.EnabledBadge() }
      SettingCard({
        icon: $r('app.media.ic_unattended'),
        title: tr('无人值守护栏', this.language),
        detail: tr('可选授权时长与 6 位随机访问码；锁屏、熄屏、撤权或退出应用立即销毁访问码。', this.language)
      }) { this.EnabledBadge() }
      SettingCard({
        icon: $r('app.media.ic_clipboard'),
        title: tr('剪贴板边界', this.language),
        detail: tr('每条纯文本最多 8 KiB。局域网直连未加密，断开后不恢复自动发送。', this.language)
      }) { this.OnDemandBadge() }
    }.width('100%')
  }

  @Builder
  GuideTab() {
    Column({ space: Space.M }) {
      SettingCard({
        icon: $r('app.media.ic_nav_control'),
        title: tr('控制远端', this.language),
        detail: tr('填入对方的设备 ID 或 IP 地址和连接码，点击「开始远控」。', this.language)
      })
      SettingCard({
        icon: $r('app.media.ic_nav_share'),
        title: tr('共享本机', this.language),
        detail: tr('将一次性连接码发给对方，核实身份后再同意共享屏幕。', this.language)
      })
      SettingCard({
        icon: $r('app.media.ic_device_bookmark'),
        title: tr('跨设备邀请', this.language),
        detail: tr('在「共享本机」选「公钥直连」，选择可信设备或复制邀请卡。主控核对公钥后填入，另行输入连接码。', this.language)
      })
      SettingCard({
        icon: $r('app.media.ic_unattended'),
        title: tr('无人值守', this.language),
        detail: tr('指定主控 ID 和授权时长，按提示开启。可随时结束值守。', this.language)
      })
      SettingCard({
        icon: $r('app.media.ic_nav_book'),
        title: tr('地址簿', this.language),
        detail: tr('管理常用设备、联系人和自建服务器，查看值守记录。', this.language)
      })
      SettingCard({
        icon: $r('app.media.ic_shield_lock'),
        title: tr('连接安全', this.language),
        detail: tr('局域网直连未加密。需要加密时，选择公钥直连或自建中继。', this.language)
      })
    }.width('100%')
  }

  build() {
    Scroll() {
      Column({ space: Space.M }) {
        Text(tr('设置', this.language)).fontSize(28).fontWeight(FontWeight.Bold).fontColor(INK)
          .width('100%').padding({ left: 2 })
        this.TabBar()
        if (this.tab === 0) {
          this.GeneralTab()
        } else if (this.tab === 1) {
          this.SecurityTab()
        } else if (this.tab === 2) {
          this.GuideTab()
        } else {
          AboutPanel({ language: this.language })
        }
      }.width('100%').constraintSize({ maxWidth: 720 })
        .alignItems(HorizontalAlign.Start).padding({ left: Space.XL, right: Space.XL, top: Space.L, bottom: Space.XL })
    }.align(Alignment.Top).width('100%').height('100%').backgroundColor(WASH).scrollBar(BarState.Auto)
  }
}
