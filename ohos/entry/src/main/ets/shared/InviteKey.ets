// SPDX-License-Identifier: AGPL-3.0-only
import { BODY, INK } from './Colors'
import { tr } from './Language'
import { LayoutState } from './LayoutState'

// Compare the same full key on both displays. A narrow window gets two
// balanced lines. Copy, validation and connection always use the raw key.
@Component
export struct InviteKey {
  @Consume layout: LayoutState
  @Prop publicKey: string = ''
  build() {
    Row({ space: 10 }) {
      Text(tr('设备公钥')).fontColor(BODY).fontSize(13)
      Text(this.layout.narrow ? this.publicKey.slice(0, 22) + '\n' + this.publicKey.slice(22) : this.publicKey)
        .fontFamily('monospace').fontSize(this.layout.tiny ? 13 : 15).fontColor(INK)
        .wordBreak(WordBreak.BREAK_ALL).layoutWeight(1).accessibilityText(this.publicKey)
    }.width('100%').alignItems(VerticalAlign.Top)
  }
}
