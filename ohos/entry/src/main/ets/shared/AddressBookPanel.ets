// SPDX-License-Identifier: AGPL-3.0-only
import { common } from '@kit.AbilityKit'
import { AddressBook, Contact, METHODS, OpenRequest, PeerBookmark, DeskPage, ServerProfile } from './DeskStore'
import { TEAL, SOFT, RED, INK, BODY, MUTED, PAPER, WASH, LINE, iconTint, CONTENT_WIDTH } from './Colors'
import { LayoutState } from './LayoutState'
import { ServerSettings } from './ServerSettings'
import { ChoiceBar, DeskField, Notice, PanelNote, TextAction, DeskButton, ButtonVariant, ButtonSize } from './UiParts'

enum BookTab { Devices, Contacts, Servers, History }

@Component
export struct AddressBookPanel {
  onOpen: (page: DeskPage, request: OpenRequest) => void = (_section: DeskPage, _request: OpenRequest) => {}
  @Consume layout: LayoutState
  @State private tab: BookTab = BookTab.Devices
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
    } catch { this.notify('无法读取本机地址簿。', true) }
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

  private async removeServer(name: string): Promise<void> {
    if (!this.book) { return }
    const list = this.servers.filter((item: ServerProfile) => item.name !== name)
    try {
      await this.book.saveServers(list)
      this.servers = list
      this.notify('已从本机移除服务器配置。')
    } catch { this.notify('移除失败。', true) }
  }

  private async removeBookmark(name: string): Promise<void> {
    if (!this.book) { return }
    const list = this.bookmarks.filter((item: PeerBookmark) => item.name !== name)
    try {
      await this.book.saveBookmarks(list)
      this.bookmarks = list
      this.notify('已移除设备书签。')
    } catch { this.notify('移除失败。', true) }
  }

  private async saveContact(removeId: string = ''): Promise<void> {
    if (!this.book) { this.notify('本地存储不可用。', true); return }
    const entry = new Contact()
    entry.id = this.contactId.trim()
    entry.alias = this.alias.trim()
    const list = this.contacts.filter((item: Contact) => item.id !== (removeId || entry.id))
    if (!removeId) {
      if (!/^[a-zA-Z0-9_-]{1,32}$/.test(entry.id) || !entry.alias) {
        this.notify('请填写有效的主控 ID 和备注。', true); return
      }
      if (list.length >= 40) { this.notify('通讯录已满，请先移除联系人。', true); return }
      list.unshift(entry)
      this.getUIContext().getFocusController().clearFocus()
    }
    try {
      await this.book.saveContacts(list)
      this.contacts = list
      this.contactId = ''
      this.alias = ''
      this.notify(removeId ? '已移除联系人。' : '已保存备注，下次仍须确认。')
    } catch { this.notify('更新联系人失败。', true) }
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
      this.Empty($r('app.media.ic_device_bookmark'), '还没有收藏设备', '在远程协助页填写对方设备后，选择「收藏设备」。')
      TextAction({ label: '前往远程协助', onPress: () => { this.onOpen(DeskPage.Control, new OpenRequest()) } })
    }
    ForEach(this.bookmarks, (item: PeerBookmark) => {
      Row({ space: 8 }) {
        Column() {
          this.ItemTitle(item.name, METHODS[item.method] + '  ·  ' + (item.peerId || item.address),
            $r('app.media.ic_nav_control'))
        }.layoutWeight(1)
        TextAction({ label: '使用', onPress: () => { this.chooseDevice(item) } })
        TextAction({ label: '移除', color: RED, onPress: () => { this.removeBookmark(item.name) } })
      }.width('100%')
      Divider().color(LINE)
    }, (item: PeerBookmark) => item.name + item.method + item.address + item.peerId + item.publicKey)
  }

  @Builder
  Contacts() {
    Column({ space: 12 }) {
      Flex({ direction: !this.layout.narrow ? FlexDirection.Row : FlexDirection.Column, justifyContent: FlexAlign.SpaceBetween }) {
        Column() {
          DeskField({ value: this.contactId, hint: '主控 ID', limit: 32,
            onEdit: (v: string) => { this.contactId = v } })
        }.width(!this.layout.narrow ? '49%' : '100%')
        Column() {
          DeskField({ value: this.alias, hint: '联系人备注', limit: 24,
            onEdit: (v: string) => { this.alias = v }, onDone: () => { this.saveContact() } })
        }.width(!this.layout.narrow ? '49%' : '100%').margin({ top: !this.layout.narrow ? 0 : 10 })
      }.width('100%')
      Row({ space: 10 }) {
        Column() {
          PanelNote({ text: '相同的主控 ID 会更新备注。接入前仍需核对身份。' })
        }.layoutWeight(1)
        DeskButton({ label: '保存', variant: ButtonVariant.Primary, buttonSize: ButtonSize.M, span: 84,
          onPress: () => { this.saveContact() } })
      }.width('100%')
    }.width('100%').backgroundColor(WASH).padding(14).borderRadius(12)
    ForEach(this.contacts, (person: Contact) => {
      Flex({ direction: !this.layout.narrow ? FlexDirection.Row : FlexDirection.Column,
        alignItems: !this.layout.narrow ? ItemAlign.Center : ItemAlign.Start }) {
        Column() {
          this.ItemTitle(person.alias, person.id, $r('app.media.ic_contacts'))
        }.width(!this.layout.narrow ? '60%' : '100%')
        Row({ space: 6 }) {
          TextAction({ label: '用于值守', onPress: () => { this.chooseContact(person) } })
          TextAction({ label: '编辑', color: BODY, onPress: () => {
            this.contactId = person.id
            this.alias = person.alias
            this.scroll.scrollEdge(Edge.Top)
          } })
          TextAction({ label: '移除', color: RED, onPress: () => { this.saveContact(person.id) } })
        }.width(!this.layout.narrow ? '40%' : '100%').justifyContent(FlexAlign.End)
      }.width('100%')
      Divider().color(LINE)
    }, (person: Contact) => person.id + ' ' + person.alias)
  }

  @Builder
  Servers() {
    if (this.addingServer) {
      ServerSettings({ profile: $draft, profiles: $servers, expanded: $addingServer, book: this.book, adding: true })
    } else {
      if (!this.servers.length) {
        this.Empty($r('app.media.ic_server_relay'), '暂无自建服务器', '保存配置后，控制远端和共享本机都能使用。')
      }
      if (this.book) {
        TextAction({ label: '添加服务器', icon: $r('app.media.ic_server_relay'), onPress: () => {
          this.draft = new ServerProfile()
          this.addingServer = true
          this.notify('')
        } })
      }
    }
    ForEach(this.servers, (profile: ServerProfile) => {
      Flex({ direction: !this.layout.narrow ? FlexDirection.Row : FlexDirection.Column,
        alignItems: !this.layout.narrow ? ItemAlign.Center : ItemAlign.Start }) {
        Column() {
          this.ItemTitle(profile.name, profile.hbbs, $r('app.media.ic_server_relay'))
        }.width(!this.layout.narrow ? '55%' : '100%')
        Row({ space: 5 }) {
          TextAction({ label: '控制远端', onPress: () => { this.chooseServer(profile, DeskPage.Control) } })
          TextAction({ label: '共享本机', onPress: () => { this.chooseServer(profile, DeskPage.Share) } })
          TextAction({ label: '移除', color: RED, onPress: () => { this.removeServer(profile.name) } })
        }.width(!this.layout.narrow ? '45%' : '100%').justifyContent(FlexAlign.End)
      }.width('100%')
      Divider().color(LINE)
    }, (profile: ServerProfile) => profile.name + profile.hbbs + profile.hbbr + profile.key)
  }

  @Builder
  History() {
    if (!this.events.length) {
      this.Empty($r('app.media.ic_history'), '暂无值守记录', '开启无人值守后，最近 16 条记录会保存在本机。')
    } else {
      PanelNote({ text: '本机最近 16 条记录，主控 ID 仅显示末尾 4 位。' })
      ForEach(this.events, (event: string, index: number) => {
        Text(event).fontSize(14).fontColor(BODY).lineHeight(22).width('100%')
        Divider().color(LINE)
      }, (event: string, index: number) => index.toString() + event)
    }
  }

  build() {
    Column({ space: 16 }) {
      ChoiceBar({ labels: ['设备', '联系人', '服务器', '值守记录'], selected: this.tab,
        onSelect: (index: number) => {
          this.tab = index
          this.notify('')
          this.scroll.scrollEdge(Edge.Top)
        } })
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
  }
}
