// SPDX-License-Identifier: AGPL-3.0-only
// A public, short-lived route to an attended, pinned session. Neither a Want
// nor a pasteboard record authenticates its sender. Never serialize a form.
export const INVITE_ACTION = 'org.hmdesk.host.action.INVITE'
export const INVITE_PARAM = 'ohdeskInvite'
const PREFIX = 'OHDesk/1'
const LIFETIME = 300

// Only OHDesk attended hosts issue these cards. Accept the grouped code
// displayed by the host, never a saved password from another session.
export function inviteCode(value: string): string {
  return /^[0-9]{3}[ -]?[0-9]{3}$/.test(value) ? value.replace(/[ -]/g, '') : ''
}

export class InviteCard {
  address: string = ''
  peerId: string = ''
  publicKey: string = ''
  expires: number = 0
}

// Cards are meant for another device. Unlike the local lab form they never
// accept loopback, link-local, a hostname, a URL or a non-canonical address.
function privateEndpoint(address: string): boolean {
  const parts = address.split(':')
  if (parts.length !== 2 || !/^[1-9][0-9]{3,4}$/.test(parts[1]) ||
    Number(parts[1]) < 1024 || Number(parts[1]) > 65535) { return false }
  const ip = parts[0].split('.')
  if (ip.length !== 4 || ip.some((v: string) => !/^(0|[1-9][0-9]{0,2})$/.test(v) || Number(v) > 255)) {
    return false
  }
  return ip[0] === '10' || (ip[0] === '192' && ip[1] === '168') ||
    (ip[0] === '172' && Number(ip[1]) >= 16 && Number(ip[1]) <= 31)
}

export function parseInvite(value: string, now: number, validateKey: (key: string) => number): InviteCard | undefined {
  if (typeof value !== 'string' || value.length > 110 || /[^\x21-\x7E]/.test(value)) { return undefined }
  const fields = value.split('|')
  if (fields.length !== 5 || fields[0] !== PREFIX || !/^[1-9][0-9]{9}$/.test(fields[1])) { return undefined }
  const expires = Number(fields[1]) * 1000
  if (!Number.isFinite(now) || expires <= now || expires - now > LIFETIME * 1000 ||
    !privateEndpoint(fields[2]) || !/^[1-9][0-9]{8}$/.test(fields[3]) ||
    !/^[A-Za-z0-9+/]{43}=$/.test(fields[4]) || validateKey(fields[4]) !== 0) { return undefined }
  const card = new InviteCard()
  card.expires = expires
  card.address = fields[2]
  card.peerId = fields[3]
  card.publicKey = fields[4]
  return card
}

export function makeInvite(address: string, peerId: string, publicKey: string, remaining: number, now: number,
  validateKey: (key: string) => number): string {
  // HostStatus.remaining is rounded up. Round down here so the card cannot
  // lengthen the native invitation, including when sent late in its lifetime.
  if (!Number.isInteger(remaining) || remaining < 2 || remaining > LIFETIME) { return '' }
  const expires = Math.floor(now / 1000) + remaining - 1
  const value = [PREFIX, expires.toString(), address, peerId, publicKey].join('|')
  return parseInvite(value, now, validateKey) ? value : ''
}
