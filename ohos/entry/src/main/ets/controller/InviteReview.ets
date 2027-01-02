// SPDX-License-Identifier: AGPL-3.0-only
import { BODY, INK, TEAL, SOFT, RED, DANGER_SOFT, iconTint } from '../shared/Colors'
import { tr } from '../shared/Language'
import { LayoutState } from '../shared/LayoutState'
import { timeLeft } from '../shared/TimeLeft'
import { PeerBookmark, formatControllerId } from '../shared/DeskStore'
import { InviteCard } from '../shared/InviteCard'
import { InviteKey } from '../shared/InviteKey'
import { checkPin, currentInvite, dismissInvite, PinCheck } from '../shared/InviteInbox'
import { DeskButton, ButtonSize, ButtonVariant, TextAction } from '../shared/UiParts'

@Component
export struct InviteReview {
  @Consume layout: LayoutState
  @StorageProp('deskForeground') @Watch('trackTime') private foreground: boolean = true
  @Prop @Watch('review') value: string = ''
  @Prop @Watch('review') bookmarks: PeerBookmark[] = []
  @Prop @Watch('review') accepted: InviteCard = new InviteCard()
  @Prop pinsReady: boolean = false
  onUse: (value: string) => void = (_value: string) => {}
  onCancel: () => void = () => {}
  @State private card: InviteCard = new InviteCard()
  @State private pin: PinCheck = PinCheck.New
  @State private seconds: number = 0
  private timer: number = -1

  aboutToAppear(): void {
    this.review()
    this.trackTime()
  }

  aboutToDisappear(): void { clearInterval(this.timer) }

  private trackTime(): void {
    clearInterval(this.timer)
    if (!this.foreground) { return }
    this.tick()
    this.timer = setInterval(() => { this.tick() }, 1000)
  }

  private tick(): void {
    this.seconds = Math.max(0, Math.ceil((this.card.expires - Date.now()) / 1000))
  }

  private review(): void {
    const card = this.accepted.expires ? this.accepted : currentInvite(this.value)
    if (!card) { this.card = new InviteCard(); return }
    this.card = card
    this.pin = checkPin(card, this.bookmarks)
    this.tick()
  }

  build() {
    if (this.card.peerId) {
      Column({ space: this.layout.tiny ? 4 : 10 }) {
        Row({ space: 8 }) {
          Image(this.pin === PinCheck.Conflict ? $r('app.media.ic_warning') : $r('app.media.ic_nav_share'))
            .width(18).height(18).colorFilter(iconTint(this.getUIContext(), this.pin === PinCheck.Conflict ? RED : TEAL))
          Text(tr('公钥直连邀请卡')).minFontSize(13).maxFontSize(17).maxLines(2)
            .fontWeight(FontWeight.Bold).fontColor(INK).layoutWeight(1)
          Text(timeLeft(this.seconds)).fontSize(14).fontFamily('monospace').fontColor(this.seconds <= 30 ? RED : TEAL)
            .accessibilityText(tr('剩余时间') + ' ' + timeLeft(this.seconds))
          TextAction({ label: this.accepted.expires ? tr('取消') : tr('忽略'), color: BODY,
            onPress: () => {
              if (this.accepted.expires) { this.onCancel() }
              else { dismissInvite() }
            } })
        }.width('100%')
        Flex({ wrap: FlexWrap.Wrap }) {
          Text('ID  ' + formatControllerId(this.card.peerId)).fontSize(this.layout.tiny ? 14 : 17)
            .fontWeight(FontWeight.Medium).fontColor(INK).margin({ right: 20 })
          Text(this.card.address).fontSize(this.layout.tiny ? 14 : 17).fontColor(BODY)
        }.width('100%')
        InviteKey({ publicKey: this.card.publicKey })
        if (!this.pinsReady) {
          Text(tr('无法读取地址簿，暂时无法核对邀请卡。')).fontSize(14).lineHeight(20).fontColor(RED)
        } else if (this.pin === PinCheck.Conflict) {
          Text(tr('公钥与已收藏设备不一致，已阻止填入。请向机主核实设备身份。'))
            .fontSize(14).lineHeight(20).fontColor(RED)
        } else if (!this.accepted.expires) {
          Text(this.pin === PinCheck.Match ? tr('与已收藏的设备 ID 和公钥一致。仍需单独输入连接码。') :
            tr('请通过可信渠道与机主核对完整公钥。填入后仍需输入连接码。'))
            .fontSize(this.layout.tiny ? 13 : 14).lineHeight(this.layout.tiny ? 18 : 20).fontColor(BODY)
          DeskButton({ label: tr('已核对，填入连接信息'), variant: ButtonVariant.Primary, buttonSize: ButtonSize.M,
            span: this.layout.narrow ? '100%' : undefined, ready: this.seconds > 0, onPress: () => { this.onUse(this.value) } })
        }
      }.width('100%').alignItems(HorizontalAlign.Start).backgroundColor(this.pin === PinCheck.Conflict ? DANGER_SOFT : SOFT)
        .padding(this.layout.tiny ? 8 : 16).borderRadius(12)
    }
  }
}
