// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from './Language'
import { abilityAccessCtrl, common, Permissions } from '@kit.AbilityKit'
import { BusinessError, pasteboard } from '@kit.BasicServicesKit'
import { util } from '@kit.ArkTS'
import { hilog } from '@kit.PerformanceAnalysisKit'

const READ: Permissions = 'ohos.permission.READ_PASTEBOARD'
const TAG = 'org.hmdesk.host.local'
const LIMIT = 8192
export enum SyncMode { Off, Requesting, Armed, Enabled }

// The app has one session panel. Never read on launch or while the ability is hidden.
let foreground = false
let watcher: ClipboardSync | undefined = undefined

export function clipboardInForeground(): boolean { return foreground }

export function clipboardForeground(visible: boolean): void {
  foreground = visible
  watcher?.visibilityChanged()
}

export function fitsClipboard(text: string): boolean {
  return text.length <= LIMIT && util.TextEncoder.create().encodeInto(text).length <= LIMIT
}

// Tag both received text and local actions (notably copying an access code).
export async function writeLocalText(text: string): Promise<void> {
  const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text)
  const properties = data.getProperty()
  properties.tag = TAG
  properties.shareOption = pasteboard.ShareOption.LOCALDEVICE
  data.setProperty(properties)
  try { await pasteboard.getSystemPasteboard().setData(data) }
  catch (err) {
    hilog.warn(0x0000, 'HMDeskClip', 'write code=%{public}d', (err as BusinessError).code)
    throw new Error('Pasteboard write failed')
  }
}

export class ClipboardSync {
  private mode: SyncMode = SyncMode.Off
  private epoch: number = 0
  private sequence: number = 0
  private token: number = 0
  private lastChange: number = -1
  private listening: boolean = false
  private report: (mode: SyncMode, info: string) => void
  private live: () => boolean
  private allowBackground: boolean
  private send: (text: string) => boolean
  private update: () => void = () => { this.readChange() }

  constructor(live: () => boolean, send: (text: string) => boolean,
    report: (mode: SyncMode, info: string) => void, allowBackground: boolean = false) {
    this.live = live
    this.send = send
    this.report = report
    this.allowBackground = allowBackground
  }

  private log(stage: string, code: number): void {
    hilog.warn(0x0000, 'HMDeskClip', '%{public}s code=%{public}d', stage, code)
  }

  private granted(): boolean {
    try {
      return abilityAccessCtrl.createAtManager().checkAccessTokenSync(this.token, READ) ===
        abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED
    } catch (err) {
      this.log('check', (err as BusinessError).code)
      return false
    }
  }

  // Prepared after local screen approval or explicitly enabled during a session.
  async enable(context: common.UIAbilityContext, prepare: boolean = false, interactive: boolean = true): Promise<void> {
    if (!foreground || this.mode !== SyncMode.Off || (!prepare && !this.live())) { return }
    const epoch = ++this.epoch
    this.mode = SyncMode.Requesting
    this.report(this.mode, tr('等待系统授权'))
    try {
      this.token = context.applicationInfo.accessTokenId
      if (!this.granted()) {
        if (!interactive) { this.stop(); return }
        const result = await abilityAccessCtrl.createAtManager().requestPermissionsFromUser(context, [READ])
        if (epoch !== this.epoch) { return }
        if (result.authResults[0] !== abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED || !this.granted()) {
          this.stop(tr('未获读取权限，可点「粘贴」手动发送，或在系统设置中允许后重试。'))
          return
        }
      }
      this.mode = SyncMode.Armed
      if (prepare) {
        this.report(this.mode, tr('已授权首次连接，待机时不读取'))
      } else {
        this.start()
      }
    } catch (err) {
      if (epoch !== this.epoch) { return }
      this.log('authorize', (err as BusinessError).code)
      this.stop(tr('系统无法授权，请用「粘贴」手动发送。'))
    }
  }

  start(): void {
    if (this.mode !== SyncMode.Armed) { return }
    if (!this.live()) { this.stop(); return }
    try {
      if (!this.granted()) { this.stop(tr('读取权限已收回，自动发送已停止。')); return }
      const board = pasteboard.getSystemPasteboard()
      this.lastChange = board.getChangeCount()
      board.on('update', this.update)
      this.listening = true
      watcher = this
      this.mode = SyncMode.Enabled
      this.report(this.mode, tr('自动同步已开启'))
    } catch (err) {
      this.log('enable', (err as BusinessError).code)
      this.stop(tr('系统未允许自动读取或监听，请用「粘贴」手动发送。'))
    }
  }

  // Keep only the current lease's opt-in. Discard any read in flight and take
  // a new change-count baseline after the next authenticated first frame.
  pauseForReconnect(): void {
    if (this.mode !== SyncMode.Enabled) { return }
    const token = this.token
    const permitted = this.granted()
    this.stop()
    if (!permitted) { return }
    this.token = token
    this.mode = SyncMode.Armed
    this.report(this.mode, tr('等待加密重连，待机时不读取'))
  }

  stop(info: string = ''): void {
    this.epoch++
    this.sequence++
    this.token = 0
    this.lastChange = -1
    if (watcher === this) { watcher = undefined }
    if (this.listening) {
      try { pasteboard.getSystemPasteboard().off('update', this.update) }
      catch (err) { this.log('unsubscribe', (err as BusinessError).code) }
      this.listening = false
    }
    this.mode = SyncMode.Off
    this.report(this.mode, info)
  }

  visibilityChanged(): void {
    this.sequence++
    if (this.listening && (foreground || this.allowBackground)) { this.readChange() }
  }

  private canRead(): boolean {
    return this.listening && (foreground || this.allowBackground) && this.live()
  }

  private permissionDenied(): void {
    if (foreground) { this.stop(tr('读取权限已收回，自动发送已停止。')) }
    else { this.report(this.mode, tr('切回窗口后同步最新一条')) }
  }

  private async readChange(): Promise<void> {
    if (!this.canRead()) { return }
    const sequence = ++this.sequence
    try {
      if (!this.granted()) { this.permissionDenied(); return }
      const board = pasteboard.getSystemPasteboard()
      const change = board.getChangeCount()
      if (change === this.lastChange || !board.hasDataType(pasteboard.MIMETYPE_TEXT_PLAIN)) { return }
      if (board.getDataSource() === 'org.hmdesk.host') { return }
      const data = await board.getData()
      if (sequence !== this.sequence || !this.canRead() || change !== board.getChangeCount()) { return }
      if (!this.granted()) { this.permissionDenied(); return }
      const properties = data.getProperty()
      if (properties.tag === TAG || properties.shareOption === pasteboard.ShareOption.INAPP ||
        !data.hasType(pasteboard.MIMETYPE_TEXT_PLAIN)) { return }
      const text = data.getPrimaryText()
      if (!text) { return }
      if (!fitsClipboard(text) || text.includes('\u0000')) {
        this.report(this.mode, tr('已跳过超出 8 KiB 或格式不支持的文本。'))
        return
      }
      if (!this.send(text)) {
        this.log('enqueue', -1)
        this.report(this.mode, tr('发送失败，请重新复制或点「粘贴」重试。'))
        return
      }
      this.lastChange = change
      this.report(this.mode, tr('自动同步已开启'))
    } catch (err) {
      if (sequence !== this.sequence) { return }
      const code = (err as BusinessError).code
      this.log('read', code)
      if (code === 201) { this.permissionDenied() }
      else { this.report(this.mode, tr('系统剪贴板暂不可用，请重新复制或手动发送。')) }
    }
  }
}
