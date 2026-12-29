// SPDX-License-Identifier: AGPL-3.0-only
import { common } from '@kit.AbilityKit'
import { pasteboard } from '@kit.BasicServicesKit'
import { image } from '@kit.ImageKit'
import { controller as native, CtrlStatus } from 'libentry.so'
import { AddressBook, LinkMode as CtrlMethod, METHODS, OpenRequest, PeerBookmark, ServerProfile } from '../shared/DeskStore'
import { codecLabel, CtrlField, CtrlPhase, DECODERS, PHASES, reason } from './CtrlModel'
import { mapKeyCode, modifierMask, mouseButtonBit } from './InputMap'
import { INK, BODY, MUTED, PAPER, WASH, TEAL, SOFT, RED, LINE, CONTENT_WIDTH, iconTint } from '../shared/Colors'
import { ChoiceBar, DeskField, DetailRow, LanConfirmation, MainAction, Notice, PanelHeading, PanelNote, TextAction } from '../shared/UiParts'
import { ServerSettings } from '../shared/ServerSettings'

enum SessionTool { None, Clipboard, Keyboard, Details }

interface RemotePoint {
  x: number
  y: number
}

@Component
export struct ControllerPanel {
  @BuilderParam homeHeader: () => void = this.EmptyHeader
  unattended: boolean = false
  request: OpenRequest = new OpenRequest()
  onSession: (active: boolean) => void = (_active: boolean) => {}
  @State private state: CtrlStatus = native.status()
  @State private wide: boolean = true
  @State private inlineFields: boolean = true
  @State private short: boolean = false
  @State private tiny: boolean = false
  @State private method: number = CtrlMethod.Relay
  @State private decoderPref: number = 0
  @State private automatic: boolean = true
  @State private target: string = ''
  @State private confirmedLan: boolean = false
  @State private profile: ServerProfile = new ServerProfile()
  @State private editingServer: boolean = false
  @State private showOptions: boolean = false
  @State private showSave: boolean = false
  @State private saving: boolean = false
  @State private peerId: string = ''
  @State private peerKey: string = ''
  @State private password: string = ''
  @State private controllerId: string = ''
  @State private loadingId: boolean = false
  @State private bookmarkName: string = ''
  @State private servers: ServerProfile[] = []
  @State private bookmarks: PeerBookmark[] = []
  @State private startReadOnly: boolean = false
  @State private readOnly: boolean = false
  @State private clipEnabled: boolean = false
  @State private tool: SessionTool = SessionTool.None
  @State private clipCompose: string = ''
  @State private receivedClip: string = ''
  @State private quickText: string = ''
  @State private peerLabel: string = ''
  @State private tip: string = ''
  @State private error: boolean = false
  @State private fps: string = '—'
  @State private rate: string = '—'
  @State private frameMap: image.PixelMap | undefined = undefined
  private rawState: CtrlStatus = native.status()
  private frameBuf: ArrayBuffer | undefined = undefined
  private lastUiSync: number = 0
  private lastMoveX: number = -1
  private lastMoveY: number = -1
  private lastMoveBtns: number = -1
  private book: AddressBook | undefined
  private timer: number = -1
  private lastSeq: number = 0
  private lastSample: number = 0
  private lastDec: number = 0
  private lastBytes: number = 0
  private pressedButtons: number = 0
  private viewportW: number = 0
  private viewportH: number = 0
  private textFocused: boolean = false
  private sessionFocused: boolean = false
  private generation: number = 0
  private scroll: Scroller = new Scroller()

  aboutToAppear(): void {
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      this.book = new AddressBook(ctx)
      this.servers = this.book.servers()
      this.bookmarks = this.book.bookmarks()
      this.profile = new ServerProfile(this.request.server || this.servers[0])
      if (this.request.server) { this.setMode(CtrlMethod.Relay) }
      if (this.request.bookmark) { this.useBookmark(this.request.bookmark) }
    } catch {
      this.notify('本地地址簿暂时不可用，仍可手动填写。', true)
    }
    if (this.unattended) { this.prepareControllerId() }
  }

  aboutToDisappear(): void {
    this.generation++
    clearInterval(this.timer)
    this.password = ''
    this.releaseMap()
    native.disconnect()
  }

  private notify(message: string, bad: boolean = false): void {
    this.tip = message
    this.error = bad
  }

  private releaseMap(): void {
    const old = this.frameMap
    this.frameMap = undefined
    this.frameBuf = undefined
    if (old !== undefined) {
      old.release().catch(() => {})
    }
  }

  private useBookmark(item: PeerBookmark): void {
    if (this.unattended && item.method === CtrlMethod.Lan) { return }
    this.setMode(item.method)
    this.target = item.method === CtrlMethod.Relay ? item.peerId : item.address
    this.peerId = item.peerId
    this.peerKey = item.publicKey
    this.showSave = false
    this.showOptions = false
    this.bookmarkName = ''
    this.notify('已填入「' + item.name + '」，请输入' + (this.unattended ? '访问码。' : '连接码。'))
    this.scroll.scrollEdge(Edge.Top)
  }

  private selectTarget(value: string): void {
    this.target = value
    this.confirmedLan = false
    this.notify('')
    if (!this.automatic) { return }
    // A device ID cannot contain dots or a port. Direct connections still need explicit consent.
    const direct = value.includes('.') || value.includes(':')
    const next = direct ? (this.unattended ? CtrlMethod.Pinned : CtrlMethod.Lan) : CtrlMethod.Relay
    if (next !== this.method) {
      this.method = next
      this.password = ''
      this.editingServer = false
    }
  }

  private setMode(next: number, automatic: boolean = false): void {
    if (this.unattended && next === CtrlMethod.Lan) { return }
    this.automatic = automatic
    this.password = ''
    this.confirmedLan = false
    this.editingServer = false
    this.notify('')
    if (automatic) {
      this.selectTarget(this.target)
      return
    }
    if (this.method === CtrlMethod.Relay && next !== CtrlMethod.Relay) {
      this.peerId = this.target
      this.target = ''
    } else if (this.method !== CtrlMethod.Relay && next === CtrlMethod.Relay) {
      this.target = this.peerId
    }
    this.method = next
  }

  private destination(): PeerBookmark | undefined {
    const entry = new PeerBookmark()
    entry.method = this.method
    const target = this.target.trim()
    if (!target) {
      this.notify('请输入对方的设备 ID 或 IP 地址。', true)
      return undefined
    }
    if (this.method === CtrlMethod.Relay) {
      entry.peerId = target
    } else {
      const parts = target.split(':')
      const address = parts[0].split('.')
      const port = parts.length === 1 ? '21118' : parts[1]
      if (parts.length > 2 || address.length !== 4 ||
        address.some((v: string) => !/^(0|[1-9][0-9]{0,2})$/.test(v) || Number(v) > 255) ||
        !/^[0-9]{1,5}$/.test(port) || Number(port) < 1 || Number(port) > 65535) {
        this.notify('请输入有效的 IPv4 地址，可在地址后加端口，例如 192.168.1.8:21118。', true)
        return undefined
      }
      entry.address = parts[0] + ':' + port
      if (this.method === CtrlMethod.Pinned) {
        entry.peerId = this.peerId.trim()
        entry.publicKey = this.peerKey.trim()
        if (native.validateKey(entry.publicKey) !== 0) {
          this.notify('请填写对方设备的完整公钥。', true)
          return undefined
        }
      }
    }
    if (this.method !== CtrlMethod.Lan && !/^[a-zA-Z0-9_-]{1,32}$/.test(entry.peerId)) {
      this.notify('请填写有效的目标设备 ID。', true)
      return undefined
    }
    return entry
  }

  private async saveBookmark(): Promise<void> {
    if (!this.book) { this.notify('本地存储不可用。', true); return }
    if (this.saving) { return }
    const entry = this.destination()
    if (!entry) { return }
    entry.name = this.bookmarkName.trim()
    if (!entry.name) { this.notify('请填写设备名称。', true); return }
    const list = this.bookmarks.filter((item: PeerBookmark) => item.name !== entry.name)
    if (list.length >= 40) { this.notify('最多保存 40 台设备，请先移除一台。', true); return }
    list.unshift(entry)
    this.saving = true
    try {
      await this.book.saveBookmarks(list)
      this.bookmarks = list
      this.bookmarkName = ''
      this.showSave = false
      this.notify('已收藏「' + entry.name + '」。')
    } catch { this.notify('保存设备书签失败。', true) }
    finally { this.saving = false }
  }

  private async prepareControllerId(): Promise<void> {
    if (this.loadingId || this.controllerId) { return }
    this.loadingId = true
    try {
      if (!this.book) { throw new Error('No local storage') }
      this.controllerId = await this.book.controllerId()
    } catch {
      this.notify('无法准备本机主控 ID，请检查应用存储后重试。', true)
    } finally { this.loadingId = false }
  }

  private startConnect(): void {
    if (this.state.phase !== CtrlPhase.Idle) { return }
    if (this.method === CtrlMethod.Lan && !this.confirmedLan) {
      this.notify('请先确认位于可信的局域网内。', true); return
    }
    const target = this.destination()
    if (!target) { return }
    const useRelay = this.method === CtrlMethod.Relay
    const addr = useRelay ? this.profile.hbbs.trim() : target.address
    const relay = useRelay ? this.profile.hbbr.trim() : ''
    const key = useRelay ? this.profile.key.trim() : target.publicKey
    if (useRelay && native.validateServer(addr, relay, key) !== 0) {
      this.editingServer = true
      this.notify('使用设备 ID 连接时，请填写自建服务器地址和公钥。', true)
      return
    }
    const pw = this.password
    if (this.unattended && (this.method === CtrlMethod.Lan || !this.controllerId ||
      !/^[23456789abcdefghijkmnpqrstuvwxyz]{20}$/.test(pw))) {
      this.notify('无人值守需要加密连接、本机主控 ID 和 20 位小写访问码。', true)
      return
    }

    this.readOnly = this.startReadOnly
    this.clipEnabled = false
    this.tool = SessionTool.None
    this.receivedClip = ''
    this.clipCompose = ''
    this.quickText = ''
    this.peerLabel = ''
    this.lastSeq = 0
    this.lastSample = 0
    this.lastDec = 0
    this.lastBytes = 0
    this.fps = '—'
    this.rate = '—'
    this.pressedButtons = 0
    this.lastMoveX = -1
    this.lastMoveY = -1
    this.lastMoveBtns = -1
    this.lastUiSync = 0
    this.sessionFocused = false
    this.releaseMap()
    this.notify('')

    const rc = native.connect(
      this.method, addr, relay, key, target.peerId, pw, this.unattended ? this.controllerId : '',
      this.decoderPref, this.readOnly, false
    )
    if (rc !== 0) {
      this.notify(reason(rc), true)
      return
    }
    this.password = ''
    this.confirmedLan = false
    this.showSave = false
    this.showOptions = false
    this.editingServer = false
    this.scroll.scrollEdge(Edge.Top)
    this.onSession(true)
    this.generation++
    this.timer = setInterval(() => { this.refresh() }, 16)
    this.refresh()
  }

  private stopSession(message: string, failed: boolean = false): void {
    this.generation++
    clearInterval(this.timer)
    this.timer = -1
    this.pressedButtons = 0
    this.lastMoveX = -1
    this.lastMoveY = -1
    this.lastMoveBtns = -1
    this.lastUiSync = 0
    this.sessionFocused = false
    this.textFocused = false
    this.tool = SessionTool.None
    this.clipEnabled = false
    this.clipCompose = ''
    this.receivedClip = ''
    this.quickText = ''
    this.peerLabel = ''
    this.lastSeq = 0
    this.releaseMap()
    native.disconnect()
    this.rawState = native.status()
    this.state = this.rawState
    this.onSession(false)
    this.scroll.scrollEdge(Edge.Top)
    this.notify(message, failed)
  }

  private refresh(): void {
    const next = native.status()
    this.rawState = next
    if (next.phase === CtrlPhase.Ended || next.phase === CtrlPhase.Failed || next.phase === CtrlPhase.Idle) {
      const msg = this.unattended && next.error === 10 ?
        '主控 ID 或访问码不匹配。请先和机主核对，累计 5 次失败将结束授权。' : reason(next.error)
      this.stopSession(msg, next.phase === CtrlPhase.Failed)
      return
    }

    const prev = this.state
    const now = Date.now()
    if (next.phase === CtrlPhase.Streaming) {
      if (prev.phase !== CtrlPhase.Streaming) {
        this.peerLabel = native.text(CtrlField.PeerLabel)
        this.notify('')
      }
      if (!this.sessionFocused) {
        this.sessionFocused = true
        this.focusViewport()
      }
      if (next.text === 1) {
        const text = native.text(CtrlField.ReceivedText)
        if (text.length > 0) {
          this.receivedClip = text
          this.notify('收到对方发来的文本，可点击「复制」写入本机剪贴板。')
        }
      } else if (next.text < 0 && prev.text >= 0) {
        this.notify('已跳过过长或不支持的剪贴板内容。', true)
      }
      if (next.clipPerm === 0 && prev.clipPerm !== 0 && this.clipEnabled) {
        this.clipEnabled = false
        this.receivedClip = ''
        this.clipCompose = ''
        native.setOptions(this.readOnly, false)
      }

      if (this.lastSample && now - this.lastSample >= 1000) {
        const elapsed = now - this.lastSample
        this.fps = ((next.dec - this.lastDec) * 1000 / elapsed).toFixed(1)
        this.rate = ((next.bytes - this.lastBytes) * 8 / elapsed / 1000).toFixed(2)
        this.lastSample = 0
      }
      if (!this.lastSample) {
        this.lastSample = now
        this.lastDec = next.dec
        this.lastBytes = next.bytes
      }
    }

    const uiChanged =
      next.phase !== prev.phase ||
      next.error !== prev.error ||
      next.encrypted !== prev.encrypted ||
      next.kxVersion !== prev.kxVersion ||
      next.relay !== prev.relay ||
      next.width !== prev.width ||
      next.height !== prev.height ||
      next.kbPerm !== prev.kbPerm ||
      next.clipPerm !== prev.clipPerm ||
      next.readOnly !== prev.readOnly ||
      next.clipboard !== prev.clipboard ||
      next.text !== prev.text ||
      next.rttMs !== prev.rttMs
    if (uiChanged || (this.tool === SessionTool.Details && now - this.lastUiSync >= 200)) {
      this.state = next
      this.lastUiSync = now
    }

    if (next.frameSeq > this.lastSeq && next.previewW > 0 && next.previewH > 0) {
      const buf = native.readFrame(this.frameBuf)
      if (buf !== undefined) {
        this.frameBuf = buf
        try {
          const map = image.createPixelMapSync(buf, {
            size: { width: next.previewW, height: next.previewH },
            srcPixelFormat: image.PixelMapFormat.RGBA_8888,
            pixelFormat: image.PixelMapFormat.RGBA_8888,
            editable: false
          })
          const old = this.frameMap
          this.frameMap = map
          this.lastSeq = next.frameSeq
          if (old !== undefined) {
            old.release().catch(() => {})
          }
        } catch {
          this.notify('解码画面转换失败。', true)
        }
      }
    }
  }

  private focusViewport(): void {
    this.textFocused = false
    try {
      this.getUIContext().getFocusController().requestFocus('ctrl-viewport')
    } catch {
      // Ignore during teardown.
    }
  }

  private releaseButtons(): void {
    if (this.pressedButtons === 0) { return }
    const mask = this.pressedButtons
    this.pressedButtons = 0
    for (let bit = 1; bit <= 16; bit = bit << 1) {
      if ((mask & bit) !== 0) {
        native.sendMouse(2, bit, 0, 0, 0)
      }
    }
  }

  private canControl(): boolean {
    return this.rawState.phase === CtrlPhase.Streaming && !this.readOnly && this.rawState.kbPerm !== 0
  }

  private controlBadge(): string {
    if (this.readOnly) { return '本机只读' }
    if (this.state.kbPerm === 0) { return '远端只读' }
    return '可控制'
  }

  private toggleReadOnly(): void {
    if (this.unattended && this.readOnly) { return }
    this.readOnly = !this.readOnly
    if (this.readOnly) { this.releaseButtons() }
    native.setOptions(this.readOnly, this.clipEnabled)
    this.notify(this.unattended ? '本次授权已改为只读。恢复操作需由机主重新授权。' :
      (this.readOnly ? '已切换为只读模式。' : '已解除本机只读限制。'))
  }

  private toggleClipChannel(): void {
    if (this.unattended) { return }
    if (this.state.encrypted !== 1) {
      this.notify('未加密局域网直连不支持剪贴板。', true); return
    }
    this.clipEnabled = !this.clipEnabled
    if (!this.clipEnabled) {
      this.receivedClip = ''
      this.clipCompose = ''
    }
    native.setOptions(this.readOnly, this.clipEnabled)
    this.notify(this.clipEnabled ? (this.state.clipPerm === 0 ? '本机已允许，请等待对方开启文本交换。' :
      '已开启加密文本剪贴板交换。') : '已关闭剪贴板交换并清空暂存文本。')
  }

  private async copyToSystem(value: string): Promise<void> {
    if (!value) { return }
    const epoch = this.generation
    try {
      const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, value)
      await pasteboard.getSystemPasteboard().setData(data)
      if (epoch === this.generation) { this.notify('已复制到本机剪贴板。') }
    } catch {
      if (epoch === this.generation) { this.notify('写入本机剪贴板失败。', true) }
    }
  }

  private mapCoord(localX: number, localY: number): RemotePoint | undefined {
    const rw = this.rawState.width
    const rh = this.rawState.height
    if (rw <= 0 || rh <= 0 || this.viewportW <= 0 || this.viewportH <= 0) {
      return undefined
    }
    const scale = Math.min(this.viewportW / rw, this.viewportH / rh)
    const drawW = rw * scale
    const drawH = rh * scale
    const offX = (this.viewportW - drawW) / 2
    const offY = (this.viewportH - drawH) / 2
    const u = (localX - offX) / drawW
    const v = (localY - offY) / drawH
    if (u < 0 || u > 1 || v < 0 || v > 1) {
      return undefined
    }
    const rx = Math.max(0, Math.min(rw - 1, Math.round(u * rw)))
    const ry = Math.max(0, Math.min(rh - 1, Math.round(v * rh)))
    return { x: rx, y: ry }
  }

  private handleMouse(ev: MouseEvent): void {
    if (!this.canControl()) { return }
    const bit = mouseButtonBit(ev.button)
    const pt = this.mapCoord(ev.x, ev.y)
    if (ev.action === MouseAction.Move || ev.action === MouseAction.Hover) {
      if (pt !== undefined &&
        (pt.x !== this.lastMoveX || pt.y !== this.lastMoveY || this.pressedButtons !== this.lastMoveBtns)) {
        this.lastMoveX = pt.x
        this.lastMoveY = pt.y
        this.lastMoveBtns = this.pressedButtons
        native.sendMouse(0, this.pressedButtons, pt.x, pt.y, 0)
      }
    } else if (ev.action === MouseAction.Press && bit !== 0) {
      this.focusViewport()
      if (pt === undefined) { return }
      this.pressedButtons |= bit
      this.lastMoveX = pt.x
      this.lastMoveY = pt.y
      this.lastMoveBtns = this.pressedButtons
      native.sendMouse(0, 0, pt.x, pt.y, 0)
      native.sendMouse(1, bit, pt.x, pt.y, 0)
    } else if (ev.action === MouseAction.Release && bit !== 0) {
      this.pressedButtons &= ~bit
      this.lastMoveBtns = this.pressedButtons
      const rx = pt !== undefined ? pt.x : -1
      const ry = pt !== undefined ? pt.y : -1
      native.sendMouse(2, bit, rx, ry, 0)
    }
  }

  private handleAxis(ev: AxisEvent): void {
    if (!this.canControl()) { return }
    const vy = Math.round(ev.getVerticalAxisValue())
    const hx = Math.round(ev.getHorizontalAxisValue())
    const dy = vy === 0 ? 0 : (vy > 0 ? -1 : 1)
    const dx = hx === 0 ? 0 : (hx > 0 ? 1 : -1)
    if (dx !== 0 || dy !== 0) {
      native.sendMouse(3, 0, dx, dy, 0)
    }
  }

  private handleVideoKey(ev: KeyEvent): void {
    if (this.textFocused || !this.canControl()) { return }
    const down = ev.type === KeyType.Down
    const mask = modifierMask(ev)
    const mapped = mapKeyCode(ev.keyCode, (mask & 1) !== 0)
    if (mapped !== undefined) {
      ev.stopPropagation()
      if (mapped.isControl) {
        native.sendKeyControl(mapped.code, down, mask)
      } else {
        native.sendKeyChr(mapped.code, down, mask)
      }
    }
  }

  private sendQuickText(): void {
    if (!this.canControl() || !this.quickText) { return }
    if (native.sendText(this.quickText)) {
      this.quickText = ''
      this.notify('已发送快捷文本。')
    } else {
      this.notify('发送文本失败，请检查控制权限。', true)
    }
  }

  private sendCtrlAltDel(): void {
    if (!this.canControl()) { return }
    native.sendKeyControl(100, true, 0)
    this.notify('已发送 Ctrl+Alt+Del。')
  }

  @Builder
  EmptyHeader() {}

  @Builder
  ControllerIdentity() {
    Column({ space: 8 }) {
      Text('本机主控 ID').fontSize(14).fontColor(BODY)
      Row({ space: 8 }) {
        Text(this.controllerId || (this.loadingId ? '正在准备…' : '暂不可用'))
          .fontSize(21).fontColor(INK).fontWeight(FontWeight.Bold).layoutWeight(1)
          .wordBreak(WordBreak.BREAK_ALL)
        if (this.controllerId.length > 0) {
          TextAction({ label: '复制', icon: $r('app.media.ic_clipboard'),
            onPress: () => { this.copyToSystem(this.controllerId) } })
        } else if (!this.loadingId) {
          TextAction({ label: '重试', onPress: () => { this.prepareControllerId() } })
        }
      }.width('100%')
      PanelNote({ text: '把主控 ID 告诉机主。对方开启值守后，使用本轮访问码连接。' })
    }.width('100%').padding(20).alignItems(HorizontalAlign.Start).backgroundColor('#EDF9F6').borderRadius(14)
  }

  @Builder
  ConnectionOptions() {
    Column({ space: 12 }) {
      Text('连接方式').fontSize(14).fontColor(BODY)
      if (this.unattended) {
        ChoiceBar({ labels: ['自动识别', '公钥直连', '自建中继'],
          selected: this.automatic ? 0 : this.method,
          onSelect: (index: number) => { this.setMode(index === 0 ? this.method : index, index === 0) } })
      } else {
        ChoiceBar({ labels: ['自动识别', '局域网', '公钥直连', '自建中继'],
          selected: this.automatic ? 0 : this.method + 1,
          onSelect: (index: number) => { this.setMode(index - 1, index === 0) } })
      }
      if (this.automatic) {
        PanelNote({ text: this.unattended ? '输入 IP 地址使用公钥直连，设备 ID 使用自建中继。' :
          '输入 IP 地址使用局域网直连，设备 ID 使用自建中继。' })
      }
      Text('视频解码').fontSize(14).fontColor(BODY).margin({ top: 4 })
      ChoiceBar({ labels: DECODERS, selected: this.decoderPref,
        onSelect: (index: number) => { this.decoderPref = index } })
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Credentials() {
    Flex({ direction: this.inlineFields ? FlexDirection.Row : FlexDirection.Column,
      justifyContent: FlexAlign.SpaceBetween, alignItems: ItemAlign.Start }) {
      Column() {
        DeskField({ label: '对方设备', value: this.target, limit: 32, dense: this.tiny,
          hint: this.automatic ? '设备 ID 或 IP 地址' : (this.method === CtrlMethod.Relay ? '目标设备 ID' : 'IP 地址或 IP:端口'),
          onEdit: (v: string) => { this.selectTarget(v) } })
      }.width(this.inlineFields ? '53%' : '100%')
      Column() {
        DeskField({ label: this.unattended ? '访问码' : '连接码', value: this.password, kind: InputType.Password, dense: this.tiny,
          hint: this.unattended ? '20 位访问码' : (this.tiny ? '连接码' : '连接码或访问密码'),
          onEdit: (v: string) => { this.password = v }, onDone: () => { this.startConnect() } })
      }.width(this.inlineFields ? '44.5%' : '100%').margin({ top: this.inlineFields ? 0 : 14 })
    }.width('100%')
    if (this.method === CtrlMethod.Lan) {
      LanConfirmation({ accepted: $confirmedLan })
    } else if (this.method === CtrlMethod.Pinned) {
      DeskField({ label: '目标设备 ID', value: this.peerId, hint: '对方显示的设备 ID', limit: 32,
        onEdit: (v: string) => { this.peerId = v } })
      DeskField({ label: '设备公钥', value: this.peerKey, hint: '对方设备的 Ed25519 公钥', limit: 64,
        onEdit: (v: string) => { this.peerKey = v } })
    } else if (this.target.trim() || !this.automatic || this.showOptions || this.editingServer) {
      ServerSettings({ profile: $profile, profiles: $servers, expanded: $editingServer, book: this.book,
        onSelect: () => { this.password = ''; this.notify('') } })
    }
  }

  @Builder
  SaveDevice() {
    Row({ space: 10 }) {
      Column() {
        DeskField({ value: this.bookmarkName, hint: '设备名称', limit: 24,
          onEdit: (v: string) => { this.bookmarkName = v }, onDone: () => { this.saveBookmark() } })
      }.layoutWeight(1)
      Button('保存', { type: ButtonType.Normal }).fontSize(14).fontColor(TEAL).backgroundColor(SOFT)
        .height(44).borderRadius(9).enabled(!this.saving).onClick(() => { this.saveBookmark() })
    }.width('100%')
  }

  @Builder
  Actions() {
    Row({ space: 6 }) {
      Checkbox().shape(CheckBoxShape.ROUNDED_SQUARE).margin(2).select(this.startReadOnly).selectedColor(TEAL).width(18).height(18)
        .accessibilityText('仅观看').onChange((value: boolean) => { this.startReadOnly = value })
      Text('仅观看').fontSize(14).fontColor(BODY).onClick(() => { this.startReadOnly = !this.startReadOnly })
      if (this.target.trim() || this.showSave) {
        TextAction({ label: this.showSave ? '取消收藏' : '收藏设备', icon: $r('app.media.ic_device_bookmark'),
          onPress: () => { this.showSave = !this.showSave } })
      }
      Blank()
      if (this.inlineFields) {
        Column() { this.ConnectButton() }.width(this.short ? 120 : 164)
      }
    }.width('100%')
    if (!this.inlineFields) { this.ConnectButton() }
  }

  @Builder
  ConnectButton() {
    MainAction({ label: this.startReadOnly ? '开始观看' : '开始远控', dense: this.tiny,
      ready: !this.loadingId && (!this.unattended || !!this.controllerId) && (this.method !== CtrlMethod.Lan || this.confirmedLan),
      onPress: () => { this.startConnect() } })
  }

  @Builder
  Favorites() {
    Column({ space: 10 }) {
      Divider().color(LINE).margin({ bottom: 10 })
      Text('常用设备').fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK)
      ForEach(this.bookmarks.filter((item: PeerBookmark) => !this.unattended || item.method !== CtrlMethod.Lan)
        .slice(0, 6), (item: PeerBookmark) => {
        Button({ type: ButtonType.Normal }) {
          Row({ space: 12 }) {
            Image($r('app.media.ic_nav_control')).width(22).height(22).colorFilter(iconTint(BODY))
            Column({ space: 4 }) {
              Text(item.name).fontSize(15).fontWeight(FontWeight.Medium).fontColor(INK)
                .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
              Text(METHODS[item.method] + '  ·  ' + (item.peerId || item.address)).fontSize(13).fontColor(MUTED)
                .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
            }.layoutWeight(1).alignItems(HorizontalAlign.Start)
            Text('填入').fontSize(14).fontColor(TEAL)
          }.width('100%').padding({ left: 14, right: 14 })
        }.width('100%').height(64).borderRadius(10).backgroundColor(WASH)
          .onClick(() => { this.useBookmark(item) })
      }, (item: PeerBookmark) => item.name + item.method + item.address + item.peerId + item.publicKey)
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Setup() {
    Column({ space: this.tiny ? 6 : (this.short ? 14 : 32) }) {
      if (this.unattended) { this.ControllerIdentity() }
      else { this.homeHeader() }
      Column({ space: this.tiny ? 7 : (this.short ? 10 : 16) }) {
        Row({ space: 8 }) {
          Text('控制远端').fontSize(this.tiny ? 17 : 22).fontWeight(FontWeight.Bold).fontColor(INK).layoutWeight(1)
          TextAction({ label: this.showOptions ? '收起设置' : '连接设置', color: this.showOptions ? TEAL : BODY,
            icon: $r('app.media.ic_diagnostics'), onPress: () => { this.showOptions = !this.showOptions } })
        }.width('100%')
        if (this.showOptions) { this.ConnectionOptions() }
        this.Credentials()
        if (this.unattended && this.startReadOnly) {
          PanelNote({ text: '仅观看会收回本轮值守的键鼠权限。恢复操作需要机主重新授权。' })
        }
        if (this.showSave) { this.SaveDevice() }
        if (this.tip) { Notice({ text: this.tip, error: this.error }) }
        this.Actions()
      }.width('100%').alignItems(HorizontalAlign.Start)
      if (this.bookmarks.some((item: PeerBookmark) => !this.unattended || item.method !== CtrlMethod.Lan)) {
        this.Favorites()
      }
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  ConnectingCard() {
    Column({ space: 16 }) {
      LoadingProgress().width(36).height(36).color(TEAL)
      PanelHeading({ text: this.unattended && this.state.phase === CtrlPhase.Authenticating ?
        '正在验证主控 ID 和访问码' : PHASES[this.state.phase] })
      Text(this.state.phase === CtrlPhase.WaitingApproval ? '请等待对方同意共享屏幕。' : this.target)
        .fontSize(15).fontColor(MUTED).textAlign(TextAlign.Center).wordBreak(WordBreak.BREAK_ALL)
      Row({ space: 12 }) {
        Row({ space: 5 }) {
          Image(this.state.encrypted === 1 ? $r('app.media.ic_shield_lock') : $r('app.media.ic_warning'))
            .width(14).height(14)
            .colorFilter(iconTint(this.state.encrypted === 1 ? TEAL : '#81430E'))
          Text(this.state.encrypted === 1 ? '端到端加密 · KX v' + this.state.kxVersion :
            (this.method === CtrlMethod.Lan ? '未加密直连' : '等待加密握手'))
            .fontSize(13).fontColor(this.state.encrypted === 1 ? TEAL : '#81430E')
        }.padding({ left: 10, right: 10, top: 4, bottom: 4 }).borderRadius(8)
          .backgroundColor(this.state.encrypted === 1 ? SOFT : '#FFF3DF')
          .alignItems(VerticalAlign.Center)
        Text(this.state.relay === 1 ? '自建中继' : '直连').fontSize(13).fontColor(MUTED)
      }
      Button('取消连接', { type: ButtonType.Normal })
        .height(42).padding({ left: 24, right: 24 }).borderRadius(10)
        .backgroundColor('#FCE9EC').fontColor(RED)
        .onClick(() => { this.stopSession('已取消连接。') })
    }.width('100%').padding(this.tiny ? 8 : 24).alignItems(HorizontalAlign.Center)
  }

  private toggleTool(next: SessionTool): void {
    this.tool = this.tool === next ? SessionTool.None : next
    this.notify('')
    if (this.tool === SessionTool.Details) {
      this.state = this.rawState
      this.lastUiSync = Date.now()
    } else if (this.tool === SessionTool.None) {
      this.focusViewport()
    }
  }

  @Builder
  SessionActions() {
    Row({ space: 6 }) {
      if (!this.unattended || (!this.readOnly && this.state.kbPerm === 1)) {
        TextAction({ label: this.readOnly ? '解除只读' : '仅观看', icon: $r('app.media.ic_eye_readonly'),
          color: this.readOnly ? TEAL : BODY, selected: this.readOnly, onPress: () => { this.toggleReadOnly() } })
      }
      if (!this.unattended && this.state.encrypted === 1) {
        TextAction({ label: '剪贴板', icon: $r('app.media.ic_clipboard'), color: this.clipEnabled ? TEAL : BODY,
          selected: this.tool === SessionTool.Clipboard, onPress: () => { this.toggleTool(SessionTool.Clipboard) } })
      }
      TextAction({ label: '快捷输入', icon: $r('app.media.ic_keyboard_control'), color: BODY,
        selected: this.tool === SessionTool.Keyboard, onPress: () => { this.toggleTool(SessionTool.Keyboard) } })
      TextAction({ label: '详情', icon: $r('app.media.ic_diagnostics'), color: BODY,
        selected: this.tool === SessionTool.Details, onPress: () => { this.toggleTool(SessionTool.Details) } })
    }
  }

  @Builder
  StreamBar() {
    Column({ space: 4 }) {
      Row({ space: 8 }) {
        Image(this.state.encrypted === 1 ? $r('app.media.ic_shield_lock') : $r('app.media.ic_warning'))
          .width(17).height(17).colorFilter(iconTint(this.state.encrypted === 1 ? TEAL : '#995211'))
        Text(this.state.encrypted === 1 ? '已加密' : '未加密').fontSize(13)
          .fontColor(this.state.encrypted === 1 ? TEAL : '#995211')
        Text(this.controlBadge()).fontSize(13).fontWeight(FontWeight.Medium).fontColor(BODY)
        if (this.wide) {
          Text(this.peerLabel || this.target).fontSize(14).fontColor(MUTED)
            .maxLines(1).layoutWeight(1).textOverflow({ overflow: TextOverflow.Ellipsis })
          this.SessionActions()
        } else {
          Blank()
        }
        Button({ type: ButtonType.Normal }) {
          Row({ space: 5 }) {
            Image($r('app.media.ic_disconnect')).width(16).height(16).colorFilter(iconTint(PAPER))
            Text('断开').fontSize(14).fontColor(PAPER)
          }
        }.height(34).padding({ left: 12, right: 12 }).backgroundColor(RED).borderRadius(8)
          .accessibilityText('断开连接').onClick(() => { this.stopSession('已断开连接。') })
      }.width('100%')
      if (!this.wide) {
        Scroll() {
          this.SessionActions()
        }.width('100%').align(Alignment.Start).scrollable(ScrollDirection.Horizontal).scrollBar(BarState.Auto)
      }
    }.width('100%').padding({ left: 12, right: 12, top: 6, bottom: 6 }).backgroundColor(PAPER)
  }

  @Builder
  ClipDrawer() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        Text('加密文本剪贴板').fontSize(14).fontWeight(FontWeight.Medium).fontColor(INK).layoutWeight(1)
        Text(this.state.clipPerm === 0 ? '对方未开启剪贴板' : (this.clipEnabled ? '已开启' : '未开启'))
          .fontSize(12).fontColor(MUTED)
        Button(this.clipEnabled ? '关闭交换' : '开启交换').height(30).fontSize(12)
          .backgroundColor(SOFT).fontColor(TEAL).enabled(!this.unattended)
          .onClick(() => { this.toggleClipChannel() })
      }.width('100%')
      if (this.clipEnabled && this.state.clipPerm !== 0) {
        Row({ space: 8 }) {
          TextInput({ text: this.clipCompose, placeholder: '输入或粘贴要发送的 UTF-8 文本（上限 8 KiB）' })
            .layoutWeight(1).height(34).fontSize(13).maxLength(8192).backgroundColor(WASH).borderRadius(8)
            .onFocus(() => { this.textFocused = true })
            .onBlur(() => { this.textFocused = false })
            .onChange((v: string) => { this.clipCompose = v })
          Button('发送').height(34).fontSize(12).backgroundColor(TEAL).enabled(this.clipCompose.length > 0)
            .onClick(() => {
              if (native.sendClipboard(this.clipCompose)) {
                this.clipCompose = ''
                this.notify('文本已加入发送队列。')
              } else {
                this.notify('发送失败，请检查文本长度或对方授权状态。', true)
              }
            })
        }.width('100%')
        if (this.receivedClip.length > 0) {
          Row({ space: 8 }) {
            Text(this.receivedClip).fontSize(13).fontColor(BODY).layoutWeight(1).maxLines(2)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
            Button('复制').height(30).fontSize(12).backgroundColor(SOFT).fontColor(TEAL)
              .onClick(() => { this.copyToSystem(this.receivedClip) })
            Button('清除').height(30).fontSize(12).backgroundColor(WASH).fontColor(MUTED)
              .onClick(() => { this.receivedClip = '' })
          }.width('100%').padding(8).backgroundColor(WASH).borderRadius(8)
        }
      }
    }.width('100%').padding(12).backgroundColor(PAPER).borderRadius(12)
  }

  @Builder
  QuickDrawer() {
    Row({ space: 8 }) {
      TextInput({ text: this.quickText, placeholder: '快捷输入文本（适用于中文/IME 直发）' })
        .layoutWeight(1).height(34).fontSize(13).backgroundColor(WASH).borderRadius(8)
        .onFocus(() => { this.textFocused = true })
        .onBlur(() => { this.textFocused = false })
        .onChange((v: string) => { this.quickText = v })
        .onSubmit(() => { this.sendQuickText() })
      Button('发送文本').height(34).fontSize(12).backgroundColor(TEAL)
        .enabled(this.canControl() && this.quickText.length > 0)
        .onClick(() => { this.sendQuickText() })
      Button('Ctrl+Alt+Del').height(34).fontSize(12).backgroundColor(WASH).fontColor(BODY)
        .enabled(this.canControl())
        .onClick(() => { this.sendCtrlAltDel() })
    }.width('100%').padding(12).backgroundColor(PAPER).borderRadius(12)
  }

  @Builder
  DiagDrawer() {
    Column({ space: 6 }) {
      Row() {
        Text('连接详情').fontSize(15).fontWeight(FontWeight.Medium).fontColor(INK).layoutWeight(1)
        TextAction({ label: '刷新画面', icon: $r('app.media.ic_refresh'), onPress: () => { native.refresh() } })
      }.width('100%')
      DetailRow({ label: '传输路径', value: this.state.relay === 1 ? '自建中继 (hbbs + hbbr)' : METHODS[this.method], compact: true })
      DetailRow({ label: '安全状态', value: this.state.encrypted === 1 ? '端到端加密 · KX v' + this.state.kxVersion : '未加密明文', compact: true })
      DetailRow({ label: '远端分辨率', value: this.state.width + ' × ' + this.state.height, compact: true })
      DetailRow({ label: '当前解码器', value: codecLabel(this.state.codec, this.state.decoder), compact: true })
      DetailRow({ label: '显示帧率 / 码率', value: this.fps + ' fps · ' + this.rate + ' Mbps', compact: true })
      DetailRow({ label: '网络往返时延', value: this.state.rttMs >= 0 ? this.state.rttMs + ' ms' : '等待探测', compact: true })
      DetailRow({ label: '收帧 / 解码 / 丢弃', value: this.state.rx + ' / ' + this.state.dec + ' / ' + this.state.dropped, compact: true })
      DetailRow({ label: '解码错误 / 已发输入', value: this.state.decError + ' / ' + this.state.tx, compact: true })
      DetailRow({ label: '累计接收视频量', value: (this.state.bytes / 1048576).toFixed(2) + ' MiB', compact: true })
    }.width('100%').padding(14).backgroundColor(PAPER).borderRadius(12)
  }

  @Builder
  StreamingView() {
    Column() {
      this.StreamBar()
      if (this.tip) { Notice({ text: this.tip, error: this.error }) }
      if (this.tool !== SessionTool.None) {
        Scroll() {
          Column() {
            if (this.tool === SessionTool.Clipboard) { this.ClipDrawer() }
            else if (this.tool === SessionTool.Keyboard) { this.QuickDrawer() }
            else if (this.tool === SessionTool.Details) { this.DiagDrawer() }
          }.width('100%')
        }.width('100%').constraintSize({ maxHeight: '44%' }).scrollBar(BarState.Auto)
      }
      Column() {
        if (this.frameMap !== undefined) {
          Image(this.frameMap)
            .width('100%')
            .height('100%')
            .objectFit(ImageFit.Contain)
        } else {
          Text('等待远端首帧画面…').fontSize(16).fontColor('#9DB6C5')
        }
      }
      .id('ctrl-viewport')
      .width('100%')
      .layoutWeight(1)
      .justifyContent(FlexAlign.Center)
      .alignItems(HorizontalAlign.Center)
      .backgroundColor('#0F1E2B')
      .focusable(true)
      .focusOnTouch(true)
      .onAreaChange((_old: Area, area: Area) => {
        this.viewportW = Number(area.width)
        this.viewportH = Number(area.height)
      })
      .onBlur(() => { this.releaseButtons() })
      .onMouse((ev: MouseEvent) => { this.handleMouse(ev) })
      .onAxisEvent((ev: AxisEvent) => { this.handleAxis(ev) })
      .onKeyEvent((ev: KeyEvent) => { this.handleVideoKey(ev) })
    }.width('100%').layoutWeight(1)
  }

  build() {
    Column({ space: 8 }) {
      if (this.state.phase === CtrlPhase.Streaming) {
        this.StreamingView()
      } else {
        Scroll(this.scroll) {
          Column() {
            if (this.state.phase === CtrlPhase.Idle) { this.Setup() }
            else { this.ConnectingCard() }
          }.width('100%').constraintSize({ maxWidth: this.unattended ? 700 : CONTENT_WIDTH })
            .padding({ left: this.short || !this.inlineFields ? 16 : 32, right: this.short || !this.inlineFields ? 16 : 32,
              top: this.tiny ? 8 : (this.short ? 14 : 32), bottom: this.short ? 12 : 28 })
        }.width('100%').layoutWeight(1).align(this.state.phase === CtrlPhase.Idle ? Alignment.Top : Alignment.Center)
          .scrollBar(BarState.Auto)
      }
    }.width('100%').height('100%').backgroundColor(PAPER)
      .onAreaChange((_old: Area, area: Area) => {
        this.wide = Number(area.width) >= 780
        this.short = Number(area.height) < 510
        this.tiny = Number(area.height) < 310
        this.inlineFields = Number(area.width) >= (this.short ? 380 : 520)
      })
  }
}
