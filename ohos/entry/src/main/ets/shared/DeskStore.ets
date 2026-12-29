// SPDX-License-Identifier: AGPL-3.0-only
import { common } from '@kit.AbilityKit'
import { preferences } from '@kit.ArkData'
import { util } from '@kit.ArkTS'

export enum DeskPage { Control, Share, Book, Standby, Access }
export enum LinkMode { Lan, Pinned, Relay }
export const METHODS: string[] = ['局域网直连', '公钥直连', '自建中继']

export class ServerProfile {
  name: string = ''
  hbbs: string = ''
  hbbr: string = ''
  key: string = ''

  // Edit a draft without changing the saved profile until the user chooses Save.
  constructor(source?: ServerProfile) {
    if (source) {
      this.name = source.name
      this.hbbs = source.hbbs
      this.hbbr = source.hbbr
      this.key = source.key
    }
  }
}

export class Contact {
  id: string = ''
  alias: string = ''
}

export class PeerBookmark {
  name: string = ''
  method: number = LinkMode.Relay
  address: string = ''
  peerId: string = ''
  publicKey: string = ''
}

// Navigation only supplies form defaults. It cannot start a session or carry a password.
export class OpenRequest {
  server?: ServerProfile
  bookmark?: PeerBookmark
  contact?: Contact
}

// Retain the host sandbox and the previous Preferences keys on upgrade.
// Only explicitly saved details, the opt-in controller ID and masked history persist.
export class AddressBook {
  private store: preferences.Preferences

  constructor(context: common.UIAbilityContext) {
    this.store = preferences.getPreferencesSync(context, { name: 'host-addresses-v1' })
  }

  // A peer selector, not an authentication secret. Keep it stable across app restarts.
  async controllerId(): Promise<string> {
    try {
      const saved = this.store.getSync('controller-id', '') as string
      if (/^ctrl-[0-9a-f]{12}$/.test(saved)) { return saved }
      const id = 'ctrl-' + util.generateRandomUUID().replace(/-/g, '').slice(0, 12).toLowerCase()
      this.store.putSync('controller-id', id)
      await this.store.flush()
      return id
    } catch { throw new Error('Cannot prepare controller ID') }
  }

  bookmarks(): PeerBookmark[] {
    try {
      const raw = this.store.getSync('bookmarks', '[]') as string
      const list = JSON.parse(raw) as PeerBookmark[]
      return list.slice(0, 40)
    } catch { throw new Error('Cannot load bookmarks') }
  }

  history(): string[] {
    try {
      const raw = this.store.getSync('access-history', '[]') as string
      const items = JSON.parse(raw) as string[]
      return items.filter((item: string) => typeof item === 'string' && item.length <= 120).slice(0, 16)
    } catch { return [] }
  }

  async saveHistory(items: string[]): Promise<void> {
    try {
      this.store.putSync('access-history', JSON.stringify(items.slice(0, 16)))
      await this.store.flush()
    } catch { throw new Error('Cannot save access history') }
  }

  servers(): ServerProfile[] {
    try {
      const raw = this.store.getSync('servers', '[]') as string
      const list = JSON.parse(raw) as ServerProfile[]
      return list.slice(0, 12)
    } catch { throw new Error('Cannot load servers') }
  }

  contacts(): Contact[] {
    try {
      const raw = this.store.getSync('contacts', '[]') as string
      const list = JSON.parse(raw) as Contact[]
      return list.slice(0, 40)
    } catch { throw new Error('Cannot load contacts') }
  }

  async saveServers(profiles: ServerProfile[]): Promise<void> {
    try {
      this.store.putSync('servers', JSON.stringify(profiles))
      await this.store.flush()
    } catch { throw new Error('Cannot save servers') }
  }

  async saveContacts(people: Contact[]): Promise<void> {
    try {
      this.store.putSync('contacts', JSON.stringify(people))
      await this.store.flush()
    } catch { throw new Error('Cannot save contacts') }
  }

  async saveBookmarks(items: PeerBookmark[]): Promise<void> {
    try {
      this.store.putSync('bookmarks', JSON.stringify(items))
      await this.store.flush()
    } catch { throw new Error('Cannot save bookmarks') }
  }
}
