// SPDX-License-Identifier: AGPL-3.0-only
import { controller, host } from 'libentry.so'
import { InviteCard, parseInvite } from './InviteCard'
import { LinkMode, normalizeId, PeerBookmark } from './DeskStore'

// At most one untrusted preview, never a connection request or a persistent record.
const INBOX = 'pendingInvite'
let expiryTimer: number = -1

export function dismissInvite(): void {
  clearTimeout(expiryTimer)
  expiryTimer = -1
  AppStorage.setOrCreate(INBOX, '')
}

function idle(): boolean {
  return controller.status().phase === 0 && host.status().phase === 0
}

function parse(value: string): InviteCard | undefined {
  return parseInvite(value, Date.now(), (key: string) => controller.validateKey(key))
}

// A suspended window may resume before its timeout runs. Recheck the absolute
// deadline on foregrounding, including after a device clock correction.
export function pruneInvite(): void {
  const pending = AppStorage.get<string>(INBOX)
  if (pending && (!idle() || !parse(pending))) { dismissInvite() }
}

export function offerInvite(value: string): boolean {
  const card = parse(value)
  if (!card || !idle()) { return false }
  const pending = AppStorage.get<string>(INBOX)
  // An external launch must never replace the card under the user's pointer.
  if (pending && parse(pending)) { return pending === value }
  clearTimeout(expiryTimer)
  AppStorage.setOrCreate(INBOX, value)
  expiryTimer = setTimeout(() => {
    if (AppStorage.get<string>(INBOX) === value) { dismissInvite() }
  }, Math.max(1, card.expires - Date.now()))
  return true
}

export function currentInvite(value: string): InviteCard | undefined {
  if (!idle() || AppStorage.get<string>(INBOX) !== value) { return undefined }
  return parse(value)
}

export enum PinCheck { New, Match, Conflict }

// Manual bookmarks can contain an omitted default port or leading zeros
// in a port. Compare the actual endpoint, even when the peer ID differs.
function bookmarkEndpoint(address: string): string {
  const parts = address.trim().split(':')
  return parts[0] + ':' + (parts.length === 1 ? '21118' : Number(parts[1]).toString())
}

export function checkPin(card: InviteCard, bookmarks: PeerBookmark[]): PinCheck {
  let match = PinCheck.New
  for (const item of bookmarks) {
    if (!item) { return PinCheck.Conflict }
    if (item.method !== LinkMode.Pinned) { continue }
    if (typeof item.peerId !== 'string' || typeof item.address !== 'string') { return PinCheck.Conflict }
    if (normalizeId(item.peerId) === card.peerId) {
      if (item.publicKey !== card.publicKey) { return PinCheck.Conflict }
      match = PinCheck.Match
    }
    if (bookmarkEndpoint(item.address) === card.address && item.publicKey !== card.publicKey) { return PinCheck.Conflict }
  }
  return match
}
