// SPDX-License-Identifier: AGPL-3.0-only
import { common } from '@kit.AbilityKit'
import { pasteboard } from '@kit.BasicServicesKit'
import { host as native, HostStatus } from 'libentry.so'
import { AddressBook, Contact, LinkMode as Method, METHODS, OpenRequest, ServerProfile } from '../shared/DeskStore'
import { ENCODERS, Field, Phase, PHASES, reason, timeLeft } from './HostModel'
import { DURATIONS, DURATION_NAMES, STANDBY_ENCODERS, formatAccessCode, screenActive,
  historyLine, lastIssue, stageTitle } from './Unattended'
import { TEAL, SOFT, WARNING, WARNING_SOFT, INK, BODY, MUTED, PAPER, WASH, LINE, CODE_BG, CODE_TEXT, CODE_CAPTION, CODE_ACTION, ON_PRIMARY, ON_CODE, BANNER_START } from '../shared/Colors'
import { LayoutState } from '../shared/LayoutState'
import { StepFlow, ConfirmButton, ChoiceBar, DeskField, DetailRow, LanConfirmation, MainAction, Notice, PanelHeading, PanelNote, PasteTextButton, TextAction, DeskButton, ButtonVariant, ButtonSize, DeskCheck } from '../shared/UiParts'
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
  @State private peer: string = ''
  @State private peerId: string = ''
  @State private tip: string = ''
  @State private error: boolean = false
  @State private fps: string = '—'
  @State private rate: string = '—'
  @State private compose: string = ''
  unattended: boolean = false
  @State private targetId: string = ''
  @State private durationIndex: number = 0
  @State private acknowledged: boolean = false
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
  private scroll: Scroller = new Scroller()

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
      if (this.request.server || (this.unattended && this.servers.length > 0)) {
        this.setMode(Method.Relay)
      } else if (this.unattended) {
        this.setMode(Method.Pinned)
      }
      if (this.unattended && this.request.contact) {
        this.targetId = this.request.contact.id
      }
    } catch { this.notify('本地地址簿暂时不可用，仍可手动填写。', true) }
  }

  aboutToDisappear(): void {
    this.generation++
    clearInterval(this.timer)
    this.password = ''
    native.stop()
    if (this.loggingLease) { this.logEvent('关闭窗口，已停止'); this.loggingLease = false }
  }

  private logEvent(event: string): void {
    this.events = [historyLine(this.targetId, event), ...this.events].slice(0, 16)
    if (!this.book) { this.historyError = true; return }
    this.book.saveHistory(this.events).catch(() => { this.historyError = true })
  }

  private updateLease(next: HostStatus): void {
    if (next.denied > this.state.denied) { this.logEvent('验证失败，累计 ' + next.denied + ' 次') }
    if (next.sessions > this.state.sessions) {
      this.logEvent((next.encrypted === 1 ? '加密接入，第 ' : '局域网接入，第 ') + next.sessions + ' 次')
    }
    if (next.phase === Phase.Reconnecting && this.state.phase === Phase.Sharing) {
      this.logEvent('主控离线，等待重连')
    }
    if (next.control === 1 && this.state.control === 0) { this.logEvent('键鼠控制已生效') }
    if (this.state.pregranted === 1 && next.pregranted === 0 &&
      next.phase !== Phase.Ended && next.phase !== Phase.Failed) {
      this.logEvent('键鼠已收回，本次保持只读')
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
      '请检查会合与中继地址。填写域名或 IPv4，可附端口号，请勿填写网址。' : reason(code)
  }

  private begin(): void {
    if (this.state.phase !== Phase.Idle) { return }
    if (this.unattended) {
      this.targetId = this.targetId.trim().replace(/ /g, '')
      if (!/^[a-zA-Z0-9_-]{1,32}$/.test(this.targetId)) {
        this.notify(reason(21), true); return
      }
      if (!screenActive()) { this.notify('无法确认当前亮屏状态，请点亮屏幕后重试。', true); return }
    }
    if (this.method === Method.Lan && !this.confirmedLan) {
      this.notify('请先确认双方位于可信的私有网络。', true); return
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
    this.acknowledged = false
    const rc = native.begin(this.method, this.address(), this.profile.hbbr.trim(), this.profile.key.trim(), this.filesDir, this.encoder,
      this.unattended ? this.targetId : '', this.unattended ? DURATIONS[this.durationIndex] : 0)
    if (rc !== 0) {
      if (rc === 1 && this.method !== Method.Relay) {
        this.editingAddress = true
        if (this.unattended) { this.showSettings = true }
      }
      this.notify(this.configError(rc), true)
      return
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
    const next = native.status()
    if (this.loggingLease && next.unattended === 1) { this.updateLease(next) }
    if (next.phase === Phase.Ended || next.phase === Phase.Failed || next.phase === Phase.Idle) {
      const detail = next.mediaError !== 0 ? '  系统返回 ' + next.mediaError : ''
      const cause = next.unattended === 1 && next.error === 0 ? '无人值守已关闭，访问码已失效。' : reason(next.error)
      this.stop(cause + detail, next.phase === Phase.Failed)
      return
    }
    if (next.phase !== this.state.phase || next.sessions !== this.state.sessions) {
      this.scroll.scrollEdge(Edge.Top)
      this.password = native.text(Field.Password)
      this.peer = native.text(Field.Peer)
      this.peerId = native.text(Field.PeerId)
      this.notify('')
      this.lastSample = 0
      this.fps = '—'
      this.rate = '—'
    }
    if (next.phase === Phase.Ready && next.grant !== this.state.grant) {
      if (next.grant === 2) { this.notify('系统键鼠授权已确认。开启前仍可改为只读。') }
      if (next.grant === 0) { this.notify('未授权键鼠，可以只读方式开启。') }
    }
    if (next.clipboard === 0 || next.sessions !== this.state.sessions) { this.compose = '' }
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
        this.notify(next.overflow === 1 ? '输入队列已满，已恢复只读。' : '键鼠授权已结束，当前为只读。')
      }
      if (this.state.control === 0 && next.control === 1) {
        this.notify('键鼠已授权。你可以随时收回权限。')
      }
      if (next.inputError !== 0 && this.state.inputError !== next.inputError) {
        this.notify('键鼠不可用，已恢复只读。系统返回 ' + next.inputError, true)
      }
    }
    this.state = next
  }

  private stop(message: string, failed: boolean = false): void {
    this.generation++
    clearInterval(this.timer)
    this.timer = -1
    this.password = ''
    this.deviceId = ''
    this.publicKey = ''
    this.peer = ''
    this.peerId = ''
    this.compose = ''
    this.confirmedLan = false
    this.scroll.scrollEdge(Edge.Top)
    native.stop()
    if (this.loggingLease) {
      this.logEvent(message.substring(0, 62))
      this.loggingLease = false
    }
    this.acknowledged = false
    this.showDetails = false
    this.targetId = ''
    this.durationIndex = 0
    this.state = native.status()
    this.onSession(false)
    this.notify(message, failed)
  }

  private replaceInvite(): void {
    if (native.rotate()) {
      this.password = native.text(Field.Password)
      this.notify('已更换连接码，旧码已失效。')
    } else { this.notify('无法更换连接码，请检查连接状态。', true) }
    this.refresh()
  }

  private approve(): void {
    if (this.state.phase !== Phase.Pending) { return }
    this.password = ''
    native.approve()
    this.refresh()
  }

  private arm(): void {
    if (!this.acknowledged || this.state.phase !== Phase.Setup) { return }
    this.acknowledged = false
    this.password = ''
    if (!screenActive()) { this.stop('无法确认当前亮屏状态，请重新准备。', true); return }
    if (!native.arm()) { this.stop('无法开始预授权，请重新准备。', true); return }
    this.refresh()
  }

  private activate(): void {
    if (this.state.phase !== Phase.Ready || this.state.grant === 1) { return }
    if (!screenActive()) { this.stop('无法确认当前亮屏状态，请重新准备。', true); return }
    if (!native.activate(this.state.grant === 2)) {
      this.refresh()
      this.notify('授权状态有变化，请重新核对本机权限。', true)
      return
    }
    this.loggingLease = true
    this.logEvent('开启 ' + DURATION_NAMES[this.durationIndex] + (this.state.grant === 2 ? '，含键鼠' : '，只读'))
    this.refresh()
  }

  private control(): void {
    if (this.state.grant !== 0) {
      native.revoke()
      this.refresh()
      return
    }
    const rc = native.requestInput()
    this.refresh()
    if (rc !== 0) { this.notify('无法申请输入授权，系统返回 ' + rc, true) }
    else { this.notify('请在本机确认系统键鼠授权。') }
  }

  private clipToggle(): void {
    this.compose = ''
    const enabled = this.state.unattended === 1 ? this.state.clipboardPregranted : this.state.clipboard
    if (!native.clipboard(enabled === 0)) { this.notify('当前会话无法开启文本交换。', true) }
    this.refresh()
  }

  private async copy(value: string): Promise<void> {
    if (!value) { return }
    const epoch = this.generation
    try {
      const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, value)
      await pasteboard.getSystemPasteboard().setData(data)
      if (epoch === this.generation) { this.notify('已复制到本机剪贴板。') }
    } catch {
      if (epoch === this.generation) { this.notify('无法写入本机剪贴板。', true) }
    }
  }

  private encoderLabel(): string {
    if (this.state.encoder === 1) { return 'H.264 · 硬件编码' }
    if (this.state.encoder === 2) { return 'H.264 · 软件编码' }
    if (this.state.encoder === 3) { return 'VP8 · 软件编码' }
    if (this.state.codec === 264) { return 'H.264' }
    if (this.state.codec === 8) { return 'VP8' }
    return ENCODERS[this.encoder]
  }

  private setMode(index: number): void {
    if (this.state.phase !== Phase.Idle) { return }
    this.method = index
    this.confirmedLan = false
    this.editingServer = index === Method.Relay && !this.profile.hbbs
    this.notify('')
  }

  private inviteInfo(): string {
    const device = '设备 ID：' + this.deviceId
    const address = '连接地址：' + this.address()
    let info = this.method === Method.Relay ? device : address
    if (this.method === Method.Pinned) {
      info += '\n' + device + '\n设备公钥：' + this.publicKey
    }
    return 'HMDesk · ' + METHODS[this.method] + '\n' + info + '\n一次性连接码：' + this.password
  }

  @Builder
  AddressFields() {
    Row({ space: 12 }) {
      Column() {
        DeskField({ label: '本机 IPv4', value: this.ip, hint: '本机私网地址', limit: 15,
          onEdit: (v: string) => { this.ip = v; this.confirmedLan = false } })
      }.layoutWeight(1)
      Column() {
        DeskField({ label: '端口', value: this.port, hint: '21118', kind: InputType.Number, limit: 5,
          onEdit: (v: string) => { this.port = v; this.confirmedLan = false } })
      }.width(96)
    }.width('100%')
    Row({ space: 6 }) {
      TextAction({ label: '刷新网卡', icon: $r('app.media.ic_refresh'), onPress: () => { this.reloadIps() } })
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
        Text('本机地址').fontSize(14).fontColor(MUTED)
        Text(this.ip ? this.address() : '请填写本机 IP').fontSize(18).fontWeight(FontWeight.Medium)
          .fontColor(INK).wordBreak(WordBreak.BREAK_ALL)
      }.layoutWeight(1).alignItems(HorizontalAlign.Start)
      TextAction({ label: this.editingAddress ? '收起' : '修改', onPress: () => {
        this.editingAddress = !this.editingAddress
      } })
    }.width('100%').backgroundColor(WASH).borderRadius(10).padding({ left: 14, right: 10, top: 10, bottom: 10 })
    if (this.editingAddress) { this.AddressFields() }
    if (this.method === Method.Lan) {
      LanConfirmation({ accepted: $confirmedLan })
    } else {
      PanelNote({ text: '对方需使用本机地址、设备 ID 和设备公钥连接。' })
    }
  }

  @Builder
  LeaseForm() {
    DeskField({ label: '允许接入的主控 ID', value: this.targetId,
      hint: this.method === Method.Lan ? '原版 RustDesk 主界面 ID 或 HMDesk 主控 ID' :
        (this.method === Method.Pinned ? 'HMDesk 主控端显示的 ctrl-… ID' : '对方 RustDesk ID 或 HMDesk 主控 ID'),
      limit: 32, onEdit: (v: string) => { this.targetId = v } })
    if (this.contacts.length > 0) {
      Scroll() {
        Row({ space: 6 }) {
          ForEach(this.contacts, (person: Contact) => {
            Button(person.alias + ' · ' + person.id, { type: ButtonType.Normal }).hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).borderRadius(8).height(32).fontColor(TEAL).fontSize(13)
              .backgroundColor(this.targetId === person.id ? SOFT : WASH)
              .onClick(() => { this.targetId = person.id })
          }, (person: Contact) => person.id)
        }
      }.scrollable(ScrollDirection.Horizontal).align(Alignment.Start).width('100%').scrollBar(BarState.Auto)
    }
    Flex({ direction: !this.layout.narrow ? FlexDirection.Row : FlexDirection.Column,
      alignItems: !this.layout.narrow ? ItemAlign.Center : ItemAlign.Start, justifyContent: FlexAlign.SpaceBetween }) {
      Text('值守时长').fontSize(14).fontColor(BODY)
      Column({ space: 4 }) {
        ChoiceBar({ labels: DURATION_NAMES.slice(0, 3), selected: this.durationIndex,
          onSelect: (index: number) => { this.durationIndex = index } })
        ChoiceBar({ labels: DURATION_NAMES.slice(3), selected: this.durationIndex - 3,
          onSelect: (index: number) => { this.durationIndex = index + 3 } })
      }.width(!this.layout.narrow ? '84%' : '100%').margin({ top: !this.layout.narrow ? 0 : 6 })
    }.width('100%')
    PanelNote({ text: DURATIONS[this.durationIndex] === -1 ?
      '永久有效的授权没有倒计时。锁屏、熄屏、退出应用或结束值守会使访问码失效。' :
      '请先核实对方身份。授权后，指定主控可在时限内多次接入。' })
  }

  @Builder
  Setup() {
    Column({ space: this.layout.short ? (this.unattended ? 6 : 10) : 16 }) {
      Row({ space: 8 }) {
        if (this.unattended) {
          Text(this.showSettings ? '连接方式' : METHODS[this.method])
            .fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK)
          if (!this.showSettings) {
            Text(this.method !== Method.Relay && !this.ip ? '请设置本机 IP' : (this.address() || '请设置服务器'))
              .fontSize(15).fontColor(BODY).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
              .layoutWeight(1)
          } else { Blank() }
        } else {
          PanelHeading({ text: '共享本机' })
          Blank()
        }
        TextAction({ label: this.showSettings ? '收起设置' : (this.unattended ? '连接设置' : '视频设置'),
          color: this.showSettings ? TEAL : BODY, icon: $r('app.media.ic_diagnostics'),
          onPress: () => { this.showSettings = !this.showSettings } })
      }.width('100%')
      if (!this.unattended) {
        PanelNote({ text: '一次性连接码有效期为 5 分钟。对方接入时，还需要你在本机确认。' })
      }
      if (!this.unattended || this.showSettings) {
        ChoiceBar({ labels: METHODS, selected: this.method, onSelect: (index: number) => { this.setMode(index) } })
      }
      if (this.unattended && this.showSettings) {
        PanelNote({ text: this.method === Method.Lan ?
          '原版 Windows RustDesk 可用本机 IP、端口和 6 位访问码接入。仅限可信局域网，画面未加密。' :
          (this.method === Method.Pinned ? '仅支持 HMDesk 加密直连，无需服务器。' :
            '原版 RustDesk 和 HMDesk 可通过自建服务器使用设备 ID 加密连接。') })
      }
      if (this.showSettings) {
        Text('视频编码').fontSize(14).fontColor(BODY)
        ChoiceBar({ labels: this.unattended ? STANDBY_ENCODERS : ENCODERS, selected: this.encoder,
          onSelect: (index: number) => { this.encoder = index } })
        PanelNote({ text: this.unattended ? '值守期间编码固定。对方不支持 H.264 时，请选择「仅 VP8」。' :
          '自动模式优先使用 H.264 硬件编码。对方没有画面时，可尝试软件 H.264 或 VP8。' })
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
      if (this.unattended) { this.LeaseForm() }
      MainAction({ label: this.unattended ? '准备无人值守' : '生成一次性连接码', dense: this.unattended && this.layout.short,
        ready: this.unattended ? (this.targetId.trim().length > 0 && (this.method !== Method.Lan || this.confirmedLan)) :
          this.method !== Method.Lan || this.confirmedLan,
        onPress: () => { this.begin() } })
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  LeaseCode() {
    PanelHeading({ text: '请先记下访问码' })
    if (this.method !== Method.Lan) {
      DetailRow({ label: '本机设备 ID', value: this.deviceId })
    }
    if (this.method !== Method.Relay) {
      DetailRow({ label: '本机地址', value: this.address() })
    }
    if (this.method === Method.Pinned) {
      Text(this.publicKey).fontSize(14).wordBreak(WordBreak.BREAK_ALL).fontColor(BODY)
      DeskButton({ label: '复制本机公钥', variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M,
        onPress: () => { this.copy(this.publicKey) } })
    }
    Column({ space: 8 }) {
      Text('本次访问码 · 6 位数字').fontSize(14).fontColor(CODE_CAPTION)
      Row({ space: 10 }) {
        Text(formatAccessCode(this.password)).fontFamily('monospace').fontWeight(FontWeight.Bold)
          .fontSize(!this.layout.narrow ? 32 : 24).letterSpacing(2).fontColor(CODE_TEXT).layoutWeight(1)
        Button('复制访问码', { type: ButtonType.Normal }).hoverEffect(HoverEffect.Highlight)
        .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } }).borderRadius(8).fontSize(13).height(32).backgroundColor(CODE_ACTION).fontColor(ON_CODE)
          .onClick(() => { this.copy(this.password) })
      }.width('100%')
      Text('输入时无需空格。仅在此页显示，进入下一步后无法找回。').fontSize(13).fontColor(ON_CODE).lineHeight(20)
    }.width('100%').alignItems(HorizontalAlign.Start).padding(18).borderRadius(14).backgroundColor(CODE_BG)
    DetailRow({ label: '允许的主控 ID', value: this.targetId })
    DetailRow({ label: '有效时长', value: DURATION_NAMES[this.durationIndex] })
    PanelNote({ text: this.method === Method.Lan ?
      '原版 RustDesk 直接连接上方本机地址，在密码框输入 6 位访问码即可（未加密，仅限可信局域网）。' :
      '主控连接本机时，在密码框输入上方访问码。请通过可信渠道传递，不要在被控电脑上保存。' })
    Row({ space: 8 }) {
      DeskCheck({ checked: this.acknowledged, label: '已核对主控 ID 并记下访问码',
        onToggle: (value: boolean) => { this.acknowledged = value } })
      Text('我已核对主控 ID 并记下访问码，了解将共享整个主屏。')
        .fontSize(14).fontColor(BODY).lineHeight(21).layoutWeight(1)
        .onClick(() => { this.acknowledged = !this.acknowledged })
    }.width('100%')
    DeskButton({ label: '隐藏访问码并申请采屏', variant: ButtonVariant.Primary, buttonSize: ButtonSize.L, span: '100%', ready: this.acknowledged,
      onPress: () => { this.arm() } })
  }

  @Builder
  PermissionCard(title: string, description: string, selected: boolean, allowInput: boolean) {
    Button({ type: ButtonType.Normal }) {
      Column({ space: 6 }) {
        Text(title).fontSize(16).fontWeight(FontWeight.Medium).fontColor(selected ? TEAL : INK)
        Text(description).fontSize(13).fontColor(BODY)
      }.width('100%')
    }.layoutWeight(1).height(72).borderRadius(10)
      .backgroundColor(selected ? SOFT : WASH).border({ width: 1, color: selected ? TEAL : LINE })
      .hoverEffect(HoverEffect.Highlight)
      .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } })
      .accessibilityText(title + '，' + description + (selected ? '，已选中' : ''))
      .onClick(() => {
        if (allowInput && this.state.grant === 0) { this.control() }
        if (!allowInput && this.state.grant !== 0) { this.control() }
      })
  }

  @Builder
  LeaseReady() {
    PanelHeading({ text: '选择本次权限' })
    PanelNote({ text: '系统采屏已启动，目前尚未开放网络。开启后，在有效期内通过验证的主控可以直接连接和重连。' })
    PanelNote({ text: '请保持本机亮屏且已解锁。系统自动熄屏或锁屏会结束本轮授权。' })
    DetailRow({ label: '允许的主控 ID', value: this.targetId })
    DetailRow({ label: '有效时长', value: DURATION_NAMES[this.durationIndex] })
    Row({ space: 12 }) {
      this.PermissionCard('只读（推荐）', '仅查看屏幕', this.state.grant === 0, false)
      this.PermissionCard('允许键鼠', this.state.grant === 1 ? '等待系统确认' :
        (this.state.grant === 2 ? '已获系统授权' : '申请系统授权'), this.state.grant !== 0, true)
    }.width('100%')
    PanelNote({ text: this.state.grant === 2 ? '主控可以操作键盘和鼠标，包含其他可见应用。收回后本次不能重新授予。' :
      '保持只读时，对方只能查看主屏，无法操作键盘和鼠标。' })
    if (this.method !== Method.Lan) {
      Row({ space: 8 }) {
        Checkbox().select(this.state.clipboardPregranted === 1).selectedColor(TEAL)
          .accessibilityText('允许共享文本剪贴板')
          .onChange((checked: boolean) => {
            if (!native.clipboard(checked)) { this.notify('无法更改剪贴板权限。', true) }
            this.refresh()
          })
        Text('允许共享文本剪贴板（可选）').fontSize(15).fontColor(BODY).layoutWeight(1)
          .onClick(() => { this.clipToggle() })
      }.width('100%')
      PanelNote({ text: '主控须开启交换。双方手动发送和复制文本，每条最多 8 KiB。' })
    }
    Button(this.state.grant === 2 ? '开启无人值守 · 允许键鼠' : '开启无人值守 · 只读', { type: ButtonType.Normal })
      .enabled(this.state.grant !== 1).width('100%').height(48).fontSize(16).borderRadius(10)
      .backgroundColor(this.state.grant === 2 ? WARNING : TEAL).onClick(() => { this.activate() })
  }

  @Builder
  LeaseActive() {
    PanelHeading({ text: stageTitle(this.state) })
    if (this.state.phase === Phase.Sharing) {
      this.Peer()
      PanelNote({ text: '当前正在共享整个主屏。主控断开后将恢复待机。若要终止后续访问，请点击顶部「结束值守」。' })
    } else if (this.state.phase === Phase.Waiting) {
      PanelNote({ text: this.method === Method.Lan ?
        '已准备好接收局域网连接（未加密）。系统采屏持续运行，未连接时不传送画面。' :
        '已准备好接收加密连接。系统采屏持续运行，未连接时不传送画面。' })
    } else if (this.state.phase === Phase.Authenticating) {
      PanelNote({ text: this.method === Method.Lan ?
        '正在验证主控 ID 和访问码，尚未发送画面。' :
        '正在验证加密通道、主控 ID 和访问码，尚未发送画面。' })
    } else if (this.state.phase === Phase.Capturing) {
      PanelNote({ text: '已通过验证，正在准备最新的主屏画面。' })
    } else if (this.state.phase === Phase.Reconnecting) {
      PanelNote({ text: this.state.retrySeconds.toString() + ' 秒后重新等待主控。当前不发送画面。' })
    } else {
      PanelNote({ text: '正在准备接收连接，请确认状态变为「无人值守中」后再离开。' })
    }
    if (this.method !== Method.Lan) { DetailRow({ label: '本机设备 ID', value: this.deviceId }) }
    if (this.method !== Method.Relay) { DetailRow({ label: '本机地址', value: this.address() }) }
    DetailRow({ label: '允许的主控 ID', value: this.targetId })
    DetailRow({ label: this.state.leaseSeconds === -1 ? '授权期限' : '授权剩余',
      value: timeLeft(this.state.leaseSeconds) })
    DetailRow({ label: '键鼠权限', value: this.state.pregranted === 1 ?
      (this.state.control === 1 ? '正在生效' : '已预授权') : '只读' })
    if (this.state.pregranted === 1) {
      DeskButton({ label: '收回键鼠权限', variant: ButtonVariant.Secondary, buttonSize: ButtonSize.M, span: '100%',
        onPress: () => { native.revoke(); this.refresh() } })
    }
    if (this.state.lastIssue !== 0 && this.state.phase !== Phase.Sharing) {
      Text(lastIssue(this.state.lastIssue)).fontColor(WARNING).fontSize(14).lineHeight(21)
        .padding(12).width('100%').borderRadius(10).backgroundColor(WARNING_SOFT)
    }
    if (this.state.inputLimit !== 0) {
      PanelNote({ text: this.state.inputLimit === 1 ? '服务器要求只读。' : '主控已选择只读。' })
    }
    if (this.state.phase === Phase.Sharing) {
      this.ClipboardAccess()
    } else if (this.state.clipboardPregranted === 1) {
      Button('收回剪贴板权限').fontSize(14).backgroundColor(SOFT).fontColor(TEAL)
        .onClick(() => { this.clipToggle() })
    }
    PanelNote({ text: '锁屏、熄屏、关闭窗口或到期都会结束本次授权。' })
  }

  @Builder
  LeasePanel() {
    Column({ space: 14 }) {
      if (this.state.phase === Phase.Setup) {
        this.LeaseCode()
      } else if (this.state.phase === Phase.Arming) {
        PanelHeading({ text: '等待系统采屏授权' })
        PanelNote({ text: '请在系统弹窗确认共享主屏。编码器首帧不会被发送。取消将使访问码失效。' })
        LoadingProgress().width(32).height(32).color(TEAL)
      } else if (this.state.phase === Phase.Ready) {
        this.LeaseReady()
      } else {
        this.LeaseActive()
      }
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Invitation() {
    Column({ space: 14 }) {
      if (this.state.phase === Phase.Registering) {
        PanelHeading({ text: this.method === Method.Relay ? '正在注册设备' : '准备接收连接' })
        PanelNote({ text: '成功后会显示连接信息。此时尚未采集屏幕。' })
        LoadingProgress().width(32).height(32).color(TEAL)
      } else if (this.state.phase === Phase.Waiting || this.state.phase === Phase.Authenticating) {
        PanelHeading({ text: this.state.phase === Phase.Waiting ? '邀请对方连接' : '对方正在验证连接码' })
        Column({ space: 8 }) {
          Text(this.method === Method.Relay ? '本机设备 ID' : '本机连接地址').fontSize(14).fontColor(BODY)
          Row({ space: 6 }) {
            Text(this.method === Method.Relay ? this.deviceId : this.address())
              .fontSize(!this.layout.narrow ? 24 : 19).fontWeight(FontWeight.Medium).fontColor(INK)
              .layoutWeight(1).wordBreak(WordBreak.BREAK_ALL)
            TextAction({ label: '复制', onPress: () => {
              this.copy(this.method === Method.Relay ? this.deviceId : this.address())
            } })
          }.width('100%')
          if (this.method === Method.Pinned) {
            DetailRow({ label: '设备 ID', value: this.deviceId })
            Text(this.publicKey).fontSize(14).wordBreak(WordBreak.BREAK_ALL).fontColor(BODY)
            TextAction({ label: '复制本机公钥', onPress: () => { this.copy(this.publicKey) } })
          }
          Divider().color(LINE).margin({ top: 6, bottom: 6 })
          Row({ space: 8 }) {
            Text('一次性连接码').fontSize(14).fontColor(BODY)
            Blank()
            if (this.state.phase === Phase.Waiting) {
              TextAction({ label: '更换', icon: $r('app.media.ic_refresh'), onPress: () => { this.replaceInvite() } })
            }
          }.width('100%')
          Text(formatAccessCode(this.password)).fontSize(!this.layout.narrow ? 34 : 25).fontWeight(FontWeight.Bold)
            .fontColor(TEAL).fontFamily('monospace').letterSpacing(2).wordBreak(WordBreak.BREAK_ALL)
        }.width('100%').alignItems(HorizontalAlign.Start).padding(20).borderRadius(14).backgroundColor(BANNER_START)
        PanelNote({ text: '仅发给你信任的人。等待连接时，请保持本窗口在前台。' })
        if (this.state.phase === Phase.Waiting) {
          MainAction({ label: '复制连接信息和连接码', ready: this.password.length > 0,
            onPress: () => { this.copy(this.inviteInfo()) } })
        }
      } else if (this.state.phase === Phase.Pending) {
        PanelHeading({ text: '有人请求查看你的屏幕' })
        this.Peer()
        PanelNote({ text: '连接码已核对。请通过通话等方式核实对方身份。确认后将共享整个主屏，切换到其他应用时仍会继续。' })
        Text('本次先允许观看，键鼠权限默认关闭。').fontSize(15).fontColor(TEAL).fontWeight(FontWeight.Medium)
        Row({ space: 10 }) {
          DeskButton({ label: '拒绝', variant: ButtonVariant.Danger, buttonSize: ButtonSize.L,
            onPress: () => { this.stop('已拒绝连接，连接码已失效。') } }).layoutWeight(1)
          DeskButton({ label: '同意并申请采屏', variant: ButtonVariant.Primary, buttonSize: ButtonSize.L,
            onPress: () => { this.approve() } }).layoutWeight(2)
        }.width('100%')
      } else if (this.state.phase === Phase.Capturing) {
        PanelHeading({ text: '等待系统确认和首帧' })
        PanelNote({ text: '请在系统弹窗中确认共享范围。拒绝或取消将结束本次连接。' })
        LoadingProgress().width(32).height(32).color(TEAL)
      } else if (this.state.phase === Phase.Sharing) {
        PanelHeading({ text: this.state.control === 1 ? '对方可以操作你的电脑' : '对方正在观看主屏' })
        this.Peer()
        PanelNote({ text: '共享范围包含所有可见应用。切换应用后继续共享，随时可以返回此窗口停止。' })
        Divider().color(LINE)
        DetailRow({ label: '键盘和鼠标', value: this.state.control === 1 ? '已允许' : (this.state.grant === 1 ? '等待授权' : '只读') })
        if (this.state.inputLimit !== 0) {
          PanelNote({ text: this.state.inputLimit === 1 ? '服务器限制了键鼠操作，本次仅可观看。' : '对方已选择只读模式。' })
        } else {
          Button(this.state.grant === 0 ? '申请允许对方操作键鼠' : (this.state.grant === 1 ? '取消输入申请' : '收回键鼠权限'),
            { type: ButtonType.Normal }).width('100%').height(44).borderRadius(10).fontSize(15)
            .enabled(this.state.sent > 0).fontColor(this.state.grant === 0 ? ON_PRIMARY : ON_CODE).backgroundColor(this.state.grant === 0 ? TEAL : WARNING)
            .onClick(() => { this.control() })
        }
        this.ClipboardAccess()
      }
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Peer() {
    Column({ space: 6 }) {
      if (this.peerAlias().length > 0) {
        Text('本机备注  ' + this.peerAlias()).fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK)
      }
      Text(this.peer).fontSize(16).fontColor(BODY).wordBreak(WordBreak.BREAK_ALL)
      Text('设备名称和 ID 由对方提供，可能与实际身份不同。').fontSize(13).fontColor(MUTED).lineHeight(19)
    }.width('100%').alignItems(HorizontalAlign.Start).padding(14).borderRadius(12).backgroundColor(WASH)
  }

  @Builder
  ClipboardAccess() {
    if (this.state.encrypted !== 1) {
      PanelNote({ text: '未加密直连不提供剪贴板交换。' })
    } else if (this.state.clipLimit !== 0) {
      PanelNote({ text: this.state.clipLimit === 1 ? '服务器限制了剪贴板交换。' : '等待主控开启剪贴板交换。' })
      if (this.state.clipboardPregranted === 1) {
        Button('收回剪贴板权限').fontSize(14).backgroundColor(SOFT).fontColor(TEAL)
          .onClick(() => { this.clipToggle() })
      }
    } else {
      this.Clipboard()
    }
  }

  @Builder
  Clipboard() {
    Row({ space: 8 }) {
      Text('文本剪贴板').fontSize(15).fontColor(INK).layoutWeight(1)
      Button(this.state.clipboard === 1 ? '关闭交换' : '开启交换')
        .fontSize(14).backgroundColor(SOFT).fontColor(TEAL).enabled(this.state.sent > 0)
        .onClick(() => { this.clipToggle() })
    }.width('100%')
    if (this.state.clipboard === 1) {
      PanelNote({ text: '仅交换文本，每条不超过 8 KiB。本机不会自动读取或覆盖剪贴板。' })
      TextArea({ text: this.compose, placeholder: '粘贴或输入要发送的文本' })
        .fontSize(15).height(72).maxLength(8192).backgroundColor(WASH).borderRadius(10)
        .onChange((v: string) => { this.compose = v })
      Row({ space: 8 }) {
        PasteTextButton({ onPaste: (text: string) => { this.compose = text },
          onError: (message: string) => { this.notify(message, true) } })
        Button('发送文本').fontSize(14).backgroundColor(TEAL).enabled(this.compose.length > 0)
          .onClick(() => {
            if (native.sendText(this.compose)) { this.compose = ''; this.notify('文本已加入发送队列。') }
            else { this.notify('请缩短文本或稍后重试。', true) }
          })
        Button(this.state.text === 1 ? '复制对方文本' : '暂无新文本').fontSize(14).fontColor(TEAL)
          .backgroundColor(SOFT).enabled(this.state.text === 1)
          .onClick(() => { this.copy(native.text(Field.ReceivedText)); this.refresh() })
      }.width('100%')
      if (this.state.text < 0) { PanelNote({ text: '已跳过过长或格式不受支持的内容。' }) }
    }
  }

  @Builder
  Diagnostics() {
    Column({ space: 14 }) {
      DetailRow({ label: '连接方式', value: METHODS[this.method] })
      DetailRow({ label: '传输状态', value: this.state.encrypted === 1 ? '端到端加密 · KX v1' :
        (this.method === Method.Lan ? '未加密' : (this.state.unattended === 1 ? '仅允许加密接入' : '等待加密握手')) })
      if (this.state.width > 0 && this.state.height > 0) {
        DetailRow({ label: '主屏尺寸', value: this.state.width + ' × ' + this.state.height })
      }
      DetailRow({ label: '视频编码', value: this.encoderLabel() })
      if (this.state.unattended === 1) {
        DetailRow({ label: '已接入次数', value: this.state.sessions.toString() })
        DetailRow({ label: '验证失败次数', value: this.state.denied.toString() + ' / 5' })
      }
      if (this.state.phase === Phase.Sharing) {
        Divider().color(LINE)
        DetailRow({ label: '发送帧率', value: this.fps + ' 帧/秒' })
        DetailRow({ label: '视频码率', value: this.rate + ' Mbps' })
        DetailRow({ label: '已发视频帧', value: this.state.sent.toString() })
        DetailRow({ label: '丢弃帧数', value: this.state.dropped.toString() })
        DetailRow({ label: '视频数据量', value: (this.state.bytes / 1048576).toFixed(2) + ' MiB' })
        PanelNote({ text: '以上是本机发送统计，实际显示效果以对方画面为准。' })
      } else if (this.state.unattended === 1) {
        Divider().color(LINE)
        PanelNote({ text: this.state.leaseSeconds !== 0 ? '每次接入均重新验证。重连不延长授权，累计验证失败 5 次将关闭。' :
          '开启前不联网。系统采屏授权和键鼠授权都由你在本机确认。' })
      } else {
        Divider().color(LINE)
        PanelNote({ text: '同意前不会采集你的屏幕。拒绝、关闭窗口或超时都会结束本次邀请。' })
      }
    }.width('100%').alignItems(HorizontalAlign.Start)
  }

  @Builder
  Header() {
    Row({ space: 10 }) {
      if (!this.layout.narrow) {
        Image($r('app.media.app_icon')).width(38).height(38)
        Column({ space: 2 }) {
          Text('HMDesk').fontSize(22).fontWeight(FontWeight.Bold).fontColor(INK)
          Text('共享本机').fontSize(12).fontColor(MUTED)
        }.alignItems(HorizontalAlign.Start)
      }
      Blank()
      if (this.method === Method.Lan) {
        Text('未加密').fontSize(13).fontColor(WARNING)
      } else if (this.state.encrypted === 1) {
        Text('已加密').fontSize(13).fontColor(TEAL)
      }
      Column({ space: 1 }) {
        Text(this.state.unattended === 1 ? stageTitle(this.state) : PHASES[this.state.phase])
          .fontSize(14).fontWeight(FontWeight.Medium).fontColor(TEAL)
        Text(timeLeft(this.state.leaseSeconds !== 0 ? this.state.leaseSeconds : this.state.remaining)).fontSize(13).fontColor(BODY)
      }.alignItems(HorizontalAlign.End)
      if (this.state.unattended === 1 && this.state.leaseSeconds !== 0) {
        ConfirmButton({ label: '结束值守', onConfirm: () => { this.stop('已在本机结束无人值守，访问码已失效。') } })
      } else if (this.state.unattended === 0 && this.state.phase >= Phase.Capturing) {
        ConfirmButton({ label: '停止共享', onConfirm: () => { this.stop('本次连接已停止，连接码已失效。') } })
      } else {
        DeskButton({ label: this.state.unattended === 1 ? '取消准备' : '结束邀请',
          variant: ButtonVariant.Danger, buttonSize: ButtonSize.S,
          onPress: () => { this.stop(this.state.unattended === 1 ? '已取消准备，访问码已失效。' : '已结束邀请，连接码已失效。') } })
      }
    }.width('100%').padding({ left: 12, right: 12, top: 12, bottom: 12 })
      .backgroundColor(PAPER).border({ width: { bottom: 1 }, color: LINE })
  }

  build() {
    Column() {
      if (this.state.phase !== Phase.Idle) { this.Header() }
      if (this.unattended && (this.state.phase === Phase.Idle || this.state.phase === Phase.Setup ||
        this.state.phase === Phase.Arming || this.state.phase === Phase.Ready)) {
        Row({ space: 8 }) {
          Column() {
            StepFlow({ labels: ['配置', '记下访问码', '采屏授权', '权限与开启'],
              current: this.state.phase === Phase.Idle ? 0 : this.state.phase - Phase.Setup + 1 })
          }.layoutWeight(1)
          Button({ type: ButtonType.Normal }) {
            Image($r('app.media.ic_info')).width(18).height(18).colorFilter(iconTint(this.getUIContext(), BODY))
          }.width(32).height(32).backgroundColor(Color.Transparent).accessibilityText('值守说明')
            .onClick(() => { this.showLeaseHelp = !this.showLeaseHelp })
            .bindPopup(this.showLeaseHelp, {
              message: '授权后，指定主控可在时限内多次接入。锁屏、熄屏或退出应用会结束值守。',
              placement: Placement.Bottom, onStateChange: (event) => { this.showLeaseHelp = event.isVisible }
            })
        }.width('100%').constraintSize({ maxWidth: 700 }).padding({ left: 20, right: 20, top: 10 })
      }
      if (this.historyError) { PanelNote({ text: '最近的无人值守记录未能完整保存。' }) }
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
            TextAction({ label: this.showDetails ? '收起详情' : '连接详情', color: BODY,
              icon: $r('app.media.ic_diagnostics'), onPress: () => { this.showDetails = !this.showDetails } })
            if (this.showDetails) { this.Diagnostics() }
          }
        }.width('100%').constraintSize({ maxWidth: 700 }).alignItems(HorizontalAlign.Start)
          .padding({ left: 20, right: 20, top: this.layout.short ? 8 : 22, bottom: 24 })
      }.width('100%').layoutWeight(1).align(Alignment.Top).scrollBar(BarState.Auto)
    }.width('100%').height('100%').backgroundColor(PAPER)
  }
}
