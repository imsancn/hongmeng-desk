// SPDX-License-Identifier: AGPL-3.0-only
import { common } from '@kit.AbilityKit'
import { preferences } from '@kit.ArkData'
import { util } from '@kit.ArkTS'

export enum DeskPage { Control, Share, Book, Standby, Access, Settings }
export enum LinkMode { Lan, Pinned, Relay }
export const METHODS: string[] = ['局域网直连', '公钥直连', '自建中继']

export function formatControllerId(id: string): string {
  return /^[0-9]{9}$/.test(id) ? id.slice(0, 3) + ' ' + id.slice(3, 6) + ' ' + id.slice(6) : id
}

export function normalizeId(value: string): string {
  return value.replace(/\s/g, '')
}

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
      if (/^[1-9][0-9]{8}$/.test(saved)) { return saved }
      // Derive a stable numeric ID on upgrade, even if the first write is interrupted.
      const seed = /^ctrl-[0-9a-f]{12}$/.test(saved) ? saved.slice(5) : util.generateRandomUUID().replace(/-/g, '').slice(0, 12)
      const id = (100000000 + parseInt(seed, 16) % 900000000).toString()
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

  lastTargetId(): string {
    try {
      const saved = this.store.getSync('last-target-id', '') as string
      return /^[a-zA-Z0-9_-]{1,32}$/.test(saved) ? saved : ''
    } catch { return '' }
  }

  async rememberContact(id: string, fallbackAlias: string = '最近主控'): Promise<Contact[]> {
    const clean = normalizeId(id)
    if (!/^[a-zA-Z0-9_-]{1,32}$/.test(clean)) { return this.contacts() }
    const existing = this.contacts()
    const match = existing.find((item: Contact) => item.id === clean)
    const entry = new Contact()
    entry.id = clean
    entry.alias = match && match.alias ? match.alias : fallbackAlias
    const next = [entry, ...existing.filter((item: Contact) => item.id !== clean)].slice(0, 40)
    try {
      this.store.putSync('last-target-id', clean)
      this.store.putSync('contacts', JSON.stringify(next))
      await this.store.flush()
      return next
    } catch { throw new Error('Cannot save recent contact') }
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
