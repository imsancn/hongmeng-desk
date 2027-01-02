// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from '../shared/Language'
import { InviteCard, inviteCode } from '../shared/InviteCard'
import { checkPin, currentInvite, dismissInvite, offerInvite, PinCheck } from '../shared/InviteInbox'
import { InviteReview } from './InviteReview'
import { common } from '@kit.AbilityKit'
import { systemDateTime } from '@kit.BasicServicesKit'
import { StreamMonitor } from './StreamMonitor'
import { DisplayLoop, DisplayMode, SurfaceStartup } from './DisplayLoop'
import { DEFAULT_TRANSPARENCY, StreamMeter, StreamReading } from './StreamMeter'
import { MonitorTransparencySlider, saveMonitorSettings } from './MonitorSettings'
import { window } from '@kit.ArkUI'
import { ZoomMode, ContentRect, computeContentRect } from './Viewport'
import { ClipboardSync, SyncMode, writeLocalText } from '../shared/ClipboardSync'
import { image } from '@kit.ImageKit'
import { controller as native, CtrlStatus } from 'libentry.so'
import { AddressBook, formatControllerId, normalizeId, LinkMode as CtrlMethod, METHODS, OpenRequest, PeerBookmark, ServerProfile } from '../shared/DeskStore'
import { codecLabel, CtrlField, CtrlPhase, DECODERS, PHASES, reason, renderReason } from './CtrlModel'
import { mapKeyCode, modifierMask, mouseButtonBit } from './InputMap'
import { TEAL, SOFT, WARNING, WARNING_SOFT, INK, BODY, MUTED, PAPER, WASH, LINE, CANVAS, CODE_CAPTION, BANNER_START, GOOD, FAIR, POOR, iconTint, CONTENT_WIDTH } from '../shared/Colors'
import { LayoutState } from '../shared/LayoutState'
import { StepFlow, ConfirmButton, ClipSyncControls, ChoiceBar, DeskField, DetailRow, LanConfirmation, MainAction, Notice, PanelHeading, PanelNote, PasteTextButton, TextAction, DeskButton, ButtonVariant, ButtonSize, DeskCheck } from '../shared/UiParts'
import { ServerSettings } from '../shared/ServerSettings'

enum SessionTool { None, Clipboard, Keyboard, Details }

interface RemotePoint {
  x: number
  y: number
}

class SurfaceBridgeController extends XComponentController {
  private onCreatedCb: (surfaceId: string) => void
  private onChangedCb: (surfaceId: string, rect: SurfaceRect) => void
  private onDestroyedCb: (surfaceId: string) => void

  constructor(
    onCreated: (surfaceId: string) => void,
    onChanged: (surfaceId: string, rect: SurfaceRect) => void,
    onDestroyed: (surfaceId: string) => void
  ) {
    super()
    this.onCreatedCb = onCreated
    this.onChangedCb = onChanged
    this.onDestroyedCb = onDestroyed
  }

  onSurfaceCreated(surfaceId: string): void {
    this.onCreatedCb(surfaceId)
  }

  onSurfaceChanged(surfaceId: string, rect: SurfaceRect): void {
    this.onChangedCb(surfaceId, rect)
  }

  onSurfaceDestroyed(surfaceId: string): void {
    this.onDestroyedCb(surfaceId)
  }
}

@Component
export struct ControllerPanel {
  @BuilderParam homeHeader: () => void = this.EmptyHeader
  unattended: boolean = false
  request: OpenRequest = new OpenRequest()
  onSession: (active: boolean) => void = (_active: boolean) => {}
  @State private state: CtrlStatus = native.status()
  @Consume layout: LayoutState
  @State private method: number = CtrlMethod.Relay
  @State private decoderPref: number = 0
  @State private automatic: boolean = true
  @State private failedStep: number = -1
  @State private target: string = ''
  @State private confirmedLan: boolean = false
  @State private profile: ServerProfile = new ServerProfile()
  @State private editingServer: boolean = false
  @State private showOptions: boolean = false
  @State private showImport: boolean = false
  @StorageProp('pendingInvite') @Watch('inviteChanged') private pendingInvite: string = ''
  @State private accepted: InviteCard = new InviteCard()
  private expiryTimer: number = -1
  @State private pinsReady: boolean = false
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
  @State private receivedClip: string = ''
  @State private quickText: string = ''
  @State private peerLabel: string = ''
  @State private tip: string = ''
  @State private error: boolean = false
  @State private reading: StreamReading = new StreamReading()
  @StorageLink('streamMonitorVisible') private showMonitor: boolean = true
  @State private monitorBottom: number = 0
  @StorageProp('streamMonitorTransparency') private transparency: number = DEFAULT_TRANSPARENCY
  @State private frameMap: image.PixelMap | undefined = undefined
  @StorageProp('controllerRenderPath') private renderPath: number = 0
  @State private surfaceFailed: boolean = false
  private surfaceStartup: SurfaceStartup = new SurfaceStartup()
  @State private zoom: ZoomMode = ZoomMode.Fit
  @State private barVisible: boolean = true
  @State private fullScreen: boolean = false
  @State private qualityTip: boolean = false
  private barTimer: number = -1
  private barHovered: boolean = false
  private windowRef?: window.Window
  private changingWindow: boolean = false
  private escapeHeld: boolean = false
  private panX: number = 0
  private panY: number = 0
  private dragX: number = 0
  private dragY: number = 0
  private panning: boolean = false
  @State private barHeight: number = 46
  @State private surfaceDrawX: number = 0
  @State private surfaceDrawY: number = 0
  @State private surfaceDrawW: number = 0
  @State private surfaceDrawH: number = 0
  private rawState: CtrlStatus = native.status()
  private frameBuf: ArrayBuffer | undefined = undefined
  private activeSurfaceId: string = ''
  private surfacePxW: number = 0
  private surfacePxH: number = 0
  private surfaceController: SurfaceBridgeController = new SurfaceBridgeController(
    (surfaceId: string) => { this.handleSurfaceCreated(surfaceId) },
    (surfaceId: string, rect: SurfaceRect) => { this.handleSurfaceChanged(surfaceId, rect) },
    (surfaceId: string) => { this.handleSurfaceDestroyed(surfaceId) }
  )
  private lastUiSync: number = 0
  private lastMoveX: number = -1
  private lastMoveY: number = -1
  private lastMoveBtns: number = -1
  @State private syncMode: SyncMode = SyncMode.Off
  @State private syncInfo: string = ''
  private sync = new ClipboardSync((): boolean => {
    const current = native.status()
    return current.phase === CtrlPhase.Streaming && this.clipEnabled && current.clipPerm === 1 &&
      current.clipboard === 1 && current.encrypted === 1
  }, (text: string): boolean => native.sendClipboard(text), (mode: SyncMode, info: string) => {
    this.syncMode = mode
    this.syncInfo = info
  })
  private book: AddressBook | undefined
  @StorageProp('deskForeground') @Watch('visibilityChanged') private foreground: boolean = true
  private loop: DisplayLoop = new DisplayLoop(() => { this.refresh() }, () => { this.presentFrame() })
  @State private followsDisplay: boolean = false
  private frameGen: number = 0
  private lastSeq: number = 0
  private meter: StreamMeter = new StreamMeter()
  private pressedButtons: number = 0
  @State private viewportW: number = 0
  @State private viewportH: number = 0
  private textFocused: boolean = false
  private sessionFocused: boolean = false
  private generation: number = 0
  private scroll: Scroller = new Scroller()

  aboutToAppear(): void {
    if (this.unattended) { this.setMode(CtrlMethod.Lan) }
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      this.book = new AddressBook(ctx)
      this.bookmarks = this.book.bookmarks()
      this.pinsReady = true
      this.servers = this.book.servers()
      this.profile = new ServerProfile(this.request.server || this.servers[0])
      if (this.request.server) { this.setMode(CtrlMethod.Relay) }
      if (this.request.bookmark) { this.useBookmark(this.request.bookmark) }
    } catch {
      this.notify(tr('本地地址簿暂时不可用，仍可手动填写。'), true)
    }
    if (this.unattended) { this.prepareControllerId() }
  }

  aboutToDisappear(): void {
    this.generation++
    clearTimeout(this.expiryTimer)
    this.resetView()
    this.loop.stop()
    this.sync.stop()
    this.password = ''
    this.detachSurface()
    this.releaseMap()
    native.disconnect()
  }

  private toggleMonitor(): void {
    this.showMonitor = !this.showMonitor
    saveMonitorSettings(this.getUIContext())
    if (this.tool === SessionTool.None) { this.focusViewport() }
  }

  private notify(message: string, bad: boolean = false): void {
    // Brief acknowledgements must not resize the remote screen under the pointer.
    if (message && !bad && this.state.phase === CtrlPhase.Streaming) {
      try {
        this.getUIContext().getPromptAction().showToast({ message: message, duration: 1800 })
        this.tip = ''
        return
      } catch {
        // Fall back to the inline notice if a toast is unavailable.
      }
    }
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

  private shouldUseSurface(): boolean {
    return this.renderPath === 1 && this.state.codec === 264 && !this.surfaceFailed
  }

  private activeStreamW(): number {
    return this.rawState.streamW > 0 ? this.rawState.streamW : this.rawState.width
  }

  private activeStreamH(): number {
    return this.rawState.streamH > 0 ? this.rawState.streamH : this.rawState.height
  }

  private contentRect(): ContentRect | undefined {
    return computeContentRect(this.viewportW, this.viewportH, this.activeStreamW(), this.activeStreamH(),
      this.zoom, this.getUIContext().px2vp(1), this.panX, this.panY)
  }

  private applyZoom(next: ZoomMode): void {
    this.zoom = next
    this.panning = false
    this.panX = 0
    this.panY = 0
    this.updateSurfaceLayout()
    this.focusViewport()
    this.showBar()
  }

  private updateSurfaceLayout(): void {
    const rect = this.contentRect()
    if (rect !== undefined) {
      this.surfaceDrawX = rect.x
      this.surfaceDrawY = rect.y
      this.panX = rect.x - (this.viewportW - rect.w) / 2
      this.panY = rect.y - (this.viewportH - rect.h) / 2
      this.surfaceDrawW = rect.w
      this.surfaceDrawH = rect.h
    } else {
      this.surfaceDrawX = 0
      this.surfaceDrawY = 0
      this.surfaceDrawW = 0
      this.surfaceDrawH = 0
    }
  }

  private bindSurface(surfaceId: string, widthPx: number, heightPx: number): void {
    if (!surfaceId || widthPx <= 0 || heightPx <= 0 || !this.shouldUseSurface()) {
      return
    }
    const ok = native.setRenderSurface(surfaceId, widthPx, heightPx)
    if (!ok) {
      this.surfaceFailed = true
      this.activeSurfaceId = ''
      this.releaseMap()
      native.refresh()
    }
  }

  private detachSurface(): void {
    this.activeSurfaceId = ''
    this.surfacePxW = 0
    this.surfacePxH = 0
    this.surfaceDrawW = 0
    this.surfaceDrawH = 0
    native.clearRenderSurface()
  }

  private handleSurfaceLoad(): void {
    try {
      const id = this.surfaceController.getXComponentSurfaceId()
      if (id && id.length > 0) {
        this.activeSurfaceId = id
        this.updateSurfaceLayout()
        if (this.surfacePxW > 0 && this.surfacePxH > 0) {
          this.bindSurface(id, this.surfacePxW, this.surfacePxH)
        }
      }
    } catch {
      this.surfaceFailed = true
      this.detachSurface()
    }
  }

  private handleSurfaceCreated(surfaceId: string): void {
    this.activeSurfaceId = surfaceId
    this.updateSurfaceLayout()
    if (this.surfacePxW > 0 && this.surfacePxH > 0) {
      this.bindSurface(surfaceId, this.surfacePxW, this.surfacePxH)
    }
  }

  private handleSurfaceChanged(surfaceId: string, rect: SurfaceRect): void {
    this.activeSurfaceId = surfaceId
    const w = Math.round(rect.surfaceWidth)
    const h = Math.round(rect.surfaceHeight)
    if (w > 0 && h > 0) {
      this.surfacePxW = w
      this.surfacePxH = h
      this.updateSurfaceLayout()
      this.bindSurface(surfaceId, w, h)
    }
  }

  private handleSurfaceDestroyed(surfaceId: string): void {
    if (this.activeSurfaceId === surfaceId) {
      this.detachSurface()
    }
  }

  private inviteChanged(): void {
    if (this.pendingInvite && !this.unattended && this.state.phase === CtrlPhase.Idle) {
      // Another app cannot change the destination while the user enters a code.
      if (this.accepted.expires) { dismissInvite(); return }
      this.showImport = false
      this.notify('')
      this.scroll.scrollEdge(Edge.Top)
    }
  }

  private importCard(value: string): void {
    if (this.unattended || this.state.phase !== CtrlPhase.Idle) { return }
    if (this.pendingInvite) { this.notify(tr('请先处理当前邀请卡。'), true); return }
    if (!offerInvite(value.trim())) {
      this.notify(tr('邀请卡无效或已过期，请检查两台设备的时间，或请机主重新发送。'), true)
      return
    }
    this.notify('')
  }

  private useInvite(value: string): void {
    if (this.unattended || this.state.phase !== CtrlPhase.Idle) { return }
    const card = currentInvite(value)
    if (!card) {
      if (this.pendingInvite === value) { dismissInvite() }
      this.notify(tr('邀请卡已失效或公钥不匹配，未更改连接信息。'), true)
      return
    }
    if (this.saving || !this.pinsReady || checkPin(card, this.bookmarks) === PinCheck.Conflict) { return }
    const item = new PeerBookmark()
    item.name = tr('公钥直连邀请卡')
    item.method = CtrlMethod.Pinned
    item.address = card.address
    item.peerId = card.peerId
    item.publicKey = card.publicKey
    dismissInvite()
    this.useBookmark(item)
    this.notify('')
    this.accepted = card
    this.expiryTimer = setTimeout(() => {
      if (this.accepted.expires === card.expires && this.state.phase === CtrlPhase.Idle) { this.clearInvite(true) }
    }, Math.max(1, card.expires - Date.now()))
  }

  private clearInvite(expired: boolean = false): void {
    clearTimeout(this.expiryTimer)
    this.expiryTimer = -1
    this.accepted = new InviteCard()
    this.password = ''
    this.target = ''
    this.peerId = ''
    this.peerKey = ''
    this.bookmarkName = ''
    this.showSave = false
    this.setMode(CtrlMethod.Relay, true)
    if (expired) { this.notify(tr('邀请卡已过期，请让机主重新发送。'), true) }
  }

  private useBookmark(item: PeerBookmark): void {
    this.setMode(item.method)
    this.target = item.method === CtrlMethod.Relay ? item.peerId : item.address
    this.peerId = item.peerId
    this.peerKey = item.publicKey
    this.showSave = false
    this.showOptions = false
    this.bookmarkName = ''
    this.notify(tr('已填入「') + item.name + tr('」，请输入') + (this.unattended ? tr('访问码。') : tr('连接码。')))
    this.scroll.scrollEdge(Edge.Top)
    const epoch = this.generation
    setTimeout(() => {
      // In the smallest PC windows the system keyboard can cover the entire
      // invite. Let the user tap the code field there after reviewing it.
      if (epoch === this.generation && this.state.phase === CtrlPhase.Idle && !(this.layout.tiny && this.accepted.expires)) {
        try { this.getUIContext().getFocusController().requestFocus('connection-code') }
        catch { return }
      }
    }, 80)
  }

  private selectTarget(value: string): void {
    this.target = value
    this.failedStep = -1
    this.confirmedLan = false
    this.notify('')
    if (!this.automatic) { return }
    // A device ID cannot contain dots or a port. Direct connections still need explicit consent.
    const direct = value.includes('.') || value.includes(':')
    const next = direct ? CtrlMethod.Lan : CtrlMethod.Relay
    if (next !== this.method) {
      this.method = next
      this.password = ''
      this.editingServer = false
    }
  }

  private setMode(next: number, automatic: boolean = false): void {
    this.showImport = false
    this.failedStep = -1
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
      this.notify(tr('请输入对方的设备 ID 或 IP 地址。'), true)
      return undefined
    }
    if (this.method === CtrlMethod.Relay) {
      entry.peerId = normalizeId(target)
    } else {
      const parts = target.split(':')
      const address = parts[0].split('.')
      const port = parts.length === 1 ? '21118' : parts[1]
      if (parts.length > 2 || address.length !== 4 ||
        address.some((v: string) => !/^(0|[1-9][0-9]{0,2})$/.test(v) || Number(v) > 255) ||
        !/^[0-9]{1,5}$/.test(port) || Number(port) < 1 || Number(port) > 65535) {
        this.notify(tr('请输入有效的 IPv4 地址，可在地址后加端口，例如 192.168.1.8:21118。'), true)
        return undefined
      }
      entry.address = parts[0] + ':' + port
      if (this.method === CtrlMethod.Pinned) {
        entry.peerId = normalizeId(this.peerId)
        entry.publicKey = this.peerKey.trim()
        if (native.validateKey(entry.publicKey) !== 0) {
          this.notify(tr('请填写对方设备的完整公钥。'), true)
          return undefined
        }
      }
    }
    if (this.method !== CtrlMethod.Lan && !/^[a-zA-Z0-9_-]{1,32}$/.test(entry.peerId)) {
      this.notify(tr('请填写有效的目标设备 ID。'), true)
      return undefined
    }
    return entry
  }

  private async saveBookmark(): Promise<void> {
    if (!this.book) { this.notify(tr('本地存储不可用。'), true); return }
    if (this.saving) { return }
    const entry = this.destination()
    if (!entry) { return }
    entry.name = this.bookmarkName.trim()
    if (!entry.name) { this.notify(tr('请填写设备名称。'), true); return }
    const list = this.bookmarks.filter((item: PeerBookmark) => item.name !== entry.name)
    if (list.length >= 40) { this.notify(tr('最多保存 40 台设备，请先移除一台。'), true); return }
    list.unshift(entry)
    this.getUIContext().getFocusController().clearFocus()
    this.saving = true
    try {
      await this.book.saveBookmarks(list)
      this.bookmarks = list
      this.bookmarkName = ''
      this.showSave = false
      this.notify(tr('已收藏「') + entry.name + tr('」。'))
    } catch { this.notify(tr('保存设备书签失败。'), true) }
    finally { this.saving = false }
  }

  private async prepareControllerId(): Promise<void> {
    if (this.loadingId || this.controllerId) { return }
    this.loadingId = true
    try {
      if (!this.book) { throw new Error('No local storage') }
      this.controllerId = await this.book.controllerId()
    } catch {
      this.notify(tr('无法准备本机主控 ID，请检查应用存储后重试。'), true)
    } finally { this.loadingId = false }
  }

  private startConnect(): void {
    if (this.state.phase !== CtrlPhase.Idle || (this.pendingInvite && !this.unattended)) { return }
    const card = this.accepted
    if (card.expires) {
      if (Date.now() >= card.expires) { this.clearInvite(true); return }
      if (!this.pinsReady || checkPin(card, this.bookmarks) === PinCheck.Conflict ||
        this.method !== CtrlMethod.Pinned || this.target !== card.address ||
        this.peerKey !== card.publicKey || this.peerId !== card.peerId) {
        this.clearInvite()
        this.notify(tr('邀请卡已失效或公钥不匹配，未更改连接信息。'), true)
        return
      }
      if (!inviteCode(this.password)) { this.notify(tr('请输入机主提供的 6 位数字连接码。'), true); return }
    }
    if (this.method === CtrlMethod.Lan && !this.confirmedLan) {
      this.notify(tr('请先确认位于可信的局域网内。'), true); return
    }
    const target = this.destination()
    if (!target) { return }
    const useRelay = this.method === CtrlMethod.Relay
    const addr = useRelay ? this.profile.hbbs.trim() : target.address
    const relay = useRelay ? this.profile.hbbr.trim() : ''
    const key = useRelay ? this.profile.key.trim() : target.publicKey
    if (useRelay && native.validateServer(addr, relay, key) !== 0) {
      this.editingServer = true
      this.notify(tr('使用设备 ID 连接时，请填写自建服务器地址和公钥。'), true)
      return
    }
    this.failedStep = -1
    const pw = card.expires ? inviteCode(this.password) :
      (this.unattended ? this.password.replace(/[\s-]/g, '') : this.password)
    if (this.unattended && (!this.controllerId ||
      !/^[0-9]{6}$/.test(pw))) {
      this.notify(tr('无人值守需要本机主控 ID 和 6 位数字访问码。'), true)
      return
    }

    this.readOnly = this.startReadOnly
    this.clipEnabled = this.unattended
    this.tool = SessionTool.None
    this.receivedClip = ''
    this.quickText = ''
    this.peerLabel = ''
    this.frameGen = 0
    this.lastSeq = 0
    this.meter.reset()
    this.reading = new StreamReading()
    this.pressedButtons = 0
    this.lastMoveX = -1
    this.lastMoveY = -1
    this.lastMoveBtns = -1
    this.lastUiSync = 0
    this.sessionFocused = false
    this.surfaceFailed = false
    this.surfaceStartup.reset()
    this.detachSurface()
    this.releaseMap()
    this.notify('')

    native.setRenderPath(this.renderPath)
    const rc = native.connect(
      this.method, addr, relay, key, target.peerId, pw, this.unattended ? this.controllerId : '',
      this.decoderPref, this.readOnly, this.clipEnabled
    )
    if (rc !== 0) {
      this.notify(reason(rc), true)
      return
    }
    this.password = ''
    this.showImport = false
    this.confirmedLan = false
    this.showSave = false
    this.showOptions = false
    this.editingServer = false
    this.scroll.scrollEdge(Edge.Top)
    this.onSession(true)
    this.generation++
    native.setPreviewVisible(this.foreground)
    this.refresh()
  }

  private visibilityChanged(): void {
    if (this.foreground && this.state.phase === CtrlPhase.Idle && this.accepted.expires &&
      this.accepted.expires <= Date.now()) { this.clearInvite(true) }
    if (!this.loop.active()) { return }
    if (!this.foreground) { this.releaseButtons() }
    native.setPreviewVisible(this.foreground)
    this.refresh()
  }

  private stopSession(message: string, failed: boolean = false): void {
    const usedInvite = this.accepted.expires > 0 && this.state.phase === CtrlPhase.Streaming
    this.generation++
    this.resetView()
    this.loop.stop()
    this.pressedButtons = 0
    this.lastMoveX = -1
    this.lastMoveY = -1
    this.lastMoveBtns = -1
    this.lastUiSync = 0
    this.sessionFocused = false
    this.textFocused = false
    this.tool = SessionTool.None
    this.clipEnabled = false
    this.sync.stop()
    this.receivedClip = ''
    this.quickText = ''
    this.peerLabel = ''
    this.frameGen = 0
    this.lastSeq = 0
    this.meter.reset()
    this.reading = new StreamReading()
    this.surfaceFailed = false
    this.detachSurface()
    this.releaseMap()
    native.disconnect()
    this.rawState = native.status()
    this.state = this.rawState
    this.onSession(false)
    // A failed attempt still needs to respect the original card deadline.
    if (usedInvite || (this.accepted.expires && this.accepted.expires <= Date.now())) { this.clearInvite() }
    this.notify(message, failed)
  }

  private refresh(): void {
    const next = native.status()
    this.rawState = next
    if (next.phase === CtrlPhase.Ended || next.phase === CtrlPhase.Failed || next.phase === CtrlPhase.Idle) {
      const msg = this.unattended && next.error === 10 ?
        tr('主控 ID 或访问码不匹配。请先和机主核对，累计 5 次失败将结束授权。') : reason(next.error)
      if (next.phase === CtrlPhase.Failed) { this.failedStep = this.connectionStep() }
      this.stopSession(msg, next.phase === CtrlPhase.Failed)
      return
    }

    const prev = this.state
    const now = systemDateTime.getUptime(systemDateTime.TimeType.STARTUP)
    if ((next.phase !== CtrlPhase.Streaming || !this.clipEnabled || next.clipPerm !== 1 ||
      next.encrypted !== 1 || next.clipboard !== 1) && (this.syncMode !== SyncMode.Off || this.syncInfo)) {
      this.sync.stop()
    }
    if (next.phase === CtrlPhase.Streaming) {
      if (prev.phase !== CtrlPhase.Streaming) {
        this.showBar()
        this.peerLabel = native.text(CtrlField.PeerLabel)
        this.notify('')
      }
      if (next.text === 1 && this.clipEnabled && next.clipPerm !== 0) {
        const text = native.text(CtrlField.ReceivedText)
        if (text.length > 0) {
          this.receivedClip = text
          this.applyRemoteClip(text)
        }
      } else if (next.text < 0 && prev.text >= 0) {
        this.notify(tr('已跳过过长或不支持的剪贴板内容。'), true)
      }
      if (next.clipPerm === 0 && prev.clipPerm !== 0 && this.clipEnabled) {
        this.clipEnabled = false
        this.sync.stop()
        this.receivedClip = ''
        native.setOptions(this.readOnly, false)
      }

      const sample = this.meter.read(now, next)
      if (sample !== undefined) { this.reading = sample }
    }

    const uiChanged =
      next.phase !== prev.phase ||
      next.error !== prev.error ||
      next.codec !== prev.codec ||
      next.encrypted !== prev.encrypted ||
      next.kxVersion !== prev.kxVersion ||
      next.relay !== prev.relay ||
      next.width !== prev.width ||
      next.height !== prev.height ||
      next.streamW !== prev.streamW ||
      next.streamH !== prev.streamH ||
      next.requestedRenderPath !== prev.requestedRenderPath ||
      next.renderPath !== prev.renderPath ||
      next.renderFallback !== prev.renderFallback ||
      next.lowLatency !== prev.lowLatency ||
      next.kbPerm !== prev.kbPerm ||
      next.clipPerm !== prev.clipPerm ||
      next.readOnly !== prev.readOnly ||
      next.clipboard !== prev.clipboard ||
      next.text !== prev.text ||
      next.rttMs !== prev.rttMs
    if (uiChanged || (this.tool === SessionTool.Details && now - this.lastUiSync >= 200)) {
      this.state = next
      this.lastUiSync = now
      this.updateSurfaceLayout()
    }

    const waiting = this.foreground && next.phase === CtrlPhase.Streaming && this.shouldUseSurface() &&
      next.renderPath !== 1
    const timedOut = this.surfaceStartup.timedOut(waiting, now)
    if (this.shouldUseSurface() && (next.renderFallback !== 0 || timedOut)) {
      this.surfaceFailed = true
      this.detachSurface()
    }

    // While XComponent is mounting a hidden PixelMap can't be seen or
    // counted as presented. Start its display clock only on real fallback.
    const surface = this.shouldUseSurface()
    if (surface && this.frameMap !== undefined) { this.releaseMap() }
    const mode = !this.foreground ? DisplayMode.Hidden :
      (next.phase !== CtrlPhase.Streaming ? DisplayMode.Connecting : (surface ? DisplayMode.Surface : DisplayMode.Frames))
    this.loop.update(mode, this.getUIContext())
    if (this.followsDisplay !== this.loop.followsDisplay()) { this.followsDisplay = this.loop.followsDisplay() }
  }

  private presentFrame(): void {
    const snap = native.readFrameSnapshot(this.frameGen, this.lastSeq, this.frameBuf)
    if (!snap || snap.previewW <= 0 || snap.previewH <= 0) { return }
    // A decoder can reconfigure between two status samples. Keep geometry,
    // input mapping, and the active rendering path in step with this picture.
    if (snap.generation !== this.rawState.generation || snap.width !== this.rawState.width ||
      snap.height !== this.rawState.height) {
      this.refresh()
      if (this.rawState.phase !== CtrlPhase.Streaming || this.rawState.generation !== snap.generation ||
        this.rawState.width !== snap.width || this.rawState.height !== snap.height ||
        this.shouldUseSurface()) { return }
    }
    if (snap.generation !== this.frameGen) {
      this.lastSeq = 0
      this.frameGen = snap.generation
      this.releaseMap()
    }
    if (snap.seq <= this.lastSeq) { return }
    try {
      const map = image.createPixelMapSync(snap.rgba, {
        size: { width: snap.previewW, height: snap.previewH },
        srcPixelFormat: image.PixelMapFormat.RGBA_8888,
        pixelFormat: image.PixelMapFormat.RGBA_8888,
        editable: false
      })
      const old = this.frameMap
      this.frameMap = map
      this.frameBuf = snap.rgba
      this.lastSeq = snap.seq
      native.reportUiSubmit(true)
      if (old !== undefined) { old.release().catch(() => {}) }
    } catch {
      // Keep lastSeq unchanged so the same snapshot can be retried.
      this.frameBuf = undefined
      native.reportUiSubmit(false)
      this.notify(tr('解码画面转换失败。'), true)
    }
  }

  private showBar(): void {
    this.barVisible = true
    clearTimeout(this.barTimer)
    if (!this.barHovered && this.tool === SessionTool.None) {
      this.barTimer = setTimeout(() => {
        this.barVisible = false
        this.qualityTip = false
        if (!this.textFocused) { this.focusViewport() }
      }, 3000)
    }
  }

  private updateMonitorInset(): void {
    if (!this.fullScreen || !this.windowRef) {
      this.monitorBottom = 0
      return
    }
    // The desktop dock can overlay a fullscreen window even when the OS reports no inset.
    let bottom = 48
    try {
      const system = this.windowRef.getWindowAvoidArea(window.AvoidAreaType.TYPE_SYSTEM)
      const navigation = this.windowRef.getWindowAvoidArea(window.AvoidAreaType.TYPE_NAVIGATION_INDICATOR)
      bottom = Math.max(bottom, this.getUIContext().px2vp(Math.max(system.bottomRect.height, navigation.bottomRect.height)))
    } catch {
      // Older desktop implementations may omit the navigation indicator.
    }
    this.monitorBottom = bottom
  }

  private async toggleFullScreen(): Promise<void> {
    if (this.changingWindow) { return }
    this.changingWindow = true
    const epoch = this.generation
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      const win = this.windowRef ?? await window.getLastWindow(ctx)
      if (epoch !== this.generation) { return }
      const next = !this.fullScreen
      await win.setWindowLayoutFullScreen(next)
      if (epoch !== this.generation) {
        if (next) { await win.setWindowLayoutFullScreen(false) }
        return
      }
      this.windowRef = next ? win : undefined
      this.fullScreen = next
      this.updateMonitorInset()
      this.tool = SessionTool.None
      this.barHovered = false
      this.qualityTip = false
      clearTimeout(this.barTimer)
      if (next) { this.barVisible = false } else { this.showBar() }
      this.focusViewport()
    } catch {
      this.notify(tr('无法切换全屏，请检查窗口状态。'), true)
    } finally { this.changingWindow = false }
  }

  private resetView(): void {
    clearTimeout(this.barTimer)
    this.barHovered = false
    this.qualityTip = false
    this.barVisible = true
    this.zoom = ZoomMode.Fit
    this.panX = 0
    this.panY = 0
    this.panning = false
    this.escapeHeld = false
    if (this.windowRef) {
      this.windowRef.setWindowLayoutFullScreen(false).catch(() => {})
      this.windowRef = undefined
    }
    this.fullScreen = false
    this.monitorBottom = 0
  }

  private focusViewport(): void {
    this.textFocused = false
    try {
      this.getUIContext().getFocusController().requestFocus(this.shouldUseSurface() ? 'ctrl-surface' : 'ctrl-viewport')
    } catch {
      // Ignore during teardown.
    }
  }

  private releaseButtons(): void {
    this.panning = false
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
    if (this.readOnly) { return tr('本机只读') }
    if (this.state.kbPerm === 0) { return tr('远端只读') }
    return tr('可控制')
  }

  private toggleReadOnly(): void {
    if (this.unattended && this.readOnly) { return }
    if (!native.setOptions(!this.readOnly, this.clipEnabled)) {
      this.notify(tr('无法更改控制权限，请检查连接状态。'), true)
      return
    }
    this.readOnly = !this.readOnly
    if (this.readOnly) { this.releaseButtons() }
    this.notify(this.unattended ? tr('本次授权已改为只读。恢复操作需由机主重新授权。') :
      (this.readOnly ? tr('已切换为只读模式。') : tr('已解除本机只读限制。')))
  }

  private toggleClipChannel(): void {
    if (!native.setOptions(this.readOnly, !this.clipEnabled)) {
      this.notify(tr('无法更改剪贴板设置，请检查连接状态。'), true)
      return
    }
    this.clipEnabled = !this.clipEnabled
    if (!this.clipEnabled) {
      this.sync.stop()
      this.receivedClip = ''
    }
    this.notify(this.clipEnabled ? (this.state.clipPerm === 0 ? tr('本机已允许，请等待对方开启文本交换。') :
      tr('已开启文本交换，可手动发送。')) : tr('已关闭剪贴板交换并清空暂存文本。'))
  }

  private toggleSync(): void {
    if (this.syncMode !== SyncMode.Off) {
      this.sync.stop()
      return
    }
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    this.sync.enable(ctx)
  }

  private async applyRemoteClip(value: string): Promise<void> {
    const epoch = this.generation
    try {
      await writeLocalText(value)
    } catch {
      if (epoch === this.generation) { this.notify(tr('无法自动写入本机剪贴板。'), true) }
    }
  }

  private async copyToSystem(value: string): Promise<void> {
    if (!value) { return }
    const epoch = this.generation
    try {
      await writeLocalText(value)
      if (epoch === this.generation) { this.notify(tr('已复制到本机剪贴板。')) }
    } catch {
      if (epoch === this.generation) { this.notify(tr('写入本机剪贴板失败。'), true) }
    }
  }

  private mapCoord(localX: number, localY: number): RemotePoint | undefined {
    const rw = this.activeStreamW()
    const rh = this.activeStreamH()
    const rect = this.contentRect()
    if (rect === undefined) {
      return undefined
    }
    const u = (localX - rect.x) / rect.w
    const v = (localY - rect.y) / rect.h
    if (u < 0 || u > 1 || v < 0 || v > 1) {
      return undefined
    }
    const rx = Math.max(0, Math.min(rw - 1, Math.round(u * rw)))
    const ry = Math.max(0, Math.min(rh - 1, Math.round(v * rh)))
    return { x: rx, y: ry }
  }

  private handleMouse(ev: MouseEvent): void {
    if (ev.y <= 8 && !this.pressedButtons && !this.panning) {
      this.showBar()
      if (ev.action === MouseAction.Move || ev.action === MouseAction.Hover) { return }
    }
    if (this.zoom === ZoomMode.Original && ev.button === MouseButton.Middle) {
      if (ev.action === MouseAction.Press) {
        this.panning = true
        this.dragX = ev.x
        this.dragY = ev.y
      } else if (ev.action === MouseAction.Release) { this.panning = false }
      if (ev.action !== MouseAction.Move) { return }
    }
    if (this.panning && ev.action === MouseAction.Move) {
      this.panX += ev.x - this.dragX
      this.panY += ev.y - this.dragY
      this.dragX = ev.x
      this.dragY = ev.y
      this.updateSurfaceLayout()
      return
    }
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

  private handleFullScreenKey(ev: KeyEvent): boolean {
    if (ev.keyCode === 2070 && (this.fullScreen || this.escapeHeld)) {
      ev.stopPropagation()
      if (ev.type === KeyType.Down && !this.escapeHeld) {
        this.escapeHeld = true
        this.toggleFullScreen()
      } else if (ev.type === KeyType.Up) { this.escapeHeld = false }
      return true
    }
    return false
  }

  private handleVideoKey(ev: KeyEvent): void {
    if (this.handleFullScreenKey(ev)) { return }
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
      this.notify(tr('已发送快捷文本。'))
    } else {
      this.notify(tr('发送文本失败，请检查控制权限。'), true)
    }
  }

  private sendCtrlAltDel(): void {
    if (!this.canControl()) { return }
    native.sendKeyControl(100, true, 0)
    this.notify(tr('已发送 Ctrl+Alt+Del。'))
  }

  @Builder
  EmptyHeader() {}

  @Builder
  ControllerIdentity() {
    Column({ space: 8 }) {
      Text(tr('本机主控 ID')).fontSize(14).fontColor(BODY)
      Row({ space: 8 }) {
        Text(formatControllerId(this.controllerId) || (this.loadingId ? tr('正在准备…') : tr('暂不可用')))
          .fontSize(21).fontColor(INK).fontWeight(FontWeight.Bold).layoutWeight(1)
          .wordBreak(WordBreak.BREAK_ALL)
        if (this.controllerId.length > 0) {
          TextAction({ label: tr('复制'), icon: $r('app.media.ic_clipboard'),
            onPress: () => { this.copyToSystem(this.controllerId) } })
        } else if (!this.loadingId) {
          TextAction({ label: tr('重试'), onPress: () => { this.prepareControllerId() } })
        }
      }.width('100%')
      PanelNote({ text: tr('把主控 ID 告诉机主。对方开启值守后，使用本轮访问码连接。') })
    }.width('100%').padding(20).alignItems(HorizontalAlign.Start).backgroundColor(BANNER_START).borderRadius(14)
  }

  @Builder
  ConnectionOptions() {
    Column({ space: 12 }) {
      Text(tr('连接方式')).fontSize(14).fontColor(BODY)
      ChoiceBar({ labels: [tr('自动识别'), ...METHODS],
        selected: this.automatic ? 0 : this.method + 1,
        onSelect: (index: number) => { this.setMode(index - 1, index === 0) } })
      if (this.automatic) {
        PanelNote({ text: tr('输入 IP 地址默认使用局域网直连，设备 ID 使用自建中继；如需无服务器加密请选「公钥直连」。') })
      }
      Text(tr('视频解码')).fontSize(14).fontColor(BODY).margin({ top: 4 })
      ChoiceBar({ labels: DECODERS, selected: this.decoderPref,
        onSelect: (index: number) => { this.decoderPref = index } })
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Credentials() {
    Flex({ direction: (!this.layout.narrow || this.layout.short) ? FlexDirection.Row : FlexDirection.Column,
      justifyContent: FlexAlign.SpaceBetween, alignItems: ItemAlign.Start }) {
      Column() {
        Row({ space: 8 }) {
          Column() {
            DeskField({ label: tr('对方设备'), value: this.target, limit: 32, dense: this.layout.tiny,
              hint: this.automatic ? tr('设备 ID 或 IP 地址') : (this.method === CtrlMethod.Relay ? tr('目标设备 ID') : tr('IP 地址或 IP:端口')),
              interceptPaste: (v: string): boolean => {
                if (this.unattended || !v.trim().startsWith('OHDesk/')) { return false }
                this.importCard(v)
                return true
              },
              onEdit: (v: string) => {
                // Recreating the form after a call can echo its initial text.
                if (v !== this.target) { this.selectTarget(v) }
              } })
          }.layoutWeight(1)
          if (this.automatic && this.target.trim()) {
            Text(this.method === CtrlMethod.Lan ? tr('自动 · 局域网') : tr('自动 · 自建中继'))
              .fontSize(13).fontColor(TEAL).backgroundColor(SOFT).borderRadius(8)
              .padding({ left: 8, right: 8, top: 6, bottom: 6 })
          }
        }.width('100%').alignItems(VerticalAlign.Bottom)
      }.width((!this.layout.narrow || this.layout.short) ? '53%' : '100%')
      Column() {
        DeskField({ fieldId: 'connection-code', label: this.unattended ? tr('访问码') : tr('连接码'), value: this.password, dense: this.layout.tiny,
          kind: this.unattended ? InputType.NUMBER_PASSWORD : InputType.Password,
          hint: this.unattended ? tr('6 位数字访问码') : (this.layout.tiny ? tr('连接码') : tr('连接码或访问密码')),
          onEdit: (v: string) => { this.password = v }, onDone: () => { this.startConnect() } })
      }.width((!this.layout.narrow || this.layout.short) ? '44.5%' : '100%').margin({ top: (!this.layout.narrow || this.layout.short) ? 0 : 14 })
    }.width('100%')
    if (this.method === CtrlMethod.Lan) {
      LanConfirmation({ accepted: $confirmedLan, dense: this.layout.tiny })
    } else if (this.method === CtrlMethod.Pinned) {
      DeskField({ label: tr('目标设备 ID'), value: this.peerId, hint: tr('对方显示的设备 ID'), limit: 32,
        onEdit: (v: string) => {
          if (v !== this.peerId) { this.password = ''; this.peerId = v }
        } })
      DeskField({ label: tr('设备公钥'), value: this.peerKey, hint: tr('对方设备的 Ed25519 公钥'), limit: 64,
        onEdit: (v: string) => {
          if (v !== this.peerKey) { this.password = ''; this.peerKey = v }
        } })
    } else if (this.target.trim() || !this.automatic || this.showOptions || this.editingServer) {
      ServerSettings({ profile: $profile, profiles: $servers, expanded: $editingServer, book: this.book,
        onSelect: () => { this.password = ''; this.notify('') } })
    }
  }

  @Builder
  SaveDevice() {
    Row({ space: 10 }) {
      Column() {
        DeskField({ value: this.bookmarkName, hint: tr('设备名称'), limit: 24,
          onEdit: (v: string) => { this.bookmarkName = v }, onDone: () => { this.saveBookmark() } })
      }.layoutWeight(1)
      DeskButton({ label: tr('保存'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M, ready: !this.saving,
        onPress: () => { this.saveBookmark() } })
    }.width('100%')
  }

  @Builder
  Actions() {
    Row({ space: 6 }) {
      DeskCheck({ checked: this.startReadOnly, label: tr('仅观看'),
        onToggle: (value: boolean) => { this.startReadOnly = value } })
      Text(tr('仅观看')).fontSize(14).fontColor(BODY).onClick(() => { this.startReadOnly = !this.startReadOnly })
      if (this.target.trim() || this.showSave) {
        TextAction({ label: this.showSave ? tr('取消收藏') : tr('收藏设备'), icon: $r('app.media.ic_device_bookmark'),
          onPress: () => { this.showSave = !this.showSave } })
      }
      Blank()
      if ((!this.layout.narrow || this.layout.short)) {
        Column() { this.ConnectButton() }.width(this.layout.short ? 120 : 164)
      }
    }.width('100%')
    if (!(!this.layout.narrow || this.layout.short)) { this.ConnectButton() }
  }

  @Builder
  ConnectButton() {
    MainAction({ label: this.startReadOnly ? tr('开始观看') : tr('开始远控'), dense: this.layout.tiny,
      ready: !this.loadingId && (!this.unattended || !!this.controllerId) && (this.method !== CtrlMethod.Lan || this.confirmedLan),
      onPress: () => { this.startConnect() } })
  }

  @Builder
  Favorites() {
    Column({ space: 10 }) {
      Divider().color(LINE).margin({ bottom: 10 })
      Text(tr('常用设备')).fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK)
      ForEach(this.bookmarks.slice(0, 6), (item: PeerBookmark) => {
        Button({ type: ButtonType.Normal }) {
          Row({ space: 12 }) {
            Image($r('app.media.ic_nav_control')).width(22).height(22).colorFilter(iconTint(this.getUIContext(), BODY))
            Column({ space: 4 }) {
              Text(item.name).fontSize(15).fontWeight(FontWeight.Medium).fontColor(INK)
                .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
              Text(tr(METHODS[item.method]) + '  ·  ' + (item.peerId || item.address)).fontSize(13).fontColor(MUTED)
                .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
            }.hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).layoutWeight(1).alignItems(HorizontalAlign.Start)
            Text(tr('填入')).fontSize(14).fontColor(TEAL)
          }.width('100%').padding({ left: 14, right: 14 })
        }.hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).width('100%').height(64).borderRadius(10).backgroundColor(WASH)
          .onClick(() => { this.useBookmark(item) })
      }, (item: PeerBookmark) => item.name + item.method + item.address + item.peerId + item.publicKey)
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Setup() {
    Column({ space: this.layout.tiny ? 6 : (this.layout.short ? 12 : 32) }) {
      if (this.unattended) { this.ControllerIdentity() }
      else { this.homeHeader() }
      Column({ space: this.layout.tiny ? 6 : (this.layout.short ? 8 : 16) }) {
        Row({ space: 8 }) {
          Text(tr('控制远端')).minFontSize(14).maxFontSize(this.layout.tiny ? 17 : 22).maxLines(1)
            .fontWeight(FontWeight.Bold).fontColor(INK).layoutWeight(1)
          if (!this.unattended && !this.pendingInvite) {
            TextAction({ label: tr('邀请卡'), selected: this.showImport, color: this.showImport ? TEAL : BODY,
              icon: $r('app.media.ic_nav_share'), onPress: () => { this.showImport = !this.showImport } })
          }
          TextAction({ label: this.showOptions ? tr('收起设置') : tr('连接设置'), color: this.showOptions ? TEAL : BODY,
            icon: $r('app.media.ic_diagnostics'), onPress: () => { this.showOptions = !this.showOptions } })
        }.width('100%')
        if (this.showImport && !this.unattended && !this.pendingInvite) {
          Row({ space: 10 }) {
            Text(tr('粘贴机主复制的邀请卡，也可在「对方设备」按 Ctrl+V。'))
              .fontSize(14).lineHeight(20).fontColor(BODY).layoutWeight(1)
            PasteTextButton({ onPaste: (value: string) => { this.importCard(value) },
              onError: (message: string) => { this.notify(message, true) } })
          }.width('100%').padding(12).backgroundColor(WASH).borderRadius(10)
        }
        if (this.showOptions) { this.ConnectionOptions() }
        this.Credentials()
        if (this.unattended && this.startReadOnly) {
          PanelNote({ text: tr('仅观看会收回本轮值守的键鼠权限。恢复操作需要机主重新授权。') })
        }
        if (this.showSave) { this.SaveDevice() }
        if (this.failedStep >= 0 && this.error) {
          StepFlow({ labels: this.connectionSteps(), current: this.failedStep, failed: true })
        }
        if (this.tip) { Notice({ text: this.tip, error: this.error }) }
        this.Actions()
      }.width('100%').alignItems(HorizontalAlign.Start)
      if (this.bookmarks.length > 0) { this.Favorites() }
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  InviteSetup() {
    Column({ space: this.layout.tiny ? 6 : 16 }) {
      if (!this.layout.short) {
        StepFlow({ labels: [tr('核对设备'), tr('输入连接码'), tr('等待对方同意')], current: this.accepted.expires ? 1 : 0 })
      }
      InviteReview({ value: this.pendingInvite, accepted: this.accepted, bookmarks: this.bookmarks,
        pinsReady: this.pinsReady && (!this.saving || this.accepted.expires > 0),
        onUse: (value: string) => { this.useInvite(value) },
        onCancel: () => { this.clearInvite() } })
      if (this.accepted.expires) {
        DeskField({ fieldId: 'connection-code', label: tr('连接码'), value: this.password,
          dense: this.layout.tiny, kind: InputType.Password, hint: tr('请输入机主提供的 6 位数字连接码。'),
          onEdit: (v: string) => { this.password = v }, onDone: () => { this.startConnect() } })
        if (this.showSave) { this.SaveDevice() }
        if (this.tip) { Notice({ text: this.tip, error: this.error }) }
        this.Actions()
      }
    }.width('100%').constraintSize({ maxWidth: 620 }).alignItems(HorizontalAlign.Start)
  }

  private connectionSteps(): string[] {
    const steps: string[] = [this.method === CtrlMethod.Relay ? tr('连接服务器') : tr('连接设备')]
    if (this.method !== CtrlMethod.Lan) { steps.push(tr('加密握手')) }
    steps.push(tr('验证'))
    if (!this.unattended) { steps.push(tr('等待同意')) }
    steps.push(tr('首帧'))
    return steps
  }

  private connectionStep(): number {
    const phase = this.state.phase
    if (phase === CtrlPhase.Connecting || phase === CtrlPhase.Idle) { return 0 }
    const steps = this.connectionSteps()
    if (phase === CtrlPhase.Streaming) { return steps.length - 1 }
    if (phase === CtrlPhase.WaitingApproval && !this.unattended) { return steps.indexOf(tr('等待同意')) }
    if (phase === CtrlPhase.Handshaking && this.method !== CtrlMethod.Lan) { return 1 }
    return steps.indexOf(tr('验证'))
  }

  @Builder
  ConnectingCard() {
    Column({ space: 16 }) {
      StepFlow({ labels: this.connectionSteps(), current: this.connectionStep() })
      LoadingProgress().width(36).height(36).color(TEAL)
      PanelHeading({ text: this.state.phase === CtrlPhase.Streaming ? tr('等待远端首帧') :
        this.unattended && this.state.phase === CtrlPhase.Authenticating ?
        tr('正在验证主控 ID 和访问码') : tr(PHASES[this.state.phase]) })
      Text(this.state.phase === CtrlPhase.WaitingApproval ? tr('请等待对方同意共享屏幕。') : this.target)
        .fontSize(15).fontColor(MUTED).textAlign(TextAlign.Center).wordBreak(WordBreak.BREAK_ALL)
      Row({ space: 12 }) {
        Row({ space: 5 }) {
          Image(this.state.encrypted === 1 ? $r('app.media.ic_shield_lock') : $r('app.media.ic_warning'))
            .width(14).height(14)
            .colorFilter(iconTint(this.getUIContext(), this.state.encrypted === 1 ? TEAL : WARNING))
          Text(this.state.encrypted === 1 ? tr('端到端加密 · KX v') + this.state.kxVersion :
            (this.method === CtrlMethod.Lan ? tr('未加密直连') : tr('等待加密握手')))
            .fontSize(13).fontColor(this.state.encrypted === 1 ? TEAL : WARNING)
        }.padding({ left: 10, right: 10, top: 4, bottom: 4 }).borderRadius(8)
          .backgroundColor(this.state.encrypted === 1 ? SOFT : WARNING_SOFT)
          .alignItems(VerticalAlign.Center)
        Text(this.state.relay === 1 ? tr('自建中继') : tr('直连')).fontSize(13).fontColor(MUTED)
      }
      DeskButton({ label: tr('取消连接'), variant: ButtonVariant.Ghost, buttonSize: ButtonSize.M,
        onPress: () => { this.stopSession(tr('已取消连接。')) } })
    }.width('100%').padding(this.layout.tiny ? 8 : 24).alignItems(HorizontalAlign.Center)
  }

  private toggleTool(next: SessionTool): void {
    this.tool = this.tool === next ? SessionTool.None : next
    this.showBar()
    this.notify('')
    if (this.tool === SessionTool.Details) {
      this.state = this.rawState
      this.lastUiSync = systemDateTime.getUptime(systemDateTime.TimeType.STARTUP)
    } else if (this.tool === SessionTool.None) {
      this.focusViewport()
    }
  }

  @Builder
  SessionActions() {
    Row({ space: 6 }) {
      if (!this.unattended || (!this.readOnly && this.state.kbPerm === 1)) {
        TextAction({ label: this.readOnly ? tr('解除只读') : tr('仅观看'), icon: $r('app.media.ic_eye_readonly'),
          color: this.readOnly ? TEAL : BODY, selected: this.readOnly, onPress: () => { this.toggleReadOnly() } })
      }
      TextAction({ label: tr('剪贴板'), icon: $r('app.media.ic_clipboard'), color: this.clipEnabled ? TEAL : BODY,
        selected: this.tool === SessionTool.Clipboard, onPress: () => { this.toggleTool(SessionTool.Clipboard) } })
      TextAction({ label: tr('快捷输入'), icon: $r('app.media.ic_keyboard_control'), color: BODY,
        selected: this.tool === SessionTool.Keyboard, onPress: () => { this.toggleTool(SessionTool.Keyboard) } })
      TextAction({ label: this.fullScreen ? tr('退出全屏') : tr('全屏'), color: BODY,
        onPress: () => { this.toggleFullScreen() } })
      TextAction({ label: this.showMonitor ? tr('隐藏监控') : tr('显示监控'),
        color: this.showMonitor ? TEAL : BODY, selected: this.showMonitor, onPress: () => { this.toggleMonitor() } })
      TextAction({ label: tr('详情'), icon: $r('app.media.ic_diagnostics'), color: BODY,
        selected: this.tool === SessionTool.Details, onPress: () => { this.toggleTool(SessionTool.Details) } })
    }
  }

  @Builder
  StreamBar() {
    Column({ space: 4 }) {
      Row({ space: 8 }) {
        Image(this.state.encrypted === 1 ? $r('app.media.ic_shield_lock') : $r('app.media.ic_warning'))
          .width(17).height(17).colorFilter(iconTint(this.getUIContext(), this.state.encrypted === 1 ? TEAL : WARNING))
        Text(this.state.encrypted === 1 ? tr('已加密') : tr('未加密')).fontSize(13)
          .fontColor(this.state.encrypted === 1 ? TEAL : WARNING)
        Text(this.controlBadge()).fontSize(13).fontWeight(FontWeight.Medium).fontColor(BODY)
        if (this.viewportW >= 1000) {
          Text(this.peerLabel || this.target).fontSize(14).fontColor(MUTED)
            .maxLines(1).layoutWeight(1).textOverflow({ overflow: TextOverflow.Ellipsis })
          this.SessionActions()
        } else {
          Blank()
        }
        Circle().width(10).height(10)
          .fill(this.state.rttMs < 0 ? MUTED : (this.state.rttMs < 80 ? GOOD : (this.state.rttMs < 200 ? FAIR : POOR)))
          .accessibilityText(tr('连接质量'))
          .onHover((hover: boolean) => { this.qualityTip = hover })
          .bindPopup(this.qualityTip, { message: (this.state.rttMs < 0 ? tr('等待探测') : this.state.rttMs + ' ms') +
            ' · ' + this.reading.submitFps + ' FPS · ' + this.reading.mbps + ' Mbps', placement: Placement.Bottom })
        ConfirmButton({ label: tr('断开'), onConfirm: () => { this.stopSession(tr('已断开连接。')) } })
      }.width('100%')
      if (this.viewportW < 1000) {
        Scroll() {
          this.SessionActions()
        }.width('100%').align(Alignment.Start).scrollable(ScrollDirection.Horizontal).scrollBar(BarState.Auto)
      }
    }.width('100%').padding({ left: 12, right: 12, top: 6, bottom: 6 }).backgroundColor(PAPER)
      .onHover((hover: boolean) => {
        this.barHovered = hover
        this.showBar()
      })
  }

  @Builder
  ClipDrawer() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        Text(this.state.encrypted === 1 ? tr('加密文本剪贴板') : tr('文本剪贴板 · 未加密'))
          .fontSize(14).fontWeight(FontWeight.Medium).fontColor(INK).layoutWeight(1)
        Text(this.state.clipPerm === 0 ? tr('对方未开启剪贴板') : (this.clipEnabled ? tr('已开启') : tr('未开启')))
          .fontSize(12).fontColor(MUTED)
        DeskButton({ label: this.clipEnabled ? tr('关闭交换') : tr('开启交换'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.S,
          onPress: () => { this.toggleClipChannel() } })
      }.width('100%')
      if (this.clipEnabled && this.state.clipPerm !== 0) {
        ClipSyncControls({ mode: this.syncMode, info: this.syncInfo,
          encrypted: this.state.encrypted === 1 && this.state.clipPerm === 1,
          onToggle: () => { this.toggleSync() } })
        Row({ space: 8 }) {
          PasteTextButton({
            onPaste: (text: string) => {
              if (native.sendClipboard(text)) {
                this.notify(tr('已同步本机剪贴板到对方。'))
              } else {
                this.notify(tr('发送失败，请检查文本长度或对方授权状态。'), true)
              }
            },
            onError: (message: string) => { this.notify(message, true) }
          })
          Text(tr('收到文本自动覆盖本机剪贴板（≤ 8 KiB）。点「粘贴」手动发送。'))
            .fontSize(12).fontColor(MUTED).layoutWeight(1)
        }.width('100%')
        if (this.receivedClip.length > 0) {
          Row({ space: 8 }) {
            Text(this.receivedClip).fontSize(13).fontColor(BODY).layoutWeight(1).maxLines(2)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
            DeskButton({ label: tr('清除'), variant: ButtonVariant.Ghost, buttonSize: ButtonSize.S,
              onPress: () => { this.receivedClip = '' } })
          }.width('100%').padding(8).backgroundColor(WASH).borderRadius(8)
        }
      }
    }.width('100%').padding(12).backgroundColor(PAPER).borderRadius(12)
  }

  @Builder
  QuickDrawer() {
    Column({ space: 8 }) {
      TextInput({ text: this.quickText, placeholder: tr('快捷输入文本（适用于中文/IME 直发）') })
        .fontColor(INK).placeholderColor(MUTED)
        .width('100%').height(40).fontSize(14).backgroundColor(WASH).borderRadius(8)
        .onFocus(() => { this.textFocused = true })
        .onBlur(() => { this.textFocused = false })
        .onChange((v: string) => { this.quickText = v })
        .onSubmit(() => { this.sendQuickText() })
      DeskButton({ label: tr('发送文本'), variant: ButtonVariant.Primary, buttonSize: ButtonSize.S, ready: this.canControl() && this.quickText.length > 0,
        onPress: () => { this.sendQuickText() } })
      DeskButton({ label: 'Ctrl+Alt+Del', variant: ButtonVariant.Secondary, buttonSize: ButtonSize.S, ready: this.canControl(),
        onPress: () => { this.sendCtrlAltDel() } })
    }.width('100%').padding(12).backgroundColor(PAPER).borderRadius(12)
  }

  @Builder
  DiagDrawer() {
    Column({ space: 6 }) {
      Row() {
        Text(tr('连接详情')).fontSize(15).fontWeight(FontWeight.Medium).fontColor(INK).layoutWeight(1)
        TextAction({ label: tr('刷新画面'), icon: $r('app.media.ic_refresh'), onPress: () => { native.refresh() } })
      }.width('100%')
      MonitorTransparencySlider()
      ChoiceBar({ labels: [tr('适应窗口'), tr('原始 1:1'), tr('填充')], selected: this.zoom,
        onSelect: (index: number) => { this.applyZoom(index) } })
      if (this.zoom === ZoomMode.Original) {
        PanelNote({ text: tr('按住鼠标中键拖动画面。') })
      }
      DetailRow({ label: tr('传输路径'), value: this.state.relay === 1 ? tr('自建中继 (hbbs + hbbr)') : tr(METHODS[this.method]), compact: true })
      DetailRow({ label: tr('安全状态'), value: this.state.encrypted === 1 ? tr('端到端加密 · KX v') + this.state.kxVersion : tr('未加密明文'), compact: true })
      DetailRow({ label: tr('远端分辨率'), value: this.state.width + ' × ' + this.state.height, compact: true })
      DetailRow({ label: tr('当前解码器'), value: codecLabel(this.state.codec, this.state.decoder), compact: true })
      DetailRow({ label: tr('渲染路径'), value: this.state.renderPath === 1 ?
        (this.state.lowLatency === 1 ? tr('Surface 直渲染 · 低延迟') : tr('Surface 直渲染')) :
        (this.shouldUseSurface() ? tr('正在准备直渲染') :
          'PixelMap · ' + (this.followsDisplay ? 'DisplaySync' : tr('定时刷新'))), compact: true })
      if (this.state.requestedRenderPath === 1 && this.state.renderPath !== 1 && !this.shouldUseSurface()) {
        DetailRow({ label: tr('兼容模式原因'), value: renderReason(this.state.renderFallback), compact: true })
      }
      DetailRow({ label: tr('解码帧率 / 提交帧率'), value: this.reading.decFps + ' / ' + this.reading.submitFps + ' fps', compact: true })
      DetailRow({ label: tr('视频码率'), value: this.reading.mbps + ' Mbps', compact: true })
      DetailRow({ label: tr('网络往返时延'), value: this.state.rttMs >= 0 ? this.state.rttMs + ' ms' : tr('等待探测'), compact: true })
      DetailRow({ label: tr('收帧 / 解码 / 提交 / 丢弃'), value: this.state.rx + ' / ' + this.state.dec + ' / ' + this.state.uiSubmitted + ' / ' + this.state.dropped, compact: true })
      DetailRow({ label: tr('解码错误 / 已发输入'), value: this.state.decError + ' / ' + this.state.tx, compact: true })
      DetailRow({ label: tr('累计接收视频量'), value: (this.state.bytes / 1048576).toFixed(2) + ' MiB', compact: true })
    }.width('100%').padding(14).backgroundColor(PAPER).borderRadius(12)
  }

  @Builder
  StreamingView() {
    Stack({ alignContent: Alignment.TopEnd }) {
      Stack({ alignContent: Alignment.TopStart }) {
        if (this.shouldUseSurface()) {
          XComponent({
            type: XComponentType.SURFACE,
            controller: this.surfaceController
          })
            .id('ctrl-surface')
            .width(this.surfaceDrawW > 0 ? this.surfaceDrawW : '100%')
            .height(this.surfaceDrawH > 0 ? this.surfaceDrawH : '100%')
            .position({ x: this.surfaceDrawX, y: this.surfaceDrawY })
            .focusable(true)
            .focusOnTouch(true)
            .onLoad(() => { this.handleSurfaceLoad() })
            .onAreaChange((_old: Area, area: Area) => {
              if (!this.sessionFocused && Number(area.width) > 0 && Number(area.height) > 0) {
                this.sessionFocused = true
                if (this.tool === SessionTool.None && !this.textFocused) { this.focusViewport() }
              }
            })
            .onBlur(() => { this.releaseButtons() })
            .onKeyEvent((ev: KeyEvent) => { this.handleVideoKey(ev) })
        } else if (this.frameMap !== undefined) {
          Image(this.frameMap)
            .id('ctrl-viewport')
            .width(this.surfaceDrawW > 0 ? this.surfaceDrawW : '100%')
            .height(this.surfaceDrawH > 0 ? this.surfaceDrawH : '100%')
            .objectFit(ImageFit.Fill)
            .draggable(false)
            .position({ x: this.surfaceDrawX, y: this.surfaceDrawY })
            .focusable(true)
            .focusOnTouch(true)
            .onAreaChange((_old: Area, area: Area) => {
              // Focus the mounted image once, without stealing focus from an open tool.
              if (!this.sessionFocused && Number(area.width) > 0 && Number(area.height) > 0) {
                this.sessionFocused = true
                if (this.tool === SessionTool.None && !this.textFocused) { this.focusViewport() }
              }
            })
            .onBlur(() => { this.releaseButtons() })
            .onKeyEvent((ev: KeyEvent) => { this.handleVideoKey(ev) })
        } else {
          Text(tr('等待远端首帧画面…')).fontSize(16).fontColor(CODE_CAPTION)
        }
      }
      .width('100%')
      .height('100%').clip(true)
      .backgroundColor(CANVAS)
      .onAreaChange((_old: Area, area: Area) => {
        this.viewportW = Number(area.width)
        this.viewportH = Number(area.height)
        this.updateMonitorInset()
        this.updateSurfaceLayout()
      })
      .onMouse((ev: MouseEvent) => { this.handleMouse(ev) })
      .onHover((hover: boolean) => { if (!hover) { this.panning = false } })
      .onAxisEvent((ev: AxisEvent) => { this.handleAxis(ev) })
      // The HUD is a sibling of the video, independent of zoom, panning and toolbar visibility.
      if (this.showMonitor) {
        Stack({ alignContent: Alignment.BottomEnd }) {
          StreamMonitor({
            reading: this.reading, transparency: this.transparency,
            compact: this.viewportH - this.monitorBottom < 280 || this.viewportW < 360,
            transport: 'TCP · ' + (this.state.relay === 1 ? tr('自建中继') :
              (this.method === CtrlMethod.Lan ? 'LAN' : tr('公钥直连'))),
            resolution: this.state.streamW > 0 && this.state.streamH > 0 ?
              this.state.streamW + '×' + this.state.streamH :
              (this.state.width > 0 && this.state.height > 0 ? this.state.width + '×' + this.state.height : '—'),
            rttMs: this.state.rttMs
          })
        }.width('100%').height('100%').clip(true)
          .padding({ right: this.tool !== SessionTool.None && this.viewportW >= 540 ? 360 : 0, bottom: this.monitorBottom })
          .hitTestBehavior(HitTestMode.BLOCK_DESCENDANTS).focusable(false)
      }
      if (this.barVisible) {
        Column() {
          this.StreamBar()
          if (this.tip) { Notice({ text: this.tip, error: this.error }) }
        }.width('100%').align(Alignment.Top)
          .onAreaChange((_old: Area, area: Area) => { this.barHeight = Number(area.height) })
      } else if (this.tip) {
        Notice({ text: this.tip, error: this.error })
      }
      if (this.tool !== SessionTool.None) {
        Column() {
          Row() {
            Blank()
            TextAction({ label: tr('收起'), onPress: () => { this.toggleTool(this.tool) } })
          }.width('100%').padding({ right: 12 })
          Scroll() {
            Column() {
              if (this.tool === SessionTool.Clipboard) { this.ClipDrawer() }
              else if (this.tool === SessionTool.Keyboard) { this.QuickDrawer() }
              else if (this.tool === SessionTool.Details) { this.DiagDrawer() }
            }.width('100%')
          }.width('100%').layoutWeight(1).align(Alignment.Top).scrollBar(BarState.Auto)
        }.width(360).constraintSize({ maxWidth: '100%' }).height('calc(100% - ' + this.barHeight + 'vp)')
          .backgroundColor(PAPER).margin({ top: this.barHeight })
          .border({ width: { left: 1 }, color: LINE })
      }
    }.width('100%').layoutWeight(1)
      .onKeyEvent((ev: KeyEvent) => { this.handleFullScreenKey(ev) })
  }

  build() {
    Column({ space: 8 }) {
      if (this.state.phase === CtrlPhase.Streaming && (this.frameMap !== undefined || this.shouldUseSurface())) {
        this.StreamingView()
      } else {
        Scroll(this.scroll) {
          Column() {
            if (this.state.phase !== CtrlPhase.Idle) { this.ConnectingCard() }
            else if (!this.unattended && (this.pendingInvite || this.accepted.expires)) { this.InviteSetup() }
            else { this.Setup() }
          }.width('100%').constraintSize({ maxWidth: this.unattended ? 700 : CONTENT_WIDTH })
            .padding({ left: this.layout.short || !(!this.layout.narrow || this.layout.short) ? 16 : 32, right: this.layout.short || !(!this.layout.narrow || this.layout.short) ? 16 : 32,
              top: this.layout.tiny ? 6 : (this.layout.short ? 12 : 32), bottom: this.layout.tiny ? 6 : (this.layout.short ? 8 : 28) })
        }.width('100%').layoutWeight(1).align(this.state.phase === CtrlPhase.Idle ? Alignment.Top : Alignment.Center)
          .scrollBar(BarState.Auto)
      }
    }.width('100%').height('100%').backgroundColor(PAPER)
  }
}
