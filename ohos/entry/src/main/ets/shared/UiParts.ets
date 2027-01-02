// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from './Language'
import { pasteboard } from '@kit.BasicServicesKit'
import { fitsClipboard, SyncMode } from './ClipboardSync'
import { TEAL, SOFT, WARNING, WARNING_SOFT, RED, DANGER_SOFT, INK, BODY, MUTED, PAPER, WASH, LINE, ON_PRIMARY, ON_DANGER, iconTint } from './Colors'
import { Font, Radius, Space } from './Theme'

export enum ButtonVariant { Primary, Secondary, Danger, Ghost }
export enum ButtonSize { L = 46, M = 40, S = 32 }

@Extend(Button)
function deskInteraction() {
  .hoverEffect(HoverEffect.Highlight)
  .stateStyles({
    normal: { .border({ width: 0, radius: Radius.M }) },
    pressed: { .opacity(0.82) },
    focused: { .border({ width: 2, color: BODY, radius: Radius.M }) }
  })
}

@Component
export struct DeskButton {
  @Prop label: string = ''
  @Prop variant: ButtonVariant = ButtonVariant.Secondary
  @Prop buttonSize: ButtonSize = ButtonSize.M
  @Prop ready: boolean = true
  @Prop span: Length | undefined = undefined
  @Prop selected: boolean = false
  onPress: () => void = () => {}

  private buttonBackground(): ResourceColor {
    if (this.variant === ButtonVariant.Primary) { return TEAL }
    if (this.variant === ButtonVariant.Danger) { return RED }
    if (this.variant === ButtonVariant.Ghost) { return Color.Transparent }
    return this.selected ? SOFT : WASH
  }

  private buttonForeground(): Resource {
    if (this.variant === ButtonVariant.Primary) { return ON_PRIMARY }
    if (this.variant === ButtonVariant.Danger) { return ON_DANGER }
    return this.variant === ButtonVariant.Ghost ? BODY : TEAL
  }

  build() {
    Button(this.label, { type: ButtonType.Normal })
      .height(this.buttonSize).width(this.span).padding({ left: Space.M, right: Space.M })
      .fontSize(this.buttonSize === ButtonSize.L ? Font.BodyL : Font.Body)
      .fontWeight(FontWeight.Medium).borderRadius(Radius.M)
      .backgroundColor(this.buttonBackground()).fontColor(this.buttonForeground())
      .enabled(this.ready).deskInteraction().onClick(() => { this.onPress() })
  }
}

@Component
export struct ConfirmButton {
  @Prop label: string = ''
  onConfirm: () => void = () => {}
  @State private armed: boolean = false
  private timeout: number = -1

  aboutToDisappear(): void {
    clearTimeout(this.timeout)
  }

  private press(): void {
    if (this.armed) {
      clearTimeout(this.timeout)
      this.armed = false
      this.onConfirm()
      return
    }
    this.armed = true
    this.timeout = setTimeout(() => { this.armed = false }, 2000)
  }

  build() {
    DeskButton({ label: this.armed ? tr('确认') + this.label : this.label, variant: ButtonVariant.Danger,
      buttonSize: ButtonSize.S, onPress: () => { this.press() } })
  }
}

@Component
export struct DeskCheck {
  @Prop checked: boolean = false
  @Prop label: string = ''
  onToggle: (value: boolean) => void = (_value: boolean) => {}

  build() {
    Checkbox().shape(CheckBoxShape.ROUNDED_SQUARE).margin(2).select(this.checked)
      .selectedColor(TEAL).width(19).height(19).accessibilityText(this.label)
      .onChange((value: boolean) => { this.onToggle(value) })
  }
}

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
        this.onError(tr('剪贴板中没有纯文本。'))
      } else if (!fitsClipboard(text)) {
        this.onError(tr('文本超过 8 KiB，请缩短后再发送。'))
      } else {
        this.onPaste(text)
      }
    } catch {
      if (this.active) { this.onError(tr('读取剪贴板失败，请手动粘贴。')) }
    }
  }

  build() {
    PasteButton()
      .onClick((_event: ClickEvent, result: PasteButtonOnClickResult) => {
        if (result === PasteButtonOnClickResult.SUCCESS) { this.paste() }
        else { this.onError(tr('未获剪贴板读取许可，请手动粘贴。')) }
      })
  }
}

@Component
export struct ClipSyncControls {
  @Prop repeat: boolean = false
  @Prop mode: SyncMode = SyncMode.Off
  @Prop info: string = ''
  @Prop encrypted: boolean = false
  @Prop host: boolean = false
  @Prop preparing: boolean = false
  onToggle: () => void = () => {}

  build() {
    Column({ space: 6 }) {
      if (this.encrypted || this.host) {
        if (this.preparing && this.mode === SyncMode.Armed) {
          Row({ space: 8 }) {
            Text('✓ ' + tr('已获取剪贴板授权'))
              .fontSize(Font.Caption).fontWeight(FontWeight.Medium).fontColor(TEAL)
              .padding({ left: 10, right: 10, top: 6, bottom: 6 }).borderRadius(Radius.S).backgroundColor(SOFT)
            TextAction({ label: tr('取消授权'), color: BODY, onPress: () => { this.onToggle() } })
          }.width('100%')
          Text(this.info || tr('手动发送')).fontSize(Font.Caption).fontColor(BODY).width('100%')
        } else {
          Row({ space: 10 }) {
            DeskButton({ label: this.mode === SyncMode.Enabled || this.mode === SyncMode.Armed ? tr('停止自动同步') :
              (this.mode === SyncMode.Requesting ? tr('取消授权请求') : tr('获取剪贴板授权')),
              buttonSize: ButtonSize.S, variant: this.mode === SyncMode.Off ? ButtonVariant.Primary : ButtonVariant.Secondary,
              onPress: () => { this.onToggle() } })
            Text(this.info || tr('手动发送')).fontSize(Font.Caption).fontColor(BODY).layoutWeight(1)
          }.width('100%')
        }
        Text((this.encrypted ? '' : tr('局域网传输未加密。')) +
          (this.repeat ? tr('本轮加密重连可恢复同步。') : (this.preparing ? tr('仅首次连接有效，断开即停止。') : tr('仅本次连接有效。'))) +
          (this.host ? tr('新复制的纯文本会自动发给主控，可能包含密码。后台受限时，切回窗口同步最新一条。') :
            tr('开启后新复制的纯文本将发给对方，可能包含密码。切回窗口时同步最新一条。')))
          .fontSize(Font.Caption).fontColor(MUTED)
      } else {
        Text(tr('未加密连接仅支持手动发送。使用公钥直连或加密中继可开启自动同步。'))
          .fontSize(Font.Caption).fontColor(MUTED)
      }
    }.width('100%').alignItems(HorizontalAlign.Start)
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
        Button(tr(name), { type: ButtonType.Normal }).deskInteraction()
          .layoutWeight(1).fontSize(Font.Body).padding({ left: 3, right: 3 }).height(36).borderRadius(Radius.S)
          .backgroundColor(this.selected === index ? PAPER : Color.Transparent)
          .fontColor(this.selected === index ? TEAL : BODY)
          .fontWeight(this.selected === index ? FontWeight.Bold : FontWeight.Normal)
          .accessibilityText(tr(name) + (this.selected === index ? tr('，已选中') : ''))
          .onClick(() => { if (this.selected !== index) { this.onSelect(index) } })
      }, (name: string, index: number) => index.toString() + ':' + name)
    }.padding(4).borderRadius(11).backgroundColor(WASH).width('100%')
  }
}

@Component
export struct DeskField {
  @Prop value: string = ''
  @Prop fieldId: string = ''
  @Prop hint: string = ''
  @Prop label: string = ''
  @Prop limit: number = 128
  @Prop dense: boolean = false
  @Prop kind: InputType = InputType.Normal
  @State private focused: boolean = false
  onEdit: (value: string) => void = (_value: string) => {}
  onDone: () => void = () => {}
  interceptPaste?: (value: string) => boolean

  build() {
    Column({ space: Space.S }) {
      if (this.label && !this.dense) {
        Text(this.label).fontSize(Font.Body).fontColor(BODY).fontWeight(FontWeight.Medium)
      }
      TextInput({ text: this.value, placeholder: this.hint })
        .id(this.fieldId)
        .type(this.kind).showPasswordIcon(this.kind === InputType.Password || this.kind === InputType.NUMBER_PASSWORD)
        .enableAutoFill(false).maxLength(this.limit).height(this.dense ? 42 : 48).width('100%')
        .fontSize(this.dense ? 14 : 16).fontColor(INK).placeholderColor(MUTED).backgroundColor(PAPER)
        .border({ color: this.focused ? TEAL : LINE, width: 1, radius: 10 })
        .padding({ left: 14, right: 12 })
        .caretColor(TEAL).accessibilityText(this.label || this.hint)
        .onFocus(() => { this.focused = true })
        .onBlur(() => { this.focused = false })
        .onPaste((text: string, event: PasteEvent) => {
          if (this.interceptPaste?.(text)) { event.preventDefault?.() }
        })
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
      .backgroundColor(this.selected ? SOFT : Color.Transparent).accessibilityText(this.label).deskInteraction()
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
    DeskButton({ label: this.label, variant: ButtonVariant.Primary, buttonSize: this.dense ? ButtonSize.M : ButtonSize.L,
      span: '100%', ready: this.ready, onPress: () => { this.onPress() } })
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
      DeskCheck({ checked: this.accepted, label: tr('确认仅在可信局域网内使用'),
        onToggle: (checked: boolean) => { this.accepted = checked } })
      Text(this.dense ? tr('屏幕、键鼠和剪贴板未加密，我确认仅在可信局域网使用。') :
        tr('屏幕、键鼠和剪贴板数据未加密。我确认仅在可信局域网内使用。'))
        .fontSize(this.dense ? 13 : 14).fontColor(WARNING).lineHeight(21).layoutWeight(1)
        .onClick(() => { this.accepted = !this.accepted })
    }.width('100%').padding(this.dense ? 6 : 10).backgroundColor(WARNING_SOFT).borderRadius(Radius.M)
  }
}

@Component
export struct StepFlow {
  @Prop labels: string[] = []
  @Prop current: number = 0
  @Prop failed: boolean = false

  build() {
    Row({ space: Space.XS }) {
      ForEach(this.labels, (label: string, index: number) => {
        Column({ space: Space.S }) {
          Row().height(3).width('100%').borderRadius(2)
            .backgroundColor(this.failed && index === this.current ? RED : (index <= this.current ? TEAL : LINE))
          Text(label).fontSize(Font.Caption).maxLines(2).textAlign(TextAlign.Center)
            .fontColor(this.failed && index === this.current ? RED : (index <= this.current ? TEAL : MUTED))
            .fontWeight(index === this.current ? FontWeight.Medium : FontWeight.Regular)
        }.layoutWeight(1)
      }, (label: string) => label)
    }.width('100%').alignItems(VerticalAlign.Top)
  }
}
