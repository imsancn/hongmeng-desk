// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from '../shared/Language'
import { common } from '@kit.AbilityKit'
import { CLIP, hasGrant, savedTarget, saveTarget } from '../shared/HostPermissions'
import { ClipboardSync, SyncMode, clipboardInForeground, writeLocalText } from '../shared/ClipboardSync'
import { host as native, controller, HostStatus } from 'libentry.so'
import { makeInvite } from '../shared/InviteCard'
import { InvitePicker } from './InvitePicker'
import { sendToPeer, TrustedPeer } from './TrustedDevices'
import { AddressBook, Contact, normalizeId, LinkMode as Method, METHODS, OpenRequest, ServerProfile } from '../shared/DeskStore'
import { ENCODERS, Field, Phase, PHASES, reason } from './HostModel'
import { timeLeft } from '../shared/TimeLeft'
import { InviteKey } from '../shared/InviteKey'
import { CUSTOM_DURATION, DURATION_NAMES, DURATION_UNITS, durationLimit, durationMinutes,
  STANDBY_ENCODERS, formatAccessCode, screenActive,
  historyLine, lastIssue, stageTitle } from './Unattended'
import { TEAL, SOFT, WARNING, WARNING_SOFT, RED, INK, BODY, MUTED, PAPER, WASH, LINE, CODE_BG, CODE_TEXT, CODE_CAPTION, CODE_ACTION, ON_CODE, BANNER_START, iconTint } from '../shared/Colors'
import { LayoutState } from '../shared/LayoutState'
import { DeskCheck, StepFlow, ConfirmButton, ClipSyncControls, ChoiceBar, DeskField, DetailRow, LanConfirmation, MainAction, Notice, PanelHeading, PanelNote, PasteTextButton, TextAction, DeskButton, ButtonVariant, ButtonSize } from '../shared/UiParts'
import { ServerSettings } from '../shared/ServerSettings'

@Component
export struct HostPanel {
  request: OpenRequest = new OpenRequest()
  onSession: (active: boolean) => void = (_active: boolean) => {}
  @State private state: HostStatus = native.status()
  @Consume layout: LayoutState
  @State private editingAddress: boolean = false
  @State private method: number = Method.Lan
  @State private encoder: number = 0
  @State private ips: string[] = []
  @State private ip: string = ''
  @State private port: string = '21118'
  @State private confirmedLan: boolean = false
  @State private profile: ServerProfile = new ServerProfile()
  @State private editingServer: boolean = false
  @State private showSettings: boolean = false
  @State private showDetails: boolean = false
  @State private showLeaseHelp: boolean = false
  @State private servers: ServerProfile[] = []
  @State private contacts: Contact[] = []
  @State private password: string = ''
  @State private deviceId: string = ''
  @State private publicKey: string = ''
  @State private recipient: TrustedPeer = new TrustedPeer()
  @State private sendingCard: boolean = false
  @State private peer: string = ''
  @State private peerId: string = ''
  @State private tip: string = ''
  @State private error: boolean = false
  @State private fps: string = '—'
  @State private rate: string = '—'
  unattended: boolean = false
  @State private targetId: string = ''
  @State private durationIndex: number = 0
  @State private customAmount: string = ''
  @State private customUnit: number = 0
  @State private events: string[] = []
  @State private historyError: boolean = false
  private loggingLease: boolean = false
  private book: AddressBook | undefined
  private filesDir: string = ''
  private timer: number = -1
  private lastSample: number = 0
  private lastFrames: number = 0
  private lastBytes: number = 0
  private generation: number = 0
  @State private syncMode: SyncMode = SyncMode.Off
  @State private syncInfo: string = ''
  @State private rememberSync: boolean = false
  @State private clipboardAfterScreen: boolean = false
  private sync = new ClipboardSync((): boolean => {
    const current = native.status()
    return current.phase === Phase.Sharing && current.clipboard === 1 && this.syncTransportAllowed(current) &&
      current.sessions === this.state.sessions && current.remaining !== 0 &&
      (this.syncMode !== SyncMode.Requesting || current.control === 0)
  }, (text: string): boolean => native.sendText(text), (mode: SyncMode, info: string) => {
    this.syncMode = mode
    this.syncInfo = info
  }, true)
  private scroll: Scroller = new Scroller()

  private syncTransportAllowed(status: HostStatus): boolean {
    return this.method === Method.Lan ? this.confirmedLan : status.encrypted === 1
  }

  aboutToAppear(): void {
    this.reloadIps()
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      this.filesDir = ctx.filesDir
      this.book = new AddressBook(ctx)
      this.events = this.book.history()
      this.servers = this.book.servers()
      this.contacts = this.book.contacts()
      this.profile = new ServerProfile(this.request.server || this.servers[0])
      if (this.request.server) { this.setMode(Method.Relay) }
      if (this.unattended) {
        if (this.request.contact) {
          this.targetId = this.request.contact.id
        } else {
          this.targetId = this.book.lastTargetId() || (this.contacts.length > 0 ? this.contacts[0].id : '')
        }
      }
    } catch { this.notify(tr('本地地址簿暂时不可用，仍可手动填写。'), true) }
  }

  aboutToDisappear(): void {
    this.generation++
    clearInterval(this.timer)
    this.sync.stop()
    this.password = ''
    native.stop()
    if (this.loggingLease) { this.logEvent(tr('关闭窗口，已停止')); this.loggingLease = false }
  }

  private logEvent(event: string): void {
    this.events = [historyLine(this.targetId, event), ...this.events].slice(0, 16)
    if (!this.book) { this.historyError = true; return }
    this.book.saveHistory(this.events).catch(() => { this.historyError = true })
  }

  private updateLease(next: HostStatus): void {
    if (next.denied > this.state.denied) { this.logEvent(tr('验证失败，累计 ') + next.denied + tr(' 次')) }
    if (next.sessions > this.state.sessions) {
      this.logEvent((next.encrypted === 1 ? tr('加密接入，第 ') : tr('局域网接入，第 ')) + next.sessions + tr(' 次'))
    }
    if (next.phase === Phase.Reconnecting && this.state.phase === Phase.Sharing) {
      this.logEvent(tr('主控离线，等待重连'))
    }
    if (next.control === 1 && this.state.control === 0) { this.logEvent(tr('键鼠控制已生效')) }
    if (this.state.pregranted === 1 && next.pregranted === 0 &&
      next.phase !== Phase.Ended && next.phase !== Phase.Failed) {
      this.logEvent(tr('键鼠已收回，本次保持只读'))
    }
  }

  private reloadIps(): void {
    this.ips = native.addresses()
    this.confirmedLan = false
    if (this.ips.indexOf(this.ip) < 0) { this.ip = this.ips.length > 0 ? this.ips[0] : '' }
    if (!this.ip) {
      this.editingAddress = true
      if (this.unattended) { this.showSettings = true }
    }
  }

  private notify(message: string, bad: boolean = false): void {
    this.tip = message
    this.error = bad
  }

  private peerAlias(): string {
    const item = this.contacts.find((person: Contact) => person.id === this.peerId)
    return item ? item.alias : ''
  }

  private address(): string {
    return this.method === Method.Relay ? this.profile.hbbs.trim() : this.ip.trim() + ':' + this.port.trim()
  }

  private configError(code: number): string {
    return code === 1 && this.method === Method.Relay ?
      tr('请检查会合与中继地址。填写域名或 IPv4，可附端口号，请勿填写网址。') : reason(code)
  }

  private selectedMinutes(): number {
    return durationMinutes(this.durationIndex, this.customAmount, this.customUnit)
  }

  private durationLabel(): string {
    return this.durationIndex === CUSTOM_DURATION ?
      Number(this.customAmount).toString() + ' ' + tr(DURATION_UNITS[this.customUnit]) : tr(DURATION_NAMES[this.durationIndex])
  }

  private begin(): void {
    if (this.state.phase !== Phase.Idle) { return }
    const minutes = this.unattended ? this.selectedMinutes() : 0
    if (this.unattended) {
      if (minutes === 0) { this.notify(tr('请输入有效的值守时长。'), true); return }
      this.targetId = normalizeId(this.targetId)
      if (!/^[a-zA-Z0-9_-]{1,32}$/.test(this.targetId)) {
        this.notify(reason(21), true); return
      }
      if (!screenActive()) { this.notify(tr('无法确认当前亮屏状态，请点亮屏幕后重试。'), true); return }
    }
    if (this.method === Method.Lan && !this.confirmedLan) {
      this.notify(tr('请先确认双方位于可信的私有网络。'), true); return
    }
    if (this.method !== Method.Relay && (!this.ip.trim() || !/^[0-9]{4,5}$/.test(this.port))) {
      this.editingAddress = true
      if (this.unattended) { this.showSettings = true }
      this.notify(reason(1), true); return
    }
    if (this.method === Method.Relay) {
      const status = native.validateServer(this.address(), this.profile.hbbr.trim(), this.profile.key.trim())
      if (status !== 0) {
        this.editingServer = true
        if (this.unattended) { this.showSettings = true }
        this.notify(this.configError(status), true)
        return
      }
    }
    if (this.method !== Method.Lan && !this.filesDir) { this.notify(reason(4), true); return }
    this.notify('')
    this.generation++
    this.clipboardAfterScreen = false
    this.rememberSync = false
    const rc = native.begin(this.method, this.address(), this.profile.hbbr.trim(), this.profile.key.trim(), this.filesDir, this.encoder,
      this.unattended ? this.targetId : '', minutes)
    if (rc !== 0) {
      if (rc === 1 && this.method !== Method.Relay) {
        this.editingAddress = true
        if (this.unattended) { this.showSettings = true }
      }
      this.notify(this.configError(rc), true)
      return
    }
    // begin() synchronously prepares the lease. Only arm() asks the OS to capture the screen.
    if (this.unattended && !native.arm()) {
      this.stop(tr('无法开始预授权，请重新准备。'), true)
      return
    }
    if (this.unattended && this.book && this.targetId) {
      this.book.rememberContact(this.targetId).then((list: Contact[]) => {
        this.contacts = list
      }).catch(() => {})
    }
    this.lastSample = 0
    this.lastFrames = 0
    this.lastBytes = 0
    this.fps = '—'
    this.rate = '—'
    this.showDetails = false
    this.editingAddress = false
    this.showSettings = false
    this.editingServer = false
    this.onSession(true)
    this.deviceId = native.text(Field.DeviceId)
    this.publicKey = native.text(Field.PublicKey)
    this.timer = setInterval(() => { this.refresh() }, 200)
    this.refresh()
  }

  private refresh(): void {
    let next = native.status()
    if (this.loggingLease && next.unattended === 1) { this.updateLease(next) }
    if (next.phase === Phase.Ended || next.phase === Phase.Failed || next.phase === Phase.Idle) {
      const detail = next.mediaError !== 0 ? tr('  系统返回 ') + next.mediaError : ''
      const cause = next.unattended === 1 && next.error === 0 ? tr('无人值守已关闭，访问码已失效。') : reason(next.error)
      this.stop(cause + detail, next.phase === Phase.Failed)
      return
    }
    if (next.phase !== this.state.phase || next.sessions !== this.state.sessions) {
      this.scroll.scrollEdge(Edge.Top)
      const preparingLease = next.phase === Phase.Setup || next.phase === Phase.Arming || next.phase === Phase.Ready
      this.password = preparingLease ? '' : native.text(Field.Password)
      this.peer = native.text(Field.Peer)
      this.peerId = native.text(Field.PeerId)
      this.notify('')
      this.lastSample = 0
      this.fps = '—'
      this.rate = '—'
    }
    if (next.phase === Phase.Ready && this.state.phase !== Phase.Ready) {
      // The native lease starts with clipboard exchange allowed. Keep it off until the OS grants access.
      if (!native.clipboard(false)) {
        this.stop(tr('无法更改剪贴板权限。'), true)
        return
      }
      next = native.status()
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      const saved = savedTarget(ctx)
      this.rememberSync = this.method !== Method.Lan && saved === this.targetId && hasGrant(ctx, CLIP)
      // A stored preset is not transferable to another controller or to a plain connection.
      this.clipboardAfterScreen = this.rememberSync
    }
    if (next.phase === Phase.Ready && next.grant === 2 && this.state.grant !== 2) {
      this.notify(tr('系统键鼠授权已确认。开启前仍可改为只读。'))
    }
    if (next.phase === Phase.Ready && next.grant === 0 && this.state.grant !== 0) {
      this.notify(tr('未授权键鼠，可以只读方式开启。'))
    }
    const clipActive = next.phase === Phase.Sharing && next.clipboard === 1
    const syncActive = clipActive && this.syncTransportAllowed(next)
    const repeat = this.rememberSync && this.method !== Method.Lan && next.unattended === 1 &&
      next.clipboardPregranted === 1 && next.leaseSeconds !== 0
    const switched = next.sessions !== this.state.sessions
    if (repeat && (next.phase !== Phase.Sharing || switched)) { this.sync.pauseForReconnect() }
    const preparing = next.phase === Phase.Ready || (next.unattended === 1 && next.clipboardPregranted === 1 &&
      (repeat || (next.sessions === 0 && next.phase !== Phase.Sharing)))
    const startSync = this.syncMode === SyncMode.Armed && syncActive &&
      (next.sessions === 1 || (repeat && next.encrypted === 1 && next.sessions > 1))
    if (this.syncMode === SyncMode.Requesting && next.control === 1) { this.sync.stop() }
    if (!startSync && (!preparing || this.syncMode === SyncMode.Enabled) &&
      (!syncActive || switched) && (this.syncMode !== SyncMode.Off || this.syncInfo)) { this.sync.stop() }
    if (clipActive && next.text === 1) {
      const incoming = native.text(Field.ReceivedText)
      if (incoming.length > 0) {
        this.applyRemoteClip(incoming)
      }
    }
    if (next.phase === Phase.Sharing) {
      const now = Date.now()
      if (this.lastSample && now - this.lastSample >= 1000) {
        const elapsed = now - this.lastSample
        this.fps = ((next.sent - this.lastFrames) * 1000 / elapsed).toFixed(1)
        this.rate = ((next.bytes - this.lastBytes) * 8 / elapsed / 1000).toFixed(2)
        this.lastSample = 0
      }
      if (!this.lastSample) {
        this.lastSample = now
        this.lastFrames = next.sent
        this.lastBytes = next.bytes
      }
      if (this.state.grant !== 0 && next.grant === 0 && next.control === 0) {
        this.notify(next.overflow === 1 ? tr('输入队列已满，已恢复只读。') : tr('键鼠授权已结束，当前为只读。'))
      }
      if (this.state.control === 0 && next.control === 1) {
        this.notify(tr('键鼠已授权。你可以随时收回权限。'))
      }
      if (next.inputError !== 0 && this.state.inputError !== next.inputError) {
        this.notify(tr('键鼠不可用，已恢复只读。系统返回 ') + next.inputError, true)
      }
    }
    this.state = next
    // The screen dialog may briefly take the foreground. Start exactly once after it closes.
    if (next.phase === Phase.Ready && this.clipboardAfterScreen && clipboardInForeground()) {
      this.clipboardAfterScreen = false
      this.requestClipboard(false)
    }
    if (startSync) { this.sync.start() }
  }

  private stop(message: string, failed: boolean = false): void {
    this.generation++
    clearInterval(this.timer)
    this.timer = -1
    this.password = ''
    this.deviceId = ''
    this.publicKey = ''
    this.recipient = new TrustedPeer()
    this.sendingCard = false
    this.sync.stop()
    this.clipboardAfterScreen = false
    this.peer = ''
    this.peerId = ''
    this.confirmedLan = false
    this.scroll.scrollEdge(Edge.Top)
    native.stop()
    if (this.loggingLease) {
      this.logEvent(message.substring(0, 62))
      this.loggingLease = false
    }
    this.showDetails = false
    if (!this.unattended) { this.targetId = '' }
    this.durationIndex = 0
    this.customAmount = ''
    this.customUnit = 0
    this.state = native.status()
    this.onSession(false)
    this.notify(message, failed)
  }

  private replaceInvite(): void {
    if (native.rotate()) {
      this.generation++
      this.sendingCard = false
      this.password = native.text(Field.Password)
      this.notify(tr('已更换连接码，旧码已失效。'))
    } else { this.notify(tr('无法更换连接码，请检查连接状态。'), true) }
    this.refresh()
  }

  private approve(): void {
    if (this.state.phase !== Phase.Pending) { return }
    this.password = ''
    native.approve()
    this.refresh()
  }

  private activate(): void {
    if (this.state.phase !== Phase.Ready || this.state.grant === 1 || this.clipboardBusy()) { return }
    if (!screenActive()) { this.stop(tr('无法确认当前亮屏状态，请重新准备。'), true); return }
    if (!native.activate(this.state.grant === 2)) {
      this.refresh()
      this.notify(tr('授权状态有变化，请重新核对本机权限。'), true)
      return
    }
    this.loggingLease = true
    this.logEvent(tr('开启 ') + this.durationLabel() + (this.state.grant === 2 ? tr('，含键鼠') : tr('，只读')))
    this.refresh()
  }

  private clipboardBusy(): boolean {
    return this.clipboardAfterScreen || this.syncMode === SyncMode.Requesting
  }

  private setRemember(value: boolean): void {
    if (this.rememberSync === value) { return }
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    if (saveTarget(ctx, value ? this.targetId : '')) {
      this.rememberSync = value
    } else {
      if (!value) { this.rememberSync = false }
      this.notify(tr('无法保存设置，请重试。'), true)
    }
  }

  private async requestClipboard(interactive: boolean = true): Promise<void> {
    if (this.state.phase !== Phase.Ready || this.syncMode !== SyncMode.Off) { return }
    const epoch = this.generation
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    if (!interactive && !hasGrant(ctx, CLIP)) { this.rememberSync = false; return }
    await this.sync.enable(ctx, true, interactive)
    if (epoch !== this.generation || native.status().phase !== Phase.Ready) { return }
    if (this.clipboardCardSelected()) {
      if (!native.clipboard(true)) {
        this.sync.stop()
        this.notify(tr('无法更改剪贴板权限。'), true)
      }
      this.refresh()
    }
  }

  private control(): void {
    if (this.state.grant !== 0) {
      native.revoke()
      this.refresh()
      return
    }
    const rc = native.requestInput()
    this.refresh()
    if (rc !== 0) {
      this.notify(tr('无法申请输入授权，系统返回 ') + rc, true)
    } else {
      this.notify(tr('请在本机确认系统键鼠授权。'))
    }
  }

  private clipToggle(): void {
    const enabled = this.state.unattended === 1 ? this.state.clipboardPregranted : this.state.clipboard
    if (enabled !== 0) { this.setRemember(false); this.sync.stop() }
    if (!native.clipboard(enabled === 0)) { this.notify(tr('当前会话无法开启文本交换。'), true) }
    this.refresh()
  }

  private clipboardCardSelected(): boolean {
    return this.syncMode === SyncMode.Armed || this.syncMode === SyncMode.Enabled
  }

  private clipboardCardText(): string {
    if (this.clipboardBusy()) { return tr('等待系统确认') }
    if (this.clipboardCardSelected()) { return tr('已获取授权') }
    return this.syncInfo ? tr('未获授权，点击重试') : tr('点击开启同步')
  }

  private toggleClipboardCard(): void {
    if (this.state.phase !== Phase.Ready || this.clipboardBusy() || this.state.grant === 1) { return }
    if (this.clipboardCardSelected()) { this.clipToggle() }
    else { this.requestClipboard() }
  }

  private toggleSync(): void {
    if (this.syncMode !== SyncMode.Off) {
      this.setRemember(false)
      this.sync.stop()
      return
    }
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    if (native.status().control === 1) {
      this.notify(tr('请先收回远程键鼠权限，再由本机开启自动同步。无人值守可在开启前预授权。'), true)
      return
    }
    this.sync.enable(ctx, this.state.phase === Phase.Ready)
  }

  private async applyRemoteClip(value: string): Promise<void> {
    const epoch = this.generation
    try {
      await writeLocalText(value)
    } catch {
      if (epoch === this.generation) { this.notify(tr('无法自动写入本机剪贴板。'), true) }
    }
  }

  private async copy(value: string): Promise<void> {
    if (!value) { return }
    const epoch = this.generation
    try {
      await writeLocalText(value)
      if (epoch === this.generation) { this.notify(tr('已复制到本机剪贴板。')) }
    } catch {
      if (epoch === this.generation) { this.notify(tr('无法写入本机剪贴板。'), true) }
    }
  }

  private encoderLabel(): string {
    if (this.state.encoder === 1) { return tr('H.264 · 硬件编码') }
    if (this.state.encoder === 2) { return tr('H.264 · 软件编码') }
    if (this.state.encoder === 3) { return tr('VP8 · 软件编码') }
    if (this.state.codec === 264) { return 'H.264' }
    if (this.state.codec === 8) { return 'VP8' }
    return tr(ENCODERS[this.encoder])
  }

  private setMode(index: number): void {
    if (this.state.phase !== Phase.Idle) { return }
    this.recipient = new TrustedPeer()
    this.method = index
    this.confirmedLan = false
    this.editingServer = index === Method.Relay && !this.profile.hbbs
    this.notify('')
  }

  private inviteCard(): string {
    if (this.unattended || this.method !== Method.Pinned || !clipboardInForeground()) { return '' }
    const status = native.status()
    if (status.unattended !== 0 || status.phase !== Phase.Waiting) { return '' }
    return makeInvite(this.address(), this.deviceId, this.publicKey, status.remaining, Date.now(),
      (key: string) => controller.validateKey(key))
  }

  private copyInviteCard(): void {
    const card = this.inviteCard()
    if (!card) { this.notify(tr('请检查私网地址和邀请剩余时间。'), true); return }
    this.copy(card)
  }

  private async sendInviteCard(): Promise<void> {
    if (this.sendingCard) { return }
    if (!this.inviteCard()) { this.notify(tr('请检查私网地址和邀请剩余时间。'), true); return }
    const epoch = this.generation
    this.sendingCard = true
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      const sent = await sendToPeer(ctx, this.recipient, () => epoch === this.generation ? this.inviteCard() : '')
      if (epoch !== this.generation || this.state.phase !== Phase.Waiting) { return }
      if (sent) { this.notify(tr('已请求在对方设备打开邀请卡。请单独告知连接码。')) }
      else { this.notify(tr('设备或邀请已不可用，请检查权限和组网，或复制邀请卡。'), true) }
    } catch {
      if (epoch === this.generation && this.state.phase === Phase.Waiting) {
        this.notify(tr('无法跨设备打开开鸿无界，请确认对方已安装，或复制邀请卡。'), true)
      }
    } finally {
      if (epoch === this.generation) { this.sendingCard = false }
    }
  }

  private inviteInfo(): string {
    const device = tr('设备 ID：') + this.deviceId
    const address = tr('连接地址：') + this.address()
    let info = this.method === Method.Relay ? device : address
    if (this.method === Method.Pinned) {
      info += '\n' + device + tr('\n设备公钥：') + this.publicKey
    }
    return tr('开鸿无界') + ' · ' + tr(METHODS[this.method]) + '\n' + info + tr('\n一次性连接码：') + this.password
  }

  @Builder
  AddressFields() {
    Row({ space: 12 }) {
      Column() {
        DeskField({ label: tr('本机 IPv4'), value: this.ip, hint: tr('本机私网地址'), limit: 15,
          onEdit: (v: string) => { this.ip = v; this.confirmedLan = false } })
      }.layoutWeight(1)
      Column() {
        DeskField({ label: tr('端口'), value: this.port, hint: '21118', kind: InputType.Number, limit: 5,
          onEdit: (v: string) => { this.port = v; this.confirmedLan = false } })
      }.width(96)
    }.width('100%')
    Row({ space: 6 }) {
      TextAction({ label: tr('刷新网卡'), icon: $r('app.media.ic_refresh'), onPress: () => { this.reloadIps() } })
      if (this.ips.length > 1) {
        Scroll() {
          Row({ space: 6 }) {
            ForEach(this.ips, (addr: string) => {
              Button(addr, { type: ButtonType.Normal }).hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).borderRadius(8).fontSize(13).height(32).backgroundColor(this.ip === addr ? SOFT : WASH)
                .fontColor(TEAL).onClick(() => { this.ip = addr; this.confirmedLan = false })
            }, (addr: string) => addr)
          }
        }.scrollable(ScrollDirection.Horizontal).layoutWeight(1).align(Alignment.Start).scrollBar(BarState.Auto)
      }
    }.width('100%')
  }

  @Builder
  LanForm() {
    Row({ space: 10 }) {
      Column({ space: 4 }) {
        Text(tr('本机地址')).fontSize(14).fontColor(MUTED)
        Text(this.ip ? this.address() : tr('请填写本机 IP')).fontSize(18).fontWeight(FontWeight.Medium)
          .fontColor(INK).wordBreak(WordBreak.BREAK_ALL)
      }.layoutWeight(1).alignItems(HorizontalAlign.Start)
      TextAction({ label: this.editingAddress ? tr('收起') : tr('修改'), onPress: () => {
        this.editingAddress = !this.editingAddress
      } })
    }.width('100%').backgroundColor(WASH).borderRadius(10).padding({ left: 14, right: 10, top: 10, bottom: 10 })
    if (this.editingAddress) { this.AddressFields() }
    if (this.method === Method.Lan) {
      LanConfirmation({ accepted: $confirmedLan })
    } else if (!this.unattended) {
      InvitePicker({ selected: $recipient })
    } else {
      PanelNote({ text: tr('对方需使用本机地址、设备 ID 和设备公钥连接。') })
    }
  }

  @Builder
  ControllerField(dense: boolean) {
    DeskField({ label: tr('允许接入的主控 ID'), value: this.targetId, dense: dense,
      hint: this.method === Method.Lan ? tr('原版 RustDesk 主界面 ID 或开鸿无界主控 ID') :
        (this.method === Method.Pinned ? tr('开鸿无界主控端显示的数字 ID') : tr('对方 RustDesk ID 或开鸿无界主控 ID')),
      limit: 32, onEdit: (v: string) => { this.targetId = v } })
  }

  @Builder
  RecentControllers() {
    Scroll() {
      Row({ space: 6 }) {
        ForEach(this.contacts, (person: Contact) => {
          Button(person.alias + ' · ' + person.id, { type: ButtonType.Normal }).hoverEffect(HoverEffect.Highlight)
            .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } })
            .borderRadius(8).height(32).fontColor(TEAL).fontSize(13)
            .backgroundColor(this.targetId === person.id ? SOFT : WASH)
            .onClick(() => { this.targetId = person.id })
        }, (person: Contact) => person.id)
      }
    }.scrollable(ScrollDirection.Horizontal).align(Alignment.Start).width('100%').scrollBar(BarState.Auto)
  }

  @Builder
  LeaseForm() {
    if (this.layout.short && !this.layout.narrow) {
      Row({ space: 10 }) {
        Text(tr('主控 ID')).fontSize(14).fontColor(BODY)
        Column() { this.ControllerField(true) }.layoutWeight(1)
        if (this.contacts.length > 0) {
          Column() { this.RecentControllers() }.width('34%')
        }
      }.width('100%')
    } else {
      this.ControllerField(false)
      if (this.contacts.length > 0) { this.RecentControllers() }
    }
    Flex({ direction: !this.layout.narrow ? FlexDirection.Row : FlexDirection.Column,
      alignItems: !this.layout.narrow ? ItemAlign.Center : ItemAlign.Start, justifyContent: FlexAlign.SpaceBetween }) {
      Text(tr('值守时长')).fontSize(14).fontColor(BODY)
      Column({ space: 8 }) {
        ChoiceBar({ labels: DURATION_NAMES, selected: this.durationIndex,
          onSelect: (index: number) => { this.durationIndex = index } })
        if (this.durationIndex === CUSTOM_DURATION) {
          Row({ space: 10 }) {
            Column() {
              DeskField({ value: this.customAmount, hint: durationLimit(this.customUnit), kind: InputType.Number,
                dense: true, onEdit: (v: string) => { this.customAmount = v } })
            }.layoutWeight(1)
            Column() {
              ChoiceBar({ labels: DURATION_UNITS, selected: this.customUnit,
                onSelect: (index: number) => { this.customUnit = index } })
            }.width('56%')
          }.width('100%')
          if (this.customAmount && this.selectedMinutes() === 0) {
            Text(tr('请输入整数，范围为 ') + durationLimit(this.customUnit) + '。')
              .fontSize(13).fontColor(RED).width('100%')
          }
        }
      }.width(!this.layout.narrow ? '84%' : '100%').margin({ top: !this.layout.narrow ? 0 : 6 })
    }.width('100%')
    if (this.selectedMinutes() === -1) {
      PanelNote({ text: tr('永久有效的授权没有倒计时。锁屏、熄屏、退出应用或结束值守会使访问码失效。') })
    }
  }

  @Builder
  Setup() {
    Column({ space: this.layout.short ? (this.unattended ? 6 : 10) : 16 }) {
      Row({ space: 8 }) {
        if (this.unattended) {
          Text(this.showSettings ? tr('连接方式') : tr(METHODS[this.method]))
            .fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK)
          if (!this.showSettings) {
            Text(this.method !== Method.Relay && !this.ip ? tr('请设置本机 IP') : (this.address() || tr('请设置服务器')))
              .fontSize(15).fontColor(BODY).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
              .layoutWeight(1)
          } else { Blank() }
        } else {
          PanelHeading({ text: tr('共享本机') })
          Blank()
        }
        TextAction({ label: this.showSettings ? tr('收起设置') : (this.unattended ? tr('连接设置') : tr('视频设置')),
          color: this.showSettings ? TEAL : BODY, icon: $r('app.media.ic_diagnostics'),
          onPress: () => { this.showSettings = !this.showSettings } })
      }.width('100%')
      if (!this.unattended) {
        PanelNote({ text: tr('一次性连接码为 6 位数字，5 分钟内有效。对方接入时，还需要你在本机确认。') })
      }
      if (!this.unattended || this.showSettings) {
        ChoiceBar({ labels: METHODS, selected: this.method, onSelect: (index: number) => { this.setMode(index) } })
      }
      if (this.unattended && this.showSettings) {
        PanelNote({ text: this.method === Method.Lan ?
          tr('原版 Windows RustDesk 可用本机 IP、端口和 6 位访问码接入。仅限可信局域网，画面未加密。') :
          (this.method === Method.Pinned ? tr('仅支持开鸿无界加密直连，无需服务器。') :
            tr('原版 RustDesk 和开鸿无界可通过自建服务器使用设备 ID 加密连接。')) })
      }
      if (this.showSettings) {
        Text(tr('视频编码')).fontSize(14).fontColor(BODY)
        ChoiceBar({ labels: this.unattended ? STANDBY_ENCODERS : ENCODERS, selected: this.encoder,
          onSelect: (index: number) => { this.encoder = index } })
        PanelNote({ text: this.unattended ? tr('值守期间编码固定。对方不支持 H.264 时，请选择「仅 VP8」。') :
          tr('自动模式优先使用 H.264 硬件编码。对方没有画面时，可尝试软件 H.264 或 VP8。') })
      }
      if (this.unattended && !this.showSettings) {
        if (this.method === Method.Lan) {
          LanConfirmation({ accepted: $confirmedLan, dense: this.layout.short })
        }
      } else if (this.method === Method.Relay) {
        ServerSettings({ profile: $profile, profiles: $servers, expanded: $editingServer, book: this.book,
          onSelect: () => { this.notify('') } })
      } else {
        this.LanForm()
      }
      if (this.unattended) {
        this.LeaseForm()
        PanelNote({ text: tr('将共享整个主屏。在下一步选择是否同步剪贴板。') })
      }
      MainAction({ label: this.unattended ? tr('允许获取屏幕权限') : tr('生成一次性连接码'), dense: this.unattended && this.layout.short,
        ready: this.unattended ? (this.targetId.trim().length > 0 && this.selectedMinutes() !== 0 &&
          (this.method !== Method.Lan || this.confirmedLan)) :
          this.method !== Method.Lan || this.confirmedLan,
        onPress: () => { this.begin() } })
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  AccessCodeCard() {
    if (this.password.length > 0) {
      Column({ space: 8 }) {
        Text(tr('本次访问码 · 6 位数字')).fontSize(13).fontColor(CODE_CAPTION)
        Row({ space: 10 }) {
          Text(formatAccessCode(this.password)).fontFamily('monospace').fontWeight(FontWeight.Bold)
            .fontSize(!this.layout.narrow ? 28 : 22).letterSpacing(2).fontColor(CODE_TEXT).layoutWeight(1)
          Button(tr('复制访问码'), { type: ButtonType.Normal }).hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).borderRadius(8).fontSize(13).height(32).backgroundColor(CODE_ACTION).fontColor(ON_CODE)
            .onClick(() => { this.copy(this.password) })
        }.width('100%')
      }.width('100%').alignItems(HorizontalAlign.Start).padding(14).borderRadius(12).backgroundColor(CODE_BG)
    }
  }

  @Builder
  ClipboardPermissionCard() {
    Button({ type: ButtonType.Normal }) {
      Column({ space: 6 }) {
        Text(tr('剪贴板授权')).fontSize(16).fontWeight(FontWeight.Medium)
          .fontColor(this.clipboardCardSelected() ? TEAL : INK)
        Text(this.clipboardCardText()).fontSize(13).fontColor(BODY)
      }.width('100%')
    }.layoutWeight(1).height(72).borderRadius(10)
      .backgroundColor(this.clipboardCardSelected() ? SOFT : WASH)
      .border({ width: 1, color: this.clipboardCardSelected() ? TEAL : LINE })
      .hoverEffect(HoverEffect.Highlight)
      .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } })
      .accessibilityText(tr('剪贴板授权') + '，' + this.clipboardCardText() + (this.clipboardCardSelected() ? tr('，已选中') : ''))
      .enabled(!this.clipboardBusy() && this.state.grant !== 1)
      .onClick(() => { this.toggleClipboardCard() })
  }

  @Builder
  LeaseReady() {
    PanelHeading({ text: tr('确认无人值守') })
    DetailRow({ label: tr('允许的主控 ID'), value: this.targetId })
    DetailRow({ label: tr('有效时长'), value: this.durationLabel() })
    Row({ space: 12 }) {
      Column({ space: 6 }) {
        Text(tr('屏幕权限')).fontSize(16).fontWeight(FontWeight.Medium).fontColor(TEAL)
        Text(tr('已获取授权')).fontSize(13).fontColor(BODY)
      }.layoutWeight(1).height(72).justifyContent(FlexAlign.Center)
        .backgroundColor(SOFT).borderRadius(10).border({ width: 1, color: TEAL })
      this.ClipboardPermissionCard()
    }.width('100%')
    if (this.clipboardCardSelected()) {
      if (this.method !== Method.Lan) {
        Row({ space: 6 }) {
          DeskCheck({ checked: this.rememberSync, label: tr('记住此主控的剪贴板同步偏好'),
            onToggle: (value: boolean) => { this.setRemember(value) } })
          Text(tr('记住此主控的剪贴板同步偏好')).fontSize(14).fontColor(BODY).layoutWeight(1)
            .onClick(() => { this.setRemember(!this.rememberSync) })
        }.width('100%')
      }
      PanelNote({ text: this.rememberSync ? tr('仅在本机开启值守后生效。加密重连时同步新复制的文本，待机时不读取。') :
        tr('首次连接时自动同步新复制的文本，待机时不读取。点击剪贴板卡片可关闭。') })
    } else if (this.syncInfo && !this.clipboardBusy()) {
      PanelNote({ text: tr('剪贴板未授权，可点击重试或直接开启值守。') })
    } else if (!this.clipboardBusy()) {
      PanelNote({ text: tr('点击剪贴板卡片可开启同步。若权限仍有效，无需重复授权。') })
    }
    Row({ space: 8 }) {
      Text(tr('键鼠权限')).fontSize(14).fontColor(BODY)
      Blank()
      DeskButton({ label: this.state.grant === 0 ? tr('申请远程控制') :
        (this.state.grant === 1 ? tr('取消输入申请') : tr('收回键鼠权限')),
        variant: ButtonVariant.Secondary, buttonSize: ButtonSize.S, ready: !this.clipboardBusy(),
        onPress: () => { this.control() } })
    }.width('100%')
    PanelNote({ text: this.state.grant === 2 ? tr('主控可以操作键盘和鼠标，包含其他可见应用。收回后本次不能重新授予。') :
      tr('保持只读时，对方只能查看主屏，无法操作键盘和鼠标。') })
    DeskButton({ label: this.state.grant === 2 ? tr('开启无人值守 · 远程控制') : tr('开启无人值守 · 只读'),
      variant: ButtonVariant.Primary, buttonSize: ButtonSize.L, span: '100%',
      ready: this.state.grant !== 1 && !this.clipboardBusy(), onPress: () => { this.activate() } })
  }

  @Builder
  LeaseActive() {
    PanelHeading({ text: stageTitle(this.state) })
    if (this.state.phase === Phase.Sharing) {
      this.Peer()
      PanelNote({ text: tr('当前正在共享整个主屏。主控断开后将恢复待机。若要终止后续访问，请点击顶部「结束值守」。') })
    } else if (this.state.phase === Phase.Waiting) {
      PanelNote({ text: this.method === Method.Lan ?
        tr('已准备好接收局域网连接（未加密）。系统采屏持续运行，未连接时不传送画面。') :
        tr('已准备好接收加密连接。系统采屏持续运行，未连接时不传送画面。') })
    } else if (this.state.phase === Phase.Authenticating) {
      PanelNote({ text: this.method === Method.Lan ?
        tr('正在验证主控 ID 和访问码，尚未发送画面。') :
        tr('正在验证加密通道、主控 ID 和访问码，尚未发送画面。') })
    } else if (this.state.phase === Phase.Capturing) {
      PanelNote({ text: tr('已通过验证，正在准备最新的主屏画面。') })
    } else if (this.state.phase === Phase.Reconnecting) {
      PanelNote({ text: this.state.retrySeconds.toString() + tr(' 秒后重新等待主控。当前不发送画面。') })
    } else {
      PanelNote({ text: tr('正在准备接收连接，请确认状态变为「无人值守中」后再离开。') })
    }
    if (this.method !== Method.Lan) { DetailRow({ label: tr('本机设备 ID'), value: this.deviceId }) }
    if (this.method !== Method.Relay) { DetailRow({ label: tr('本机地址'), value: this.address() }) }
    if (this.method === Method.Pinned) {
      Text(this.publicKey).fontSize(14).wordBreak(WordBreak.BREAK_ALL).fontColor(BODY)
      DeskButton({ label: tr('复制本机公钥'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M,
        onPress: () => { this.copy(this.publicKey) } })
    }
    DetailRow({ label: tr('允许的主控 ID'), value: this.targetId })
    this.AccessCodeCard()
    DetailRow({ label: this.state.leaseSeconds === -1 ? tr('授权期限') : tr('授权剩余'),
      value: timeLeft(this.state.leaseSeconds) })
    DetailRow({ label: tr('键鼠权限'), value: this.state.pregranted === 1 ?
      (this.state.control === 1 ? tr('正在生效') : tr('已预授权')) : tr('只读') })
    if (this.state.pregranted === 1) {
      DeskButton({ label: tr('收回键鼠权限'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M, span: '100%',
        onPress: () => { native.revoke(); this.refresh() } })
    }
    if (this.state.lastIssue !== 0 && this.state.phase !== Phase.Sharing) {
      Text(lastIssue(this.state.lastIssue)).fontColor(WARNING).fontSize(14).lineHeight(21)
        .padding(12).width('100%').borderRadius(10).backgroundColor(WARNING_SOFT)
    }
    if (this.state.inputLimit !== 0) {
      PanelNote({ text: this.state.inputLimit === 1 ? tr('服务器要求只读。') : tr('主控已选择只读。') })
    }
    if (this.state.phase === Phase.Sharing) {
      this.ClipboardAccess()
    } else if (this.state.clipboardPregranted === 1) {
      if (this.syncMode === SyncMode.Armed) {
        DeskButton({ label: tr('停止自动同步'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M,
          onPress: () => { this.setRemember(false); this.sync.stop() } })
      }
      DeskButton({ label: tr('收回剪贴板权限'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M,
        onPress: () => { this.clipToggle() } })
    }
    PanelNote({ text: tr('锁屏、熄屏、关闭窗口或到期都会结束本次授权。') })
  }

  @Builder
  LeasePanel() {
    Column({ space: 14 }) {
      if (this.state.phase === Phase.Setup || this.state.phase === Phase.Arming) {
        PanelHeading({ text: tr('等待系统采屏授权') })
        PanelNote({ text: tr('请在系统弹窗确认共享主屏。编码器首帧不会被发送。取消将使访问码失效。') })
        LoadingProgress().width(32).height(32).color(TEAL)
      } else if (this.state.phase === Phase.Ready) {
        this.LeaseReady()
      } else {
        this.LeaseActive()
      }
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  ShareInviteCard() {
    Column({ space: 8 }) {
      if (this.recipient.networkId) {
        Row({ space: 8 }) {
          Text(this.recipient.label).layoutWeight(1).fontSize(15).fontColor(INK)
            .wordBreak(WordBreak.BREAK_ALL)
          DeskButton({ label: this.sendingCard ? tr('发送中…') : tr('发送邀请卡'), variant: ButtonVariant.Primary,
            ready: !this.sendingCard && this.state.remaining >= 2, onPress: () => { this.sendInviteCard() } })
        }.width('100%')
      }
      PanelNote({ text: tr('邀请卡不含连接码。请另行告知对方，并核对设备公钥。') })
      Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.SpaceBetween }) {
        DeskButton({ label: tr('复制邀请卡'), variant: this.recipient.networkId ? ButtonVariant.Secondary : ButtonVariant.Primary,
          ready: this.state.remaining >= 2, onPress: () => { this.copyInviteCard() } })
        TextAction({ label: tr('复制连接信息和连接码'), color: BODY, onPress: () => { this.copy(this.inviteInfo()) } })
      }.width('100%')
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Invitation() {
    Column({ space: 14 }) {
      if (this.state.phase === Phase.Registering) {
        PanelHeading({ text: this.method === Method.Relay ? tr('正在注册设备') : tr('准备接收连接') })
        PanelNote({ text: tr('成功后会显示连接信息。此时尚未采集屏幕。') })
        LoadingProgress().width(32).height(32).color(TEAL)
      } else if (this.state.phase === Phase.Waiting || this.state.phase === Phase.Authenticating) {
        PanelHeading({ text: this.state.phase === Phase.Waiting ? tr('邀请对方连接') : tr('对方正在验证连接码') })
        Column({ space: 8 }) {
          Text(this.method === Method.Relay ? tr('本机设备 ID') : tr('本机连接地址')).fontSize(14).fontColor(BODY)
          Row({ space: 6 }) {
            Text(this.method === Method.Relay ? this.deviceId : this.address())
              .fontSize(!this.layout.narrow ? 24 : 19).fontWeight(FontWeight.Medium).fontColor(INK)
              .layoutWeight(1).wordBreak(WordBreak.BREAK_ALL)
            TextAction({ label: tr('复制'), onPress: () => {
              this.copy(this.method === Method.Relay ? this.deviceId : this.address())
            } })
          }.width('100%')
          if (this.method === Method.Pinned) {
            DetailRow({ label: tr('设备 ID'), value: this.deviceId })
            InviteKey({ publicKey: this.publicKey })
            TextAction({ label: tr('复制本机公钥'), onPress: () => { this.copy(this.publicKey) } })
          }
          Divider().color(LINE).margin({ top: 6, bottom: 6 })
          Row({ space: 8 }) {
            Text(tr('一次性连接码')).fontSize(14).fontColor(BODY)
            Blank()
            if (this.state.phase === Phase.Waiting) {
              TextAction({ label: tr('更换'), icon: $r('app.media.ic_refresh'), onPress: () => { this.replaceInvite() } })
            }
          }.width('100%')
          Text(formatAccessCode(this.password)).fontSize(!this.layout.narrow ? 34 : 25).fontWeight(FontWeight.Bold)
            .fontColor(TEAL).fontFamily('monospace').letterSpacing(2).wordBreak(WordBreak.BREAK_ALL)
        }.width('100%').alignItems(HorizontalAlign.Start).padding(20).borderRadius(14).backgroundColor(BANNER_START)
        PanelNote({ text: tr('仅发给你信任的人。等待连接时，请保持本窗口在前台。') })
        if (this.state.phase === Phase.Waiting && this.method === Method.Pinned) {
          this.ShareInviteCard()
        } else if (this.state.phase === Phase.Waiting) {
          MainAction({ label: tr('复制连接信息和连接码'), ready: this.password.length > 0,
            onPress: () => { this.copy(this.inviteInfo()) } })
        }
      } else if (this.state.phase === Phase.Pending) {
        PanelHeading({ text: tr('有人请求查看你的屏幕') })
        this.Peer()
        PanelNote({ text: tr('连接码已核对。请通过通话等方式核实对方身份。确认后将共享整个主屏，切换到其他应用时仍会继续。') })
        Text(tr('本次先允许观看，键鼠权限默认关闭。')).fontSize(15).fontColor(TEAL).fontWeight(FontWeight.Medium)
        Row({ space: 10 }) {
          DeskButton({ label: tr('拒绝'), variant: ButtonVariant.Danger, buttonSize: ButtonSize.L,
            onPress: () => { this.stop(tr('已拒绝连接，连接码已失效。')) } }).layoutWeight(1)
          DeskButton({ label: tr('同意并申请采屏'), variant: ButtonVariant.Primary, buttonSize: ButtonSize.L,
            onPress: () => { this.approve() } }).layoutWeight(2)
        }.width('100%')
      } else if (this.state.phase === Phase.Capturing) {
        PanelHeading({ text: tr('等待系统确认和首帧') })
        PanelNote({ text: tr('请在系统弹窗中确认共享范围。拒绝或取消将结束本次连接。') })
        LoadingProgress().width(32).height(32).color(TEAL)
      } else if (this.state.phase === Phase.Sharing) {
        PanelHeading({ text: this.state.control === 1 ? tr('对方可以操作你的电脑') : tr('对方正在观看主屏') })
        this.Peer()
        PanelNote({ text: tr('共享范围包含所有可见应用。切换应用后继续共享，随时可以返回此窗口停止。') })
        Divider().color(LINE)
        DetailRow({ label: tr('键盘和鼠标'), value: this.state.control === 1 ? tr('已允许') : (this.state.grant === 1 ? tr('等待授权') : tr('只读')) })
        if (this.state.inputLimit !== 0) {
          PanelNote({ text: this.state.inputLimit === 1 ? tr('服务器限制了键鼠操作，本次仅可观看。') : tr('对方已选择只读模式。') })
        } else {
          DeskButton({ label: this.state.grant === 0 ? tr('申请允许对方操作键鼠') : (this.state.grant === 1 ? tr('取消输入申请') : tr('收回键鼠权限')), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.L, span: '100%', ready: this.state.sent > 0,
            onPress: () => { this.control() } })
        }
        this.ClipboardAccess()
      }
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Peer() {
    Column({ space: 6 }) {
      if (this.peerAlias().length > 0) {
        Text(tr('本机备注  ') + this.peerAlias()).fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK)
      }
      Text(this.peer).fontSize(16).fontColor(BODY).wordBreak(WordBreak.BREAK_ALL)
      Text(tr('设备名称和 ID 由对方提供，可能与实际身份不同。')).fontSize(13).fontColor(MUTED).lineHeight(19)
    }.width('100%').alignItems(HorizontalAlign.Start).padding(14).borderRadius(12).backgroundColor(WASH)
  }

  @Builder
  ClipboardAccess() {
    if (this.state.clipLimit !== 0) {
      PanelNote({ text: this.state.clipLimit === 1 ? tr('服务器限制了剪贴板交换。') : tr('等待主控开启剪贴板交换。') })
      if (this.state.clipboardPregranted === 1) {
        DeskButton({ label: tr('收回剪贴板权限'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M,
          onPress: () => { this.clipToggle() } })
      }
    } else {
      this.Clipboard()
    }
  }

  @Builder
  Clipboard() {
    Row({ space: 8 }) {
      Text(this.state.encrypted === 1 ? tr('文本剪贴板') : tr('文本剪贴板 · 未加密'))
        .fontSize(15).fontColor(INK).layoutWeight(1)
      DeskButton({ label: this.state.clipboard === 1 ? tr('关闭交换') : tr('开启交换'), variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M, ready: this.state.sent > 0,
        onPress: () => { this.clipToggle() } })
    }.width('100%')
    if (this.state.clipboard === 1) {
      ClipSyncControls({ repeat: this.rememberSync, mode: this.syncMode, info: this.syncInfo, encrypted: this.state.encrypted === 1, host: true,
        onToggle: () => { this.toggleSync() } })
      PanelNote({ text: tr('收到对方文本将覆盖本机剪贴板，每条最多 8 KiB。点「粘贴」手动发送。') })
      Row({ space: 8 }) {
        PasteTextButton({
          onPaste: (text: string) => {
            if (native.sendText(text)) { this.notify(tr('已同步本机剪贴板到对方。')) }
            else { this.notify(tr('请缩短文本或稍后重试。'), true) }
          },
          onError: (message: string) => { this.notify(message, true) }
        })
      }.width('100%')
      if (this.state.text < 0) { PanelNote({ text: tr('已跳过过长或格式不受支持的内容。') }) }
    }
  }

  @Builder
  Diagnostics() {
    Column({ space: 14 }) {
      DetailRow({ label: tr('连接方式'), value: tr(METHODS[this.method]) })
      DetailRow({ label: tr('传输状态'), value: this.state.encrypted === 1 ? tr('端到端加密 · KX v1') :
        (this.method === Method.Lan ? tr('未加密') : (this.state.unattended === 1 ? tr('仅允许加密接入') : tr('等待加密握手'))) })
      if (this.state.width > 0 && this.state.height > 0) {
        DetailRow({ label: tr('主屏尺寸'), value: this.state.width + ' × ' + this.state.height })
      }
      DetailRow({ label: tr('视频编码'), value: this.encoderLabel() })
      if (this.state.unattended === 1) {
        DetailRow({ label: tr('已接入次数'), value: this.state.sessions.toString() })
        DetailRow({ label: tr('验证失败次数'), value: this.state.denied.toString() + ' / 5' })
      }
      if (this.state.phase === Phase.Sharing) {
        Divider().color(LINE)
        DetailRow({ label: tr('发送帧率'), value: this.fps + tr(' 帧/秒') })
        DetailRow({ label: tr('视频码率'), value: this.rate + ' Mbps' })
        DetailRow({ label: tr('已发视频帧'), value: this.state.sent.toString() })
        DetailRow({ label: tr('丢弃帧数'), value: this.state.dropped.toString() })
        DetailRow({ label: tr('视频数据量'), value: (this.state.bytes / 1048576).toFixed(2) + ' MiB' })
        PanelNote({ text: tr('以上是本机发送统计，实际显示效果以对方画面为准。') })
      } else if (this.state.unattended === 1) {
        Divider().color(LINE)
        PanelNote({ text: this.state.leaseSeconds !== 0 ? tr('每次接入均重新验证。重连不延长授权，累计验证失败 5 次将关闭。') :
          tr('开启前不联网。系统采屏授权和键鼠授权都由你在本机确认。') })
      } else {
        Divider().color(LINE)
        PanelNote({ text: tr('同意前不会采集你的屏幕。拒绝、关闭窗口或超时都会结束本次邀请。') })
      }
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  SessionStatus() {
    Row({ space: 9 }) {
      if (!this.layout.compact) {
        Circle().width(8).height(8).fill(TEAL)
      }
      Text(this.state.unattended === 1 ? stageTitle(this.state) : tr(PHASES[this.state.phase]))
        .fontSize(!this.layout.compact ? 16 : 14).fontWeight(FontWeight.Medium).fontColor(TEAL)
        .maxLines(1).minFontSize(12).maxFontSize(!this.layout.compact ? 16 : 14)
    }
  }

  @Builder
  SessionTime() {
    Row({ space: 6 }) {
      if (!this.layout.compact) {
        Image($r('app.media.ic_history')).width(17).height(17).colorFilter(iconTint(this.getUIContext(), MUTED))
        Text(this.state.leaseSeconds === -1 ? tr('授权期限') : tr('剩余时间')).fontSize(14).fontColor(MUTED)
      }
      Text(timeLeft(this.state.leaseSeconds !== 0 ? this.state.leaseSeconds : this.state.remaining))
        .fontSize(!this.layout.compact ? 15 : 13).fontColor(BODY).maxLines(1)
    }
  }

  @Builder
  SecurityBadge() {
    Row({ space: 5 }) {
      if (!this.layout.compact) {
        Image(this.method === Method.Lan ? $r('app.media.ic_warning') : $r('app.media.ic_shield_lock'))
          .width(16).height(16).colorFilter(iconTint(this.getUIContext(), this.method === Method.Lan ? WARNING : TEAL))
      }
      Text(this.method === Method.Lan ? tr('未加密') : tr('已加密'))
        .fontSize(13).fontWeight(FontWeight.Medium).fontColor(this.method === Method.Lan ? WARNING : TEAL)
    }.padding({ left: !this.layout.compact ? 12 : 8, right: !this.layout.compact ? 12 : 8, top: 6, bottom: 6 })
      .backgroundColor(this.method === Method.Lan ? WARNING_SOFT : SOFT).borderRadius(8)
  }

  @Builder
  Header() {
    Row({ space: !this.layout.compact ? 20 : 10 }) {
      if (!this.layout.compact) {
        Row({ space: 10 }) {
          Image($r('app.media.app_icon')).width(38).height(38)
          Column({ space: 2 }) {
            Text(tr('开鸿无界')).fontSize(22).fontWeight(FontWeight.Bold).fontColor(INK)
            Text(this.state.unattended === 1 ? tr('无人值守') : tr('共享本机')).fontSize(12).fontColor(MUTED)
          }.alignItems(HorizontalAlign.Start)
        }
        Row({ space: 20 }) {
          this.SessionStatus()
          Divider().vertical(true).height(18).color(LINE)
          this.SessionTime()
        }.layoutWeight(1).justifyContent(FlexAlign.Center)
      } else {
        Column({ space: 3 }) {
          this.SessionStatus()
          this.SessionTime()
        }.layoutWeight(1).alignItems(HorizontalAlign.Start)
      }
      if (this.method === Method.Lan || this.state.encrypted === 1) {
        this.SecurityBadge()
      }
      if (this.state.unattended === 1 && this.state.leaseSeconds !== 0) {
        ConfirmButton({ label: tr('结束值守'), onConfirm: () => { this.stop(tr('已在本机结束无人值守，访问码已失效。')) } })
      } else if (this.state.unattended === 0 && this.state.phase >= Phase.Capturing) {
        ConfirmButton({ label: tr('停止共享'), onConfirm: () => { this.stop(tr('本次连接已停止，连接码已失效。')) } })
      } else {
        DeskButton({ label: this.state.unattended === 1 ? tr('取消准备') : tr('结束邀请'),
          variant: ButtonVariant.Danger, buttonSize: ButtonSize.S,
          onPress: () => { this.stop(this.state.unattended === 1 ? tr('已取消准备，访问码已失效。') : tr('已结束邀请，连接码已失效。')) } })
      }
    }.width('100%').padding({ left: !this.layout.compact ? 24 : 14, right: !this.layout.compact ? 24 : 14,
      top: this.layout.short ? 8 : 14, bottom: this.layout.short ? 8 : 14 })
      .backgroundColor(PAPER).border({ width: { bottom: 1 }, color: LINE })
  }

  build() {
    Column() {
      if (this.state.phase !== Phase.Idle) { this.Header() }
      if (this.unattended && (this.state.phase === Phase.Idle || this.state.phase === Phase.Setup ||
        this.state.phase === Phase.Arming || this.state.phase === Phase.Ready)) {
        Row({ space: 8 }) {
          Column() {
            StepFlow({ labels: [tr('配置'), tr('屏幕权限'), tr('权限与开启')],
              current: this.state.phase === Phase.Idle ? 0 : (this.state.phase === Phase.Ready ? 2 : 1) })
          }.layoutWeight(1)
          Button({ type: ButtonType.Normal }) {
            Image($r('app.media.ic_info')).width(18).height(18).colorFilter(iconTint(this.getUIContext(), BODY))
          }.width(32).height(32).backgroundColor(Color.Transparent).accessibilityText(tr('值守说明'))
            .onClick(() => { this.showLeaseHelp = !this.showLeaseHelp })
            .bindPopup(this.showLeaseHelp, {
              message: tr('授权后，指定主控可在时限内多次接入。锁屏、熄屏或退出应用会结束值守。'),
              placement: Placement.Bottom, onStateChange: (event) => { this.showLeaseHelp = event.isVisible }
            })
        }.width('100%').constraintSize({ maxWidth: 700 }).padding({ left: 20, right: 20, top: 10 })
      }
      if (this.historyError) { PanelNote({ text: tr('最近的无人值守记录未能完整保存。') }) }
      if (this.tip.length > 0) {
        Column() {
          Notice({ text: this.tip, error: this.error })
        }.width('100%').constraintSize({ maxWidth: 700 }).padding({ left: 18, right: 18, top: 12 })
      }
      Scroll(this.scroll) {
        Column({ space: 18 }) {
          if (this.state.phase === Phase.Idle) {
            this.Setup()
          } else {
            if (this.state.unattended === 1) { this.LeasePanel() }
            else { this.Invitation() }
            Divider().color(LINE)
            TextAction({ label: this.showDetails ? tr('收起详情') : tr('连接详情'), color: BODY,
              icon: $r('app.media.ic_diagnostics'), onPress: () => { this.showDetails = !this.showDetails } })
            if (this.showDetails) { this.Diagnostics() }
          }
        }.width('100%').constraintSize({ maxWidth: 700 }).alignItems(HorizontalAlign.Start)
          .padding({ left: 20, right: 20, top: this.layout.short ? 8 : 22, bottom: 24 })
      }.width('100%').layoutWeight(1).align(Alignment.Top).scrollBar(BarState.Auto)
    }.width('100%').height('100%').backgroundColor(PAPER)
  }
}
