// SPDX-License-Identifier: AGPL-3.0-only
import { tr } from './Language'
import { common } from '@kit.AbilityKit'
import { AddressBook, Contact, normalizeId, METHODS, OpenRequest, PeerBookmark, DeskPage, ServerProfile } from './DeskStore'
import { TEAL, SOFT, INK, BODY, MUTED, PAPER, WASH, LINE, iconTint, CONTENT_WIDTH } from './Colors'
import { LayoutState } from './LayoutState'
import { ServerSettings } from './ServerSettings'
import { ChoiceBar, DeskField, Notice, PanelNote, TextAction, DeskButton, ButtonVariant, ButtonSize } from './UiParts'

enum BookTab { Devices, Contacts, Servers, History }

@Component
export struct AddressBookPanel {
  onOpen: (page: DeskPage, request: OpenRequest) => void = (_section: DeskPage, _request: OpenRequest) => {}
  @Consume layout: LayoutState
  @State private tab: BookTab = BookTab.Devices
  @State private query: string = ''
  @State private pendingKey: string = ''
  private pendingTab: BookTab = BookTab.Devices
  private undoTimer: number = -1
  private scroll: Scroller = new Scroller()
  @State private tip: string = ''
  @State private error: boolean = false
  @State private addingServer: boolean = false
  @State private draft: ServerProfile = new ServerProfile()
  @State private servers: ServerProfile[] = []
  @State private bookmarks: PeerBookmark[] = []
  @State private contacts: Contact[] = []
  @State private events: string[] = []
  @State private contactId: string = ''
  @State private alias: string = ''
  private book: AddressBook | undefined

  aboutToAppear(): void {
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      this.book = new AddressBook(ctx)
      this.servers = this.book.servers()
      this.contacts = this.book.contacts()
      this.events = this.book.history()
      this.bookmarks = this.book.bookmarks()
    } catch { this.notify(tr('无法读取本机地址簿。'), true) }
  }

  private notify(text: string, failed: boolean = false): void {
    this.tip = text
    this.error = failed
  }

  private chooseDevice(bookmark: PeerBookmark): void {
    const request = new OpenRequest()
    request.bookmark = bookmark
    this.onOpen(DeskPage.Control, request)
  }

  private chooseContact(contact: Contact): void {
    const request = new OpenRequest()
    request.contact = contact
    this.onOpen(DeskPage.Standby, request)
  }

  private chooseServer(server: ServerProfile, page: DeskPage): void {
    const request = new OpenRequest()
    request.server = server
    this.onOpen(page, request)
  }

  private matches(value: string): boolean {
    return value.toLowerCase().includes(this.query.trim().toLowerCase())
  }

  private pending(key: string): boolean {
    return this.pendingTab === this.tab && this.pendingKey === key
  }

  private remove(key: string): void {
    this.getUIContext().getFocusController().clearFocus()
    this.finishRemoval()
    this.pendingTab = this.tab
    this.pendingKey = key
    this.undoTimer = setTimeout(() => { this.finishRemoval() }, 5000)
  }

  private undo(): void {
    clearTimeout(this.undoTimer)
    this.pendingKey = ''
  }

  private finishRemoval(): void {
    if (!this.pendingKey || !this.book) { return }
    const key = this.pendingKey
    this.undo()
    if (this.pendingTab === BookTab.Devices) {
      const list = this.bookmarks.filter((item: PeerBookmark) => item.name !== key)
      this.bookmarks = list
      this.book.saveBookmarks(list).catch(() => { this.notify(tr('移除失败，请重新打开地址簿。'), true) })
    } else if (this.pendingTab === BookTab.Servers) {
      const list = this.servers.filter((item: ServerProfile) => item.name !== key)
      this.servers = list
      this.book.saveServers(list).catch(() => { this.notify(tr('移除失败，请重新打开地址簿。'), true) })
    } else {
      const list = this.contacts.filter((item: Contact) => item.id !== key)
      this.contacts = list
      this.book.saveContacts(list).catch(() => { this.notify(tr('移除失败，请重新打开地址簿。'), true) })
    }
  }

  aboutToDisappear(): void {
    this.finishRemoval()
  }

  @Builder
  ItemMenu(key: string, contact?: Contact, server?: ServerProfile) {
    Menu() {
      if (contact) {
        MenuItem({ content: tr('编辑') }).onClick(() => {
          this.contactId = contact.id
          this.alias = contact.alias
          this.scroll.scrollEdge(Edge.Top)
        })
      }
      if (server) {
        MenuItem({ content: tr('共享本机') }).onClick(() => { this.chooseServer(server, DeskPage.Share) })
      }
      MenuItem({ content: tr('移除') }).onClick(() => { this.remove(key) })
    }
  }

  @Builder
  More(key: string, contact?: Contact, server?: ServerProfile) {
    Button('⋯', { type: ButtonType.Normal }).width(36).height(36).fontSize(20).fontColor(BODY)
      .borderRadius(8).backgroundColor(WASH).accessibilityText(tr('更多操作')).hoverEffect(HoverEffect.Highlight)
      .stateStyles({ pressed: { .opacity(0.82) }, focused: { .border({ width: 2, color: BODY }) } })
      .bindMenu(this.ItemMenu(key, contact, server))
  }

  private async saveContact(): Promise<void> {
    this.finishRemoval()
    if (!this.book) { this.notify(tr('本地存储不可用。'), true); return }
    const entry = new Contact()
    entry.id = normalizeId(this.contactId)
    entry.alias = this.alias.trim()
    const list = this.contacts.filter((item: Contact) => item.id !== entry.id)
    if (!/^[a-zA-Z0-9_-]{1,32}$/.test(entry.id) || !entry.alias) {
      this.notify(tr('请填写有效的主控 ID 和备注。'), true); return
    }
    if (list.length >= 40) { this.notify(tr('通讯录已满，请先移除联系人。'), true); return }
    list.unshift(entry)
    this.getUIContext().getFocusController().clearFocus()
    try {
      await this.book.saveContacts(list)
      this.contacts = list
      this.contactId = ''
      this.alias = ''
      this.notify(tr('已保存备注，下次仍须确认。'))
    } catch { this.notify(tr('更新联系人失败。'), true) }
  }

  @Builder
  Empty(icon: Resource, title: string, detail: string) {
    Column({ space: 10 }) {
      Image(icon).width(40).height(40).colorFilter(iconTint(this.getUIContext(), MUTED)).margin({ bottom: 4 })
      Text(title).fontSize(17).fontWeight(FontWeight.Medium).fontColor(INK)
      Text(detail).fontSize(14).lineHeight(22).textAlign(TextAlign.Center).fontColor(MUTED)
    }.width('100%').padding({ left: 8, right: 8, top: 34, bottom: 8 })
  }

  @Builder
  ItemTitle(name: string, detail: string, icon: Resource) {
    Row({ space: 12 }) {
      Column() {
        Image(icon).width(22).height(22).colorFilter(iconTint(this.getUIContext(), TEAL))
      }.width(42).height(42).justifyContent(FlexAlign.Center).borderRadius(12).backgroundColor(SOFT)
      Column({ space: 5 }) {
        Text(name).fontSize(16).fontWeight(FontWeight.Medium).fontColor(INK).wordBreak(WordBreak.BREAK_ALL)
        Text(detail).fontSize(14).fontColor(MUTED).wordBreak(WordBreak.BREAK_ALL)
      }.layoutWeight(1).alignItems(HorizontalAlign.Start)
    }.width('100%')
  }

  @Builder
  Devices() {
    if (!this.bookmarks.length) {
      this.Empty($r('app.media.ic_device_bookmark'), tr('还没有收藏设备'), tr('在远程协助页填写对方设备后，选择「收藏设备」。'))
      TextAction({ label: tr('前往远程协助'), onPress: () => { this.onOpen(DeskPage.Control, new OpenRequest()) } })
    }
    ForEach(this.bookmarks.filter((item: PeerBookmark) => !this.pending(item.name) &&
      this.matches(item.name + ' ' + item.peerId + ' ' + item.address)), (item: PeerBookmark) => {
      Row({ space: 8 }) {
        Column() {
          this.ItemTitle(item.name, tr(METHODS[item.method]) + '  ·  ' + (item.peerId || item.address),
            $r('app.media.ic_nav_control'))
        }.layoutWeight(1)
        TextAction({ label: tr('使用'), onPress: () => { this.chooseDevice(item) } })
        this.More(item.name)
      }.width('100%').bindContextMenu(this.ItemMenu(item.name), ResponseType.RightClick)
      Divider().color(LINE)
    }, (item: PeerBookmark) => item.name + item.method + item.address + item.peerId + item.publicKey)
  }

  @Builder
  Contacts() {
    Column({ space: 12 }) {
      Flex({ direction: !this.layout.narrow ? FlexDirection.Row : FlexDirection.Column, justifyContent: FlexAlign.SpaceBetween }) {
        Column() {
          DeskField({ value: this.contactId, hint: tr('主控 ID'), limit: 32,
            onEdit: (v: string) => { this.contactId = v } })
        }.width(!this.layout.narrow ? '49%' : '100%')
        Column() {
          DeskField({ value: this.alias, hint: tr('联系人备注'), limit: 24,
            onEdit: (v: string) => { this.alias = v }, onDone: () => { this.saveContact() } })
        }.width(!this.layout.narrow ? '49%' : '100%').margin({ top: !this.layout.narrow ? 0 : 10 })
      }.width('100%')
      Row({ space: 10 }) {
        Column() {
          PanelNote({ text: tr('相同的主控 ID 会更新备注。接入前仍需核对身份。') })
        }.layoutWeight(1)
        DeskButton({ label: tr('保存'), variant: ButtonVariant.Primary, buttonSize: ButtonSize.M, span: 84,
          onPress: () => { this.saveContact() } })
      }.width('100%')
    }.width('100%').backgroundColor(WASH).padding(14).borderRadius(12)
    ForEach(this.contacts.filter((person: Contact) => !this.pending(person.id) &&
      this.matches(person.alias + ' ' + person.id)), (person: Contact) => {
      Flex({ direction: !this.layout.narrow ? FlexDirection.Row : FlexDirection.Column,
        alignItems: !this.layout.narrow ? ItemAlign.Center : ItemAlign.Start }) {
        Column() {
          this.ItemTitle(person.alias, person.id, $r('app.media.ic_contacts'))
        }.width(!this.layout.narrow ? '60%' : '100%')
        Row({ space: 6 }) {
          TextAction({ label: tr('用于值守'), onPress: () => { this.chooseContact(person) } })
          this.More(person.id, person)
        }.width(!this.layout.narrow ? '40%' : '100%').justifyContent(FlexAlign.End)
      }.width('100%').bindContextMenu(this.ItemMenu(person.id, person), ResponseType.RightClick)
      Divider().color(LINE)
    }, (person: Contact) => person.id + ' ' + person.alias)
  }

  @Builder
  Servers() {
    if (this.addingServer) {
      ServerSettings({ profile: $draft, profiles: $servers, expanded: $addingServer, book: this.book, adding: true })
    } else {
      if (!this.servers.length) {
        this.Empty($r('app.media.ic_server_relay'), tr('暂无自建服务器'), tr('保存配置后，控制远端和共享本机都能使用。'))
      }
      if (this.book) {
        TextAction({ label: tr('添加服务器'), icon: $r('app.media.ic_server_relay'), onPress: () => {
          this.finishRemoval()
          this.draft = new ServerProfile()
          this.addingServer = true
          this.notify('')
        } })
      }
    }
    ForEach(this.servers.filter((profile: ServerProfile) => !this.pending(profile.name) &&
      this.matches(profile.name + ' ' + profile.hbbs)), (profile: ServerProfile) => {
      Flex({ direction: !this.layout.narrow ? FlexDirection.Row : FlexDirection.Column,
        alignItems: !this.layout.narrow ? ItemAlign.Center : ItemAlign.Start }) {
        Column() {
          this.ItemTitle(profile.name, profile.hbbs, $r('app.media.ic_server_relay'))
        }.width(!this.layout.narrow ? '55%' : '100%')
        Row({ space: 5 }) {
          TextAction({ label: tr('控制远端'), onPress: () => { this.chooseServer(profile, DeskPage.Control) } })
          this.More(profile.name, undefined, profile)
        }.width(!this.layout.narrow ? '45%' : '100%').justifyContent(FlexAlign.End)
      }.width('100%').bindContextMenu(this.ItemMenu(profile.name, undefined, profile), ResponseType.RightClick)
      Divider().color(LINE)
    }, (profile: ServerProfile) => profile.name + profile.hbbs + profile.hbbr + profile.key)
  }

  @Builder
  History() {
    if (!this.events.length) {
      this.Empty($r('app.media.ic_history'), tr('暂无值守记录'), tr('开启无人值守后，最近 16 条记录会保存在本机。'))
    } else {
      PanelNote({ text: tr('本机最近 16 条记录，主控 ID 仅显示末尾 4 位。') })
      ForEach(this.events.filter((event: string) => this.matches(event)), (event: string, index: number) => {
        Row({ space: 12 }) {
          Circle().width(9).height(9).fill(index === 0 ? TEAL : MUTED)
          Column({ space: 4 }) {
            Text(event.slice(0, 14)).fontSize(13).fontColor(MUTED)
            Text(event.slice(14).trim()).fontSize(14).fontColor(BODY).lineHeight(22)
          }.layoutWeight(1).alignItems(HorizontalAlign.Start)
        }.width('100%').padding({ left: 8 }).border({ width: { left: 1 }, color: LINE })
      }, (event: string, index: number) => index.toString() + event)
    }
  }

  build() {
    Stack({ alignContent: Alignment.Bottom }) {
      Column({ space: 16 }) {
        ChoiceBar({ labels: [tr('设备'), tr('联系人'), tr('服务器'), tr('值守记录')], selected: this.tab,
          onSelect: (index: number) => {
            this.query = ''
            this.tab = index
            this.notify('')
            this.scroll.scrollEdge(Edge.Top)
          } })
        DeskField({ hint: tr('搜索') + [tr('设备'), tr('联系人'), tr('服务器'), tr('值守记录')][this.tab], value: this.query,
          dense: true, onEdit: (value: string) => { this.query = value } })
        if (this.tip) { Notice({ text: this.tip, error: this.error }) }
        Scroll(this.scroll) {
          Column({ space: 16 }) {
            if (this.tab === BookTab.Devices) { this.Devices() }
            else if (this.tab === BookTab.Contacts) { this.Contacts() }
            else if (this.tab === BookTab.Servers) { this.Servers() }
            else { this.History() }
          }.width('100%').padding({ top: 8, bottom: 20 })
        }.width('100%').layoutWeight(1).align(Alignment.Top).scrollBar(BarState.Auto)
      }.width('100%').height('100%').constraintSize({ maxWidth: CONTENT_WIDTH })
        .padding({ left: !this.layout.narrow ? 30 : 16, right: !this.layout.narrow ? 30 : 16, top: !this.layout.narrow ? 32 : 18 })
        .backgroundColor(PAPER)
      if (this.pendingKey) {
        Row({ space: 12 }) {
          Text(tr('已移除')).fontSize(14).fontColor(INK)
          TextAction({ label: tr('撤销'), onPress: () => { this.undo() } })
        }.padding({ left: 16, right: 10, top: 4, bottom: 4 }).borderRadius(10)
          .backgroundColor(SOFT).margin({ bottom: 14 })
      }
    }.width('100%').height('100%')
  }
}
