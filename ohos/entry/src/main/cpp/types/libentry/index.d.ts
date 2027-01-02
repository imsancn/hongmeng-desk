export interface HostStatus {
  phase: number
  error: number
  codec: number
  encrypted: number
  remaining: number
  sent: number
  dropped: number
  bytes: number
  control: number
  overflow: number
  clipboard: number
  text: number
  inputLimit: number
  clipLimit: number
  unattended: number
  pregranted: number
  clipboardPregranted: number
  // -1 for a permanent grant, 0 for an inactive grant.
  leaseSeconds: number
  sessions: number
  denied: number
  lastIssue: number
  retrySeconds: number
  grant: number
  inputError: number
  encoder: number
  mediaError: number
  width: number
  height: number
}
export interface HostApi {
  readonly addresses: () => string[];
  readonly validateServer: (address: string, relay: string, publicKey: string) => number;
  readonly begin: (method: number, address: string, relay: string, publicKey: string, filesDir: string, encoder: number, target: string, minutes: number) => number;
  readonly arm: () => boolean;
  readonly activate: (expectedInput: boolean) => boolean;
  readonly requestInput: () => number;
  readonly revoke: () => void;
  readonly approve: () => boolean;
  readonly rotate: () => boolean;
  readonly stop: () => void;
  readonly background: () => void;
  readonly status: () => HostStatus;
  readonly text: (field: number) => string;
  readonly clipboard: (enabled: boolean) => boolean;
  readonly sendText: (text: string) => boolean;
}
export const host: HostApi;

export interface CtrlStatus {
  phase: number
  error: number
  codec: number
  encrypted: number
  kxVersion: number
  relay: number
  width: number
  height: number
  originX: number
  originY: number
  rx: number
  dec: number
  dropped: number
  decError: number
  tx: number
  bytes: number
  rttMs: number
  kbPerm: number
  clipPerm: number
  readOnly: number
  clipboard: number
  text: number
  decoder: number
  frameSeq: number
  previewW: number
  previewH: number
  generation: number
  published: number
  decSkipped: number
  decOverwritten: number
  uiSubmitted: number
  requestedRenderPath: number
  renderPath: number
  renderFallback: number
  lowLatency: number
  streamW: number
  streamH: number
}
export interface FrameSnapshot {
  generation: number
  seq: number
  width: number
  height: number
  previewW: number
  previewH: number
  rgba: ArrayBuffer
}
export interface ControllerApi {
  readonly validateServer: (hbbs: string, hbbr: string, publicKey: string) => number;
  readonly validateKey: (publicKey: string) => number;
  readonly connect: (
    method: number,
    address: string,
    relay: string,
    publicKey: string,
    peerId: string,
    password: string,
    selector: string,
    decoderPref: number,
    readOnly: boolean,
    clipEnabled: boolean
  ) => number;
  readonly disconnect: () => void;
  readonly status: () => CtrlStatus;
  readonly text: (field: number) => string;
  readonly readFrame: (reuse?: ArrayBuffer) => ArrayBuffer | undefined;
  readonly readFrameSnapshot: (afterGeneration: number, afterSeq: number, reuse?: ArrayBuffer) => FrameSnapshot | undefined;
  readonly setPreviewVisible: (visible: boolean) => void;
  readonly reportUiSubmit: (ok: boolean) => void;
  readonly setRenderSurface: (surfaceId: string, width: number, height: number) => boolean;
  readonly clearRenderSurface: () => void;
  readonly setRenderPath: (path: number) => boolean;
  readonly refresh: () => void;
  readonly setOptions: (readOnly: boolean, clipEnabled: boolean) => boolean;
  readonly sendClipboard: (text: string) => boolean;
  readonly sendMouse: (evtType: number, buttons: number, x: number, y: number, modMask: number) => boolean;
  readonly sendKeyChr: (chr: number, down: boolean, modMask: number) => boolean;
  readonly sendKeyControl: (controlKey: number, down: boolean, modMask: number) => boolean;
  readonly sendText: (text: string) => boolean;
}
export const controller: ControllerApi;
