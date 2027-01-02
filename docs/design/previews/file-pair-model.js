// SPDX-License-Identifier: AGPL-3.0-only
// Local UX fixture. No native clipboard, filesystem, network or RustDesk codec.
'use strict';

class FilePair {
  constructor(mode = 'files', now = () => Date.now()) {
    this.now = now;
    this.serial = 0;
    this.round = 0;
    this.notes = [];
    this.inbox = { c: [], h: [] };
    this.files = { c: [], h: [] };
    this.grants = new Map();
    this.listing = [];
    this.distort = false;
    const text = value => new TextEncoder().encode(value);
    const pattern = (length, seed) => {
      const data = new Uint8Array(length);
      for (let i = 0; i < length; i++) data[i] = (i * 37 + (i >>> 8) + seed) & 255;
      return data;
    };
    this.files.c.push(
      this.item('现场记录.txt', text('现场记录\n工位 03 · 显示与触控正常。\n下一项：复核双向文件复制粘贴。\n')),
      this.item('采样数据.bin', pattern(4 * 128 * 1024 + 1, 73)),
      this.item('空白文件.txt', new Uint8Array(0))
    );
    this.files.h.push(
      this.item('项目说明.txt', text('项目交接\n请核对设备清单与本轮现场记录。\n')),
      this.item('测试数据.bin', pattern(128 * 1024 + 1, 19)),
      this.item('检查表.csv', text('项目,结果\n键盘,通过\n显示,通过\n'))
    );
    // Saved files are prepended to files.h. Never infer consent from list order.
    this.defaultGrant = this.files.h[0].id;
    this.start(mode);
  }

  item(name, bytes, checked = false) {
    return { id: ++this.serial, name, bytes, checked };
  }
  note(message, tone = '') {
    this.message = message;
    this.tone = tone;
    this.notes.unshift(message);
    this.notes.length = Math.min(16, this.notes.length);
  }
  get desktop() { return this.mode === 'desktop'; }
  get ready() { return this.phase === 'ready'; }
  get canCopy() { return this.ready && (!this.desktop || this.permission); }
  get stale() {
    return this.listing.length !== this.grants.size ||
      this.listing.some(entry => this.grants.get(entry.id) !== entry.token);
  }
  start(mode) {
    const draft = this.phase === 'invited' && mode === 'files' ? [...this.grants.keys()] : [this.defaultGrant];
    this.mode = mode === 'desktop' ? 'desktop' : 'files';
    this.round++;
    this.resetSession();
    this.phase = this.desktop ? 'ready' : 'invited';
    this.deadline = this.now() + (this.desktop ? 1800 : 300) * 1000;
    this.attempts = 0;
    this.result = null;
    if (this.desktop) {
      this.note('桌面已连接。主控先申请文件复制粘贴，再由机主允许。');
    } else {
      // Deterministic demonstration code only. Never an actual credential.
      this.code = String(100000 + (524815 + this.round * 14387) % 900000);
      for (const id of draft) this.grants.set(id, ++this.serial);
      this.note('已生成文件邀请。主控提交示例码后，机主可确认本次连接。');
    }
  }
  resetSession() {
    this.code = '';
    this.deadline = this.permissionUntil = 0;
    this.permission = this.distort = false;
    this.job = this.clip = null;
    this.grants.clear();
    this.listing = [];
  }
  stop(reason = '连接已结束。已接收的文件仍可在本页另存。') {
    this.resetSession();
    this.phase = 'closed';
    this.note(reason, 'warn');
  }
  // Recheck deadlines on user actions as well as on ticks in a throttled tab.
  expire() {
    const now = this.now();
    if (this.deadline && now >= this.deadline) {
      this.stop(this.phase === 'invited' ? '文件邀请已过期，请重新邀请。' :
        this.phase === 'review' ? '等待连接审批超时，请重新邀请。' :
        '本轮演示已到期。已收件仍可另存。');
    } else if (this.permissionUntil && now >= this.permissionUntil) {
      this.permissionUntil = 0;
      this.note('机主未及时确认，文件复制粘贴保持关闭。', 'warn');
    } else if (this.job?.until && now >= this.job.until) {
      this.job = null;
      this.note('收件审批超时，未发送文件内容。', 'warn');
    } else if (this.job?.idleLimit && now >= this.job.idleLimit) {
      this.job = null;
      this.note('传输 30 秒没有进展，已清除临时文件。请重新复制。', 'warn');
    } else if (this.clip?.until && now >= this.clip.until) {
      this.clip = null;
      this.note('粘贴副本已到期，请重新复制。', 'warn');
    } else return false;
    return true;
  }
  connect(code) {
    if (this.expire() || this.phase !== 'invited') return;
    if (code.replace(/[ -]/g, '') !== this.code) {
      if (++this.attempts >= 3) this.stop('示例码连续三次不匹配，本轮邀请已失效。');
      else this.note('示例码不匹配，还可以尝试 ' + (3 - this.attempts) + ' 次。', 'warn');
      return;
    }
    this.code = '';
    this.phase = 'review';
    this.deadline = this.now() + 60000;
    this.note('等待机主允许。批准前主控看不到远端清单。');
  }
  decideConnection(allow) {
    if (this.expire() || this.phase !== 'review') return;
    if (!allow) return this.stop('机主拒绝了连接，本轮邀请已结束。');
    this.phase = 'ready';
    this.deadline = this.now() + 1800000;
    this.refresh();
    this.note('已连接。主控可从本机或远端清单复制文件。', 'good');
  }
  requestPermission() {
    if (this.expire() || !this.desktop || !this.ready || this.permission || this.permissionUntil) return;
    this.permissionUntil = this.now() + 60000;
    this.note('等待机主授权。复制后，对端可能在粘贴前读取文件。');
  }
  decidePermission(allow) {
    if (this.expire() || !this.permissionUntil) return;
    this.permissionUntil = 0;
    this.permission = allow;
    this.note(allow ? '双方已授权。复制后对端立即准备文件，准备好再按 Ctrl+V。' :
      '本轮未授权，仍可继续远控。', allow ? 'good' : 'warn');
  }
  revoke() {
    if (!this.desktop || !this.ready) return;
    this.permission = false;
    this.permissionUntil = 0;
    this.clip = this.job = null;
    this.note('已撤销文件授权，取消未完成的传输并清除待粘贴项。', 'warn');
  }
  share(id) {
    if (this.expire() || this.desktop || (!this.ready && this.phase !== 'invited')) return;
    if (!this.files.h.some(f => f.id === id)) return;
    const withdrawing = this.grants.has(id);
    if (withdrawing) this.grants.delete(id);
    else if (this.grants.size < 16) this.grants.set(id, ++this.serial);
    else return this.note('供下载清单已满，请先撤下一个文件。', 'warn');
    if (withdrawing && (this.clip?.file.id === id || this.job?.file.id === id)) {
      this.clip = this.job = null;
      this.note('机主已撤下源文件，停止本次复制。请刷新清单。', 'warn');
    } else this.note((withdrawing ? '已撤下该文件。' : '已加入供下载清单。') +
      (this.ready ? '主控刷新后可看到变动。' : '批准连接后才会共享。'));
  }
  refresh() {
    if (this.expire() || this.desktop || !this.ready || this.job) return;
    const invalidated = this.clip?.from === 'h';
    if (invalidated) this.clip = null;
    this.listing = this.files.h.filter(f => this.grants.has(f.id)).map(f =>
      ({ id: f.id, name: f.name, size: f.bytes.length, token: this.grants.get(f.id) }));
    this.note(invalidated ? '清单已更新，请重新选择远端文件。' : '远端清单已刷新。');
  }
  allowed(ref) {
    return ref.round === this.round && this.canCopy && this.files[ref.from].includes(ref.file) &&
      (this.desktop || ref.from === 'c' || (ref.token && this.grants.get(ref.file.id) === ref.token));
  }
  copy(from, id) {
    if (this.expire() || !this.canCopy || this.job) return;
    const file = this.files[from]?.find(f => f.id === id);
    if (!file) return;
    const ref = { round: this.round, from, to: from === 'c' ? 'h' : 'c', file };
    if (!this.desktop && from === 'h') ref.token = this.listing.find(f => f.id === id)?.token;
    this.clip = null;
    if (!this.allowed(ref)) return this.note('远端文件已变化，请刷新清单后重新复制。', 'warn');
    this.result = null;
    if (this.desktop) this.begin(ref);
    else {
      this.clip = ref;
      this.note('已复制文件引用。到另一栏按 Ctrl+V，粘贴之前不传输内容。');
    }
  }
  paste(to) {
    if (this.expire() || this.job || !this.clip || !this.allowed(this.clip)) return;
    if (this.clip.to !== to) return this.note('请在另一端的目标位置粘贴。', 'warn');
    if (this.desktop) return this.commit(this.clip, this.clip.file.name);
    const ref = this.clip;
    this.clip = null;
    if (this.inbox[to].length >= 16) return this.note('接收端收件箱已满，请先另存或丢弃部分收件。', 'warn');
    if (to === 'h') {
      this.job = { ...ref, phase: 'approval', done: 0, blocks: 0, until: this.now() + 60000 };
      this.note('已提交文件名和大小。机主确认接收前，文件内容保持 0 B。');
    } else this.begin(ref);
  }
  decideUpload(allow) {
    if (this.expire() || this.job?.phase !== 'approval') return;
    const ref = this.job;
    this.job = null;
    if (allow) this.begin(ref);
    else this.note('机主已拒收。未发送文件内容，连接仍可用。', 'warn');
  }
  cancel() {
    if (!this.job && !this.clip) return;
    this.job = this.clip = null;
    this.note('已取消。未提交任何新文件。');
  }
  begin(ref) {
    if (!this.allowed(ref)) return;
    this.job = { ...ref, until: 0, idleLimit: this.now() + 30000, phase: 'stream', blocks: 0, done: 0,
      bytes: new Uint8Array(ref.file.bytes.length) };
    this.note(this.desktop ? '正在准备对端的临时副本，请稍后粘贴。' : '接收端已允许，正在分块复制样本。');
  }

// Pass the scheduled job itself. A callback from an earlier grant or round
  // must never advance a replacement job, even if the source is the same file.
  step(job) {
    if (!job || job !== this.job || this.expire() || job.phase === 'approval') return;
    if (!this.allowed(job)) return this.cancel();
    const src = job.file.bytes;
    if (job.done < src.length) {
      const end = Math.min(src.length, job.done + (this.desktop ? 65536 : 131072));
      job.bytes.set(src.subarray(job.done, end), job.done);
      job.done = end;
      job.idleLimit = this.now() + 30000;
      job.blocks++;
      if (end < src.length) return;
    }
    if (job.phase === 'stream') {
      job.phase = 'checking';
      return;
    }
    if (this.distort) {
      this.distort = false;
      if (job.bytes.length) job.bytes[job.bytes.length - 1] ^= 1;
      else job.bytes = new Uint8Array(1);
    }
    const equal = src.length === job.bytes.length && src.every((byte, i) => byte === job.bytes[i]);
    this.job = null;
    this.result = { from: job.from, to: job.to, equal, size: src.length,
      received: job.bytes.length, blocks: job.blocks };
    if (!equal) return this.note('内容核对失败，已丢弃接收副本。请重新复制源文件。', 'warn');
    if (this.desktop) {
      this.clip = { ...job, until: this.now() + 600000 };
      this.note('准备完成。请在目标设备按 Ctrl+V，临时副本保留 10 分钟。', 'good');
    } else {
      this.inbox[job.to].unshift(this.item(job.file.name, job.bytes, true));
      this.note(job.to === 'h' ? '机主已收件。另存后可单独加入供下载清单。' :
        '主控已收件。另存前只保留在本页收件箱。', 'good');
    }
  }
  nextName(side, name) {
    const exists = candidate => this.files[side].some(f => f.name === candidate);
    if (!exists(name)) return name;
    const at = name.lastIndexOf('.');
    let n = 2, next;
    do {
      next = name.slice(0, at) + ' (' + n++ + ')' + name.slice(at);
    } while (exists(next));
    return next;
  }
  commit(ref, name) {
    if (this.expire() || !this.desktop || !ref || this.clip !== ref || !this.allowed(ref)) return;
    if (this.nextName(ref.to, ref.file.name) !== name) return 'rename';
    this.files[ref.to].unshift(this.item(name, ref.bytes, true));
    this.clip = null;
    this.note('已粘贴到目标设备的模拟文档目录。', 'good');
  }
  save(side, receipt, name) {
    const index = this.inbox[side].indexOf(receipt);
    if (index < 0 || this.nextName(side, receipt.name) !== name) return;
    this.inbox[side].splice(index, 1);
    this.files[side].unshift(this.item(name, receipt.bytes, true));
    this.note('已另存到模拟文档目录。' + (side === 'h' ? '文件仍为私有。' : ''), 'good');
  }
  discard(side, receipt) {
    const index = this.inbox[side].indexOf(receipt);
    if (index < 0) return;
    this.inbox[side].splice(index, 1);
    this.note('已丢弃这份模拟收件。');
  }
}

if (typeof module !== 'undefined') module.exports = FilePair;
