// SPDX-License-Identifier: AGPL-3.0-only
import { pasteboard } from '@kit.BasicServicesKit'
import { util } from '@kit.ArkTS'
import { TEAL, SOFT, WARNING, WARNING_SOFT, RED, DANGER_SOFT, INK, BODY, MUTED, PAPER, WASH, LINE, ON_PRIMARY, iconTint } from './Colors'
import { Font, Radius, Space } from './Theme'

@Component
export struct PasteTextButton {
  onPaste: (text: string) => void = (_text: string) => {}
  onError: (message: string) => void = (_message: string) => {}
  private active: boolean = true

  aboutToDisappear(): void {
    this.active = false
  }

  private async paste(): Promise<void> {
    try {
      const data = await pasteboard.getSystemPasteboard().getData()
      if (!this.active) { return }
      const text = data.hasType(pasteboard.MIMETYPE_TEXT_PLAIN) ? data.getPrimaryText() : ''
      if (!text) {
        this.onError('剪贴板中没有纯文本。')
      } else if (text.length > 8192 || util.TextEncoder.create().encodeInto(text).length > 8192) {
        this.onError('文本超过 8 KiB，请缩短后再发送。')
      } else {
        this.onPaste(text)
      }
    } catch {
      if (this.active) { this.onError('读取剪贴板失败，请手动粘贴。') }
    }
  }

  build() {
    PasteButton()
      .onClick((_event: ClickEvent, result: PasteButtonOnClickResult) => {
        if (result === PasteButtonOnClickResult.SUCCESS) { this.paste() }
        else { this.onError('未获剪贴板读取许可，请手动粘贴。') }
      })
  }
}

@Component
export struct PanelHeading {
  @Prop text: string = ''

  build() {
    Text(this.text).fontSize(21).fontWeight(FontWeight.Bold).fontColor(INK)
  }
}

@Component
export struct PanelNote {
  @Prop text: string = ''

  build() {
    Text(this.text).fontSize(Font.Body).fontColor(MUTED).lineHeight(21).width('100%')
  }
}

@Component
export struct DetailRow {
  @Prop label: string = ''
  @Prop value: string = ''
  @Prop compact: boolean = false

  build() {
    Row({ space: Space.M }) {
      Text(this.label).fontSize(this.compact ? 13 : 14).fontColor(MUTED)
      Text(this.value).fontSize(this.compact ? 13 : 14).fontWeight(FontWeight.Medium)
        .fontColor(INK).layoutWeight(1).textAlign(TextAlign.End)
    }.width('100%').constraintSize({ minHeight: this.compact ? 22 : 24 })
  }
}

@Component
export struct ChoiceBar {
  @Prop labels: string[] = []
  @Prop selected: number = 0
  onSelect: (index: number) => void = (_index: number) => {}

  build() {
    Row({ space: Space.XS }) {
      ForEach(this.labels, (name: string, index: number) => {
        Button(name, { type: ButtonType.Normal })
          .layoutWeight(1).fontSize(Font.Body).padding({ left: 3, right: 3 }).height(36).borderRadius(Radius.S)
          .backgroundColor(this.selected === index ? PAPER : Color.Transparent)
          .fontColor(this.selected === index ? TEAL : BODY)
          .fontWeight(this.selected === index ? FontWeight.Bold : FontWeight.Normal)
          .accessibilityText(name + (this.selected === index ? '，已选中' : ''))
          .onClick(() => { if (this.selected !== index) { this.onSelect(index) } })
      }, (name: string, index: number) => index.toString() + ':' + name)
    }.padding(4).borderRadius(11).backgroundColor(WASH).width('100%')
  }
}

@Component
export struct DeskField {
  @Prop value: string = ''
  @Prop hint: string = ''
  @Prop label: string = ''
  @Prop limit: number = 128
  @Prop dense: boolean = false
  @Prop kind: InputType = InputType.Normal
  @State private focused: boolean = false
  onEdit: (value: string) => void = (_value: string) => {}
  onDone: () => void = () => {}

  build() {
    Column({ space: Space.S }) {
      if (this.label && !this.dense) {
        Text(this.label).fontSize(Font.Body).fontColor(BODY).fontWeight(FontWeight.Medium)
      }
      TextInput({ text: this.value, placeholder: this.hint })
        .type(this.kind).enableAutoFill(false).maxLength(this.limit).height(this.dense ? 42 : 48).width('100%')
        .fontSize(this.dense ? 14 : 16).fontColor(INK).placeholderColor(MUTED).backgroundColor(PAPER)
        .border({ color: this.focused ? TEAL : LINE, width: 1, radius: 10 })
        .padding({ left: 14, right: 12 })
        .caretColor(TEAL).accessibilityText(this.label || this.hint)
        .onFocus(() => { this.focused = true })
        .onBlur(() => { this.focused = false })
        .onChange((value: string) => { this.onEdit(value) })
        .onSubmit(() => { this.onDone() })
    }.width('100%').alignItems(HorizontalAlign.Start)
  }
}

@Component
export struct TextAction {
  @Prop label: string = ''
  @Prop color: Resource = TEAL
  @Prop selected: boolean = false
  icon?: Resource = undefined
  onPress: () => void = () => {}

  build() {
    Button({ type: ButtonType.Normal }) {
      Row({ space: 5 }) {
        if (this.icon !== undefined) {
          Image(this.icon).width(16).height(16).colorFilter(iconTint(this.getUIContext(), this.color))
        }
        Text(this.label).fontSize(Font.Body).fontColor(this.color).fontWeight(FontWeight.Medium)
      }
    }.height(36).padding({ left: 6, right: 6 }).borderRadius(Radius.S)
      .backgroundColor(this.selected ? SOFT : Color.Transparent).accessibilityText(this.label)
      .onClick(() => { this.onPress() })
  }
}

@Component
export struct MainAction {
  @Prop label: string = ''
  @Prop ready: boolean = true
  @Prop dense: boolean = false
  onPress: () => void = () => {}

  build() {
    Button(this.label, { type: ButtonType.Normal }).width('100%').height(this.dense ? 40 : 46)
      .fontSize(Font.BodyL).fontWeight(FontWeight.Medium).fontColor(ON_PRIMARY).backgroundColor(TEAL)
      .borderRadius(Radius.M).enabled(this.ready).onClick(() => { this.onPress() })
  }
}

@Component
export struct Notice {
  @Prop text: string = ''
  @Prop error: boolean = false

  build() {
    Text(this.text).fontSize(Font.Body).lineHeight(20).fontColor(this.error ? RED : TEAL)
      .width('100%').padding({ left: 14, right: 14, top: 9, bottom: 9 }).borderRadius(9)
      .backgroundColor(this.error ? DANGER_SOFT : SOFT)
  }
}

@Component
export struct LanConfirmation {
  @Link accepted: boolean
  @Prop dense: boolean = false

  build() {
    Row({ space: Space.S }) {
      Checkbox().shape(CheckBoxShape.ROUNDED_SQUARE).margin(2).select(this.accepted).selectedColor(TEAL).width(19).height(19)
        .accessibilityText('确认仅在可信局域网内使用')
        .onChange((checked: boolean) => { this.accepted = checked })
      Text(this.dense ? '屏幕和键鼠未加密，我确认仅在可信局域网使用。' :
        '屏幕和键鼠数据未加密。我确认仅在可信局域网内使用。')
        .fontSize(this.dense ? 13 : 14).fontColor(WARNING).lineHeight(21).layoutWeight(1)
        .onClick(() => { this.accepted = !this.accepted })
    }.width('100%').padding(this.dense ? 6 : 10).backgroundColor(WARNING_SOFT).borderRadius(Radius.M)
  }
}
