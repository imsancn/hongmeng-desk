// SPDX-License-Identifier: AGPL-3.0-only
import { common } from '@kit.AbilityKit'
import { BODY, INK, TEAL, WASH, LINE, iconTint } from '../shared/Colors'
import { tr } from '../shared/Language'
import { TextAction, PanelNote } from '../shared/UiParts'
import { allowPicker, ambiguousPeer, onlinePeers, supportsTrustedDevices, TrustedPeer } from './TrustedDevices'

@Component
export struct InvitePicker {
  @Link selected: TrustedPeer
  @State private loading: boolean = false
  @State private peers: TrustedPeer[] = []
  @State private note: string = ''
  private active: boolean = true

  aboutToDisappear(): void {
    this.active = false
    this.peers = []
  }

  private async load(): Promise<void> {
    if (this.loading) { return }
    this.note = ''
    this.peers = []
    if (!supportsTrustedDevices()) {
      this.note = tr('系统未提供分布式设备管理。生成连接码后可复制邀请卡。')
      return
    }
    this.loading = true
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      const allowed = await allowPicker(ctx)
      if (!this.active) { return }
      if (!allowed) {
        this.note = tr('未获分布式数据同步权限。可在系统设置中允许，或生成连接码后复制邀请卡。')
        return
      }
      const list = await onlinePeers(ctx)
      if (!this.active) { return }
      this.peers = list
      if (!list.length) { this.note = tr('暂无在线可信设备。请检查系统组网，或生成连接码后复制邀请卡。') }
    } catch {
      if (this.active) { this.note = tr('暂时无法读取设备列表。生成连接码后可复制邀请卡。') }
    } finally {
      if (this.active) { this.loading = false }
    }
  }

  build() {
    Column({ space: 6 }) {
      Row({ space: 6 }) {
        Image($r('app.media.ic_nav_control')).width(18).height(18).colorFilter(iconTint(this.getUIContext(), TEAL))
        Text(tr('跨设备邀请')).fontSize(15).fontWeight(FontWeight.Medium).fontColor(INK).layoutWeight(1)
        if (this.loading) {
          LoadingProgress().width(22).height(32).color(TEAL)
        } else if (this.selected.networkId) {
          TextAction({ label: tr('取消选择'), color: BODY, onPress: () => { this.selected = new TrustedPeer() } })
        } else {
          TextAction({ label: this.peers.length || this.note ? tr('刷新设备') : tr('选择可信设备'),
            onPress: () => { this.load() } })
        }
      }.width('100%')
      if (this.selected.networkId) {
        Text(this.selected.label).fontSize(16).fontWeight(FontWeight.Medium).fontColor(TEAL).wordBreak(WordBreak.BREAK_ALL)
        PanelNote({ text: tr('下一步可向这台设备发送邀请卡。连接码请单独告知对方。') })
      } else {
        PanelNote({ text: this.note || tr('可选。两台设备均需安装开鸿无界，且私网互通。邀请卡只含地址、设备 ID、公钥和有效期。') })
      }
      if (this.peers.length > 0) {
        Scroll() {
          Column() {
            ForEach(this.peers, (peer: TrustedPeer) => {
              Divider().color(LINE)
              Button({ type: ButtonType.Normal }) {
                Row({ space: 8 }) {
                  Text(peer.label).layoutWeight(1).fontColor(INK).fontSize(15)
                    .wordBreak(WordBreak.BREAK_ALL)
                  Text(ambiguousPeer(this.peers, peer) ? tr('请区分设备名') : tr('选择')).fontColor(TEAL).fontSize(14)
                }.width('100%')
              }.backgroundColor(Color.Transparent).width('100%').constraintSize({ minHeight: 40 })
                .enabled(!ambiguousPeer(this.peers, peer))
                .hoverEffect(HoverEffect.Highlight).accessibilityText(peer.label + ' ' +
                  (ambiguousPeer(this.peers, peer) ? tr('请区分设备名') : tr('选择')))
                .onClick(() => { this.selected = peer; this.peers = [] })
            }, (peer: TrustedPeer) => peer.networkId)
          }.width('100%')
        }.width('100%').constraintSize({ maxHeight: 176 }).scrollBar(BarState.Auto)
      }
    }.width('100%').alignItems(HorizontalAlign.Start).padding(12).borderRadius(10).backgroundColor(WASH)
  }
}
