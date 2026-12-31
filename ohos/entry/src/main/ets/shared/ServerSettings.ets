// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from './Language'
import { controller } from 'libentry.so'
import { AddressBook, ServerProfile } from './DeskStore'
import { TEAL, SOFT, BODY, MUTED, PAPER, WASH, iconTint } from './Colors'
import { DeskField, Notice, TextAction, DeskButton, ButtonVariant, ButtonSize } from './UiParts'

@Component
export struct ServerSettings {
  @Link profile: ServerProfile
  @Link profiles: ServerProfile[]
  @Link expanded: boolean
  book?: AddressBook
  adding: boolean = false
  onSelect: () => void = () => {}
  @State private saving: boolean = false
  @State private error: string = ''

  private caption(): string {
    if (this.adding) { return tr('添加服务器') }
    if (!this.profile.hbbs) { return tr('设备 ID 需要自建中继') }
    return (this.profile.name ? this.profile.name + '  ·  ' : '') + this.profile.hbbs
  }

  private select(item: ServerProfile): void {
    this.profile = new ServerProfile(item)
    this.error = ''
    this.expanded = false
    this.onSelect()
  }

  private async save(): Promise<void> {
    if (!this.book || this.saving) { return }
    const entry = new ServerProfile()
    entry.name = this.profile.name.trim()
    entry.hbbs = this.profile.hbbs.trim()
    entry.hbbr = this.profile.hbbr.trim()
    entry.key = this.profile.key.trim()
    if (!entry.name) { this.error = tr('请填写服务器名称。'); return }
    const rc = controller.validateServer(entry.hbbs, entry.hbbr, entry.key)
    if (rc !== 0) {
      this.error = rc === 1 ? tr('请检查服务器地址和端口。') : tr('请填写服务器的完整公钥。')
      return
    }
    const list = this.profiles.filter((item: ServerProfile) => item.name !== entry.name)
    if (list.length >= 12) { this.error = tr('最多保存 12 组服务器，请先在地址簿移除一组。'); return }
    list.unshift(entry)
    this.getUIContext().getFocusController().clearFocus()
    this.saving = true
    try {
      await this.book.saveServers(list)
      this.profiles = list
      this.expanded = false
      this.getUIContext().getPromptAction().showToast({ message: tr('已保存服务器配置') })
    } catch { this.error = tr('无法保存服务器配置。') }
    finally { this.saving = false }
  }

  build() {
    Column({ space: 12 }) {
      Row({ space: 8 }) {
        Image($r('app.media.ic_server_relay')).width(18).height(18).colorFilter(iconTint(this.getUIContext(), MUTED))
        Text(this.caption()).fontSize(14).fontColor(BODY).maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis }).layoutWeight(1)
        TextAction({ label: this.adding ? tr('取消') : (this.expanded ? tr('收起') : tr('配置服务器')), onPress: () => {
          this.error = ''
          this.expanded = !this.expanded
        } })
      }.width('100%')
      if (this.expanded) {
        if (!this.adding && this.profiles.length > 0) {
          Scroll() {
            Row({ space: 8 }) {
              ForEach(this.profiles, (item: ServerProfile) => {
                Button(item.name, { type: ButtonType.Normal }).hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).height(34).borderRadius(8)
                  .fontSize(14).fontColor(TEAL).backgroundColor(this.profile.name === item.name ? SOFT : PAPER)
                  .onClick(() => { this.select(item) })
              }, (item: ServerProfile) => item.name + item.hbbs + item.hbbr + item.key)
            }
          }.scrollable(ScrollDirection.Horizontal).width('100%').align(Alignment.Start).scrollBar(BarState.Auto)
        }
        DeskField({ value: this.profile.hbbs, hint: tr('会合服务器 hbbs，默认端口 21116'), limit: 260,
          onEdit: (v: string) => { this.profile.hbbs = v } })
        DeskField({ value: this.profile.hbbr, hint: tr('中继 hbbr，留空使用同一主机的 21117'), limit: 260,
          onEdit: (v: string) => { this.profile.hbbr = v } })
        DeskField({ value: this.profile.key, hint: tr('服务器公钥 id_ed25519.pub'), limit: 64,
          onEdit: (v: string) => { this.profile.key = v } })
        if (this.book) {
          Row({ space: 10 }) {
            Column() {
              DeskField({ value: this.profile.name, hint: this.adding ? tr('服务器名称') : tr('配置名称（保存时填写）'), limit: 24,
                onEdit: (v: string) => { this.profile.name = v } })
            }.layoutWeight(1)
            DeskButton({ label: tr('保存配置'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M, ready: !this.saving,
              onPress: () => { this.save() } })
          }.width('100%')
        }
        if (this.error) { Notice({ text: this.error, error: true }) }
      }
    }.width('100%').padding({ left: 14, right: 10, top: 6, bottom: this.expanded ? 14 : 6 })
      .backgroundColor(WASH).borderRadius(12)
  }
}
