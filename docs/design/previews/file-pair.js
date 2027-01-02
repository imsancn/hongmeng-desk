// SPDX-License-Identifier: AGPL-3.0-only
'use strict';

const byId = id => document.getElementById(id);
const popup = byId('popup');
const route = () => location.hash === '#desktop' ? 'desktop' : 'files';
const sideName = side => side === 'c' ? '主控' : '机主';
const size = n => n.toLocaleString('en-US') + ' B';
const escapeText = value => String(value).replaceAll('&','&amp;').replaceAll('<','&lt;')
  .replaceAll('>','&gt;').replaceAll('"','&quot;');
const icon = type => {
  const paths = {
    c: 'M3 4h18v12H3z M12 16v4m-5 0h10',
    h: 'M4 4h16v12H4z M2 20h20 M9 16l-1 4m7-4 1 4',
    copy: 'M9 9h12v12H9z M5 15H3V3h12v2',
    paste: 'M9 5H5v16h14V5h-4 M9 3h6v4H9z M9 12h6m-6 4h4',
    view: 'M2 12Q12 -3 22 12Q12 27 2 12 M15 12a3 3 0 1 1-6 0a3 3 0 1 1 6 0',
    arrow: 'M3 8h17l-4-4 M21 16H4l4 4',
    check: 'M4 12l5 5L20 6',
    warning: 'M12 7v6m0 4h.01 M22 12a10 10 0 1 1-20 0a10 10 0 1 1 20 0'
  };
  return '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="' + paths[type] + '"/></svg>';
};
const button = (action, label, id = '', cls = '', disabled = false, aria = '') =>
  '<button data-action="' + action + '" data-id="' + id + '" class="' + cls + '"' +
  (disabled ? ' disabled' : '') + (aria ? ' aria-label="' + escapeText(aria) + '" title="' + escapeText(aria) + '"' : '') +
  '>' + label + '</button>';
const control = (action, id = '') => document.querySelector('[data-action="' + action + '"][data-id="' + id + '"]');
const timer = deadline => '<time data-end="' + deadline + '"></time>';
const empty = text => '<p class="empty">' + text + '</p>';
const chip = title => '<span class="chip">' + title + '</span>';
let pair = new FilePair(route());
let active = 'c', target = 'c', selected = null, confirmAction = null, frame;
let draft = pair.code;

function item(f, side, kind) {
  const id = f.id, name = escapeText(f.name);
  const ext = name.split('.').pop();
  const local = kind !== 'listing';
  const info = '<span class="badge ' + ext + '">' + ext.toUpperCase() + '</span>' +
    '<span class="desc"><strong title="' + name + '">' + name + '</strong><small>' +
    size(local ? f.bytes.length : f.size) + (f.checked ? ' · 已核对' : '') + '</small></span>';
  const preview = local ? button('view', icon('view'), id, 'link view', false, '查看 ' + f.name) : '';
  if (kind === 'receipt') return '<div class="file receipt">' + info + '<div class="actions">' + preview +
    button('discard', '丢弃', id, 'link danger', !!pair.job) +
    button('save', '另存为', id, '', !!pair.job) + '</div></div>';
  if (kind === 'grant') {
    const shared = pair.grants.has(id);
    return '<div class="file grant">' + info + preview + button('share', shared ? '撤下' : '加入清单', id,
      shared ? 'link' : '', pair.phase !== 'invited' && !pair.ready, (shared ? '撤下 ' : '加入清单 ') + f.name) + '</div>';
  }
  const disabled = !pair.canCopy || !!pair.job;
  const chosen = selected?.id === id;
  return '<div class="file' + (chosen ? ' selected' : '') + '">' +
    '<button class="pick" data-action="select" data-id="' + id + '" aria-pressed="' + chosen +
    '" aria-keyshortcuts="Control+C"' + (disabled ? ' disabled' : '') + '>' + info + '</button>' +
    preview + button('copy', icon('copy') + '<span>复制</span>', id, 'link copy', disabled, '复制 ' + f.name) + '</div>';
}

function folder(side) {
  const remote = !pair.desktop && side === 'h';
  const files = remote ? pair.listing : pair.files[side];
  const ready = pair.clip?.to === side;
  const refresh = remote ? button('refresh', pair.stale ? '有更新 · 刷新' : '刷新', '', 'link', !!pair.job) : '';
  const title = remote ? '远端清单' : pair.desktop ? '文档' : '本机文件';
  return '<section class="folder' + (ready ? ' destination' : '') + '" tabindex="0" data-folder="' +
    side + '" aria-label="' + title + '"><div class="section-head"><h3>' + title + '</h3><div class="actions">' +
    refresh + button('paste', icon('paste') + '粘贴', side, ready ? 'primary' : '', !ready) + '</div></div>' +
    (files.map(f => item(f, side, remote ? 'listing' : 'file')).join('') || empty('机主还没有公开文件')) + '</section>';
}
function receipts(side) {
  const items = pair.inbox[side];
  if (!items.length && (pair.desktop || !pair.ready)) return '';
  return '<section class="receipts"><div class="section-head"><h3>私有收件箱 · ' + items.length + '</h3>' +
    '<small>仅本端可见</small></div>' +
    (items.map(f => item(f, side, 'receipt')).join('') || empty('接收后可在这里另存')) + '</section>';
}
function review(title, body, controls) {
  return '<div class="review"><h3>' + title + '</h3><p>' + body + '</p><div class="actions">' + controls + '</div></div>';
}
function fileController() {
  if (pair.ready) return folder('c') + folder('h');
  if (pair.phase === 'closed') return empty('请等待机主发起新邀请。');
  if (pair.phase === 'review') return review('等待机主确认', '机主批准前，主控无法浏览清单或发送文件。',
    button('withdraw', '撤回请求'));
  return '<div class="entry"><h3>连接到开鸿工作站</h3><p>已填入机主端的示例码。仅在本页模拟，请勿输入真实连接码。</p>' +
    '<label for="code">文件连接码</label><div class="code-box"><input id="code" type="text" inputmode="numeric" ' +
    'autocomplete="off" maxlength="7" value="' + escapeText(draft) + '">' + button('fill','填入示例码','','link') + '</div>' +
    button('connect','请求文件连接','','primary') + '</div>';
}
function fileHost() {
  if (pair.phase === 'closed') return review('本轮邀请已结束', '新邀请会重置供下载清单，只预选示例说明文件。',
    button('new','重新邀请','','primary'));
  let html = '';
  if (pair.phase === 'invited') {
    html = '<div class="invite"><div><small>本轮示例码</small><b>' + pair.code.slice(0,3) + ' ' +
      pair.code.slice(3) + '</b></div>' + button('new','换一组','','link') + '</div>';
  } else if (pair.phase === 'review') {
    html = review('允许主控连接？','允许后，对方可以下载清单中的文件。接收上传仍需逐件确认。',
      button('deny','拒绝','','danger') + button('allow','允许连接','','primary'));
  }
  if (pair.job?.phase === 'approval') {
    const f = pair.job.file;
    html += review('接收主控发来的文件？', escapeText(f.name) + ' · ' + size(f.bytes.length) +
      '<br>接收到本机私有收件箱，暂不公开。', button('deny-file','拒收','','danger') +
      button('allow-file','接收到收件箱','','primary'));
  }
  return html + '<section><div class="section-head"><h3>机主文件</h3>' +
    chip('已公开 ' + pair.grants.size + ' 项') + '</div>' +
    pair.files.h.map(f => item(f, 'h', 'grant')).join('') + '</section>';
}
function desktopPanel(side) {
  let html = '';
  if (!pair.ready) return side === 'c' ? review('远控已结束', '重新连接后需要双方再次授权。',
    button('new','模拟重新连接','','primary')) : empty('等待主控连接。');
  if (!pair.permission) {
    if (side === 'c') html = pair.permissionUntil ?
      review('等待机主允许','远控仍可继续。', button('revoke','撤回申请')) :
      review('开启本轮文件复制粘贴？','开启后，另一端可能在粘贴前就读取复制的文件。',
        button('request','本机同意并申请','','primary'));
    else if (pair.permissionUntil) html = review('允许双向文件复制粘贴？', '远端复制的文件会提前暂存到本机。仅本次连接有效。',
      button('reject-permission','拒绝','','danger') + button('permit','仅本次允许','','primary'));
    else html = empty('文件复制粘贴已关闭。等待主控申请。');
  }
  return html + folder(side);
}
function device(side) {
  const controller = side === 'c';
  const header = '<div class="device-head">' + icon(side) + '<h2>' + sideName(side) + '端</h2>' +
    '<small>' + (controller ? '本机' : '开鸿工作站') + '</small>' +
    (pair.desktop && pair.permission ? button('revoke','关闭授权',side,'link') : '') + '</div>';
  return header + (pair.desktop ? desktopPanel(side) : controller ? fileController() : fileHost()) +
    receipts(side);
}

function status() {
  const job = pair.job, ref = job || pair.clip, result = pair.result;
  const deadline = job?.until || pair.permissionUntil || pair.clip?.until || pair.deadline;
  const label = { invited: '邀请有效', review: '等待批准', ready: '已连接', closed: '已断开' }[pair.phase];
  const ends = job?.until || pair.permissionUntil ? '审批剩余' : pair.clip?.until ? '粘贴剩余' : '';
  byId('session').innerHTML = '<span class="state' + (pair.ready ? ' online' : '') + '">' + label + '</span>' +
    (deadline ? '<span>' + ends + timer(deadline) + '</span>' + button('stop', pair.phase === 'invited' ? '撤销邀请' : '断开','','danger') : '');
  const heading = ref ? sideName(ref.from) + ' → ' + sideName(ref.to) + ' · ' + escapeText(ref.file.name) :
    pair.desktop ? '远控桌面 · 开鸿设备之间' : '独立文件连接';
  const shortcut = ref && !job ? '<kbd>Ctrl + V</kbd>' : pair.canCopy && !ref ?
    '<span class="keys"><kbd>Ctrl + C</kbd> → <kbd>Ctrl + V</kbd></span>' : '';
  const task = byId('task');
  task.className = pair.tone;
  task.innerHTML = '<div class="task-row">' + icon(pair.tone === 'warn' ? 'warning' : pair.tone ? 'check' : 'arrow') +
    '<div class="grow"><h3>' + heading + '</h3><p>' + escapeText(pair.message) + '</p></div>' +
    '<div class="actions">' + shortcut + (ref ? button('cancel', job ? '取消任务' : '取消复制') : '') + '</div></div>' +
    (job ? '<div class="meter"><progress aria-label="样本复制进度"></progress><small id="bytes"></small></div>' : '') +
    (result ? '<p class="result">上次核对　' + sideName(result.from) + ' → ' + sideName(result.to) +
      '　' + (result.equal ? '逐字节一致' : '内容不一致') + '　源 ' + size(result.size) +
      ' · 接收 ' + size(result.received) + ' · ' + result.blocks + ' 个数据块</p>' : '');
  byId('events').innerHTML = pair.notes.map(note => '<li>' + escapeText(note) + '</li>').join('');
  byId('distort').checked = pair.distort;
  byId('distort').disabled = !!job;
  byId('announce').textContent = pair.message;
  tickClock();
  if (job) meter(job);
}
function meter(job) {
  const progress = document.querySelector('progress');
  if (!progress) return;
  const total = job.file.bytes.length;
  progress.max = total || 1;
  progress.value = total ? job.done : Number(job.phase === 'checking');
  byId('bytes').textContent = (job.phase === 'approval' ? '等待审批 · ' :
    job.phase === 'checking' ? '正在核对 · ' : '') + size(job.done) + ' / ' + size(total);
}
function tickClock() {
  for (const time of document.querySelectorAll('time[data-end]')) {
    const seconds = Math.max(0, Math.ceil((Number(time.dataset.end) - pair.now()) / 1000));
    time.textContent = Math.floor(seconds / 60) + ':' + String(seconds % 60).padStart(2,'0');
  }
}
function displaySide(side) {
  active = side;
  for (const key of ['c','h']) {
    byId(key).classList.toggle('hidden-small', key !== side);
    control('tab',key).setAttribute('aria-pressed', key === side);
  }
}
function focusFolder(side) {
  target = side;
  displaySide(pair.desktop ? side : 'c');
  const folder = document.querySelector('[data-folder="' + side + '"]');
  folder?.focus({ preventScroll:true });
  folder?.scrollIntoView({ block:'nearest' });
}
function render() {
  if (!pair.canCopy || pair.job) selected = null;
  const focused = document.activeElement?.dataset;
  control('mode','desktop').setAttribute('aria-pressed', pair.desktop);
  control('mode','files').setAttribute('aria-pressed', !pair.desktop);
  document.querySelector('.bar a').href = 'file-transfer.html#' + (pair.desktop ? 'desktop' : 'client');
  for (const side of ['c','h']) byId(side).innerHTML = device(side);
  displaySide(active);
  status();
  if (focused?.action && !popup.open) control(focused.action, focused.id)?.focus({ preventScroll:true });
}
function run(job) {
  if (!job || job.phase === 'approval') return;
  const owner = pair;
  const advance = () => {
    if (owner !== pair || job !== owner.job) return;
    owner.step(job);
    if (owner.job) {
      meter(job);
      frame = setTimeout(advance, 300);
    } else {
      selected = null;
      displaySide(pair.desktop && pair.clip ? pair.clip.to : job.to);
      render();
      if (pair.clip) focusFolder(pair.clip.to);
      else if (pair.result?.equal) byId(job.to).querySelector('.receipts')?.scrollIntoView({block:'nearest'});
      else byId('task').scrollIntoView({block:'nearest'});
    }
  };
  clearTimeout(frame);
  frame = setTimeout(advance, 400);
}
function modal(title, body, action, onAccept, danger = false) {
  confirmAction = onAccept;
  popup.innerHTML = '<h2 id="title">' + title + '</h2>' + body + '<div class="actions">' +
    button('dismiss', action ? '返回' : '关闭') + (action ? button('confirm', action,'',danger ? 'danger' : 'primary') : '') + '</div>';
  popup.showModal();
}
function find(id) {
  for (const side of ['c','h']) {
    const file = [...pair.files[side],...pair.inbox[side]].find(f => f.id === id);
    if (file) return {side,file};
  }
}
function preview(file) {
  const bytes = file.bytes;
  const binary = file.name.endsWith('.bin');
  const content = binary ? [...bytes.slice(0,48)].map(n => n.toString(16).padStart(2,'0')).join(' ') :
    new TextDecoder().decode(bytes);
  modal(escapeText(file.name), '<p>' + size(bytes.length) + (file.checked ? ' · 接收时逐字节核对一致' : ' · 内置样本') +
    '</p><pre>' + (escapeText(content) || '空文件') + '</pre><p>' +
    (binary ? '十六进制预览，仅显示前 48 字节。' : '文本预览 · UTF-8') + '</p>');
}

function acceptCopy(side) {
  const pending = pair.clip;
  if (pair.paste(side) === 'rename') {
    const name = pair.nextName(side, pending.file.name);
    modal('目标已有同名文件', '<p>保留原件，将副本粘贴为「' + escapeText(name) + '」。</p>',
      '保留两份', () => pair.commit(pending, name));
    return;
  }
  if (pair.job?.phase === 'approval') active = 'h';
  else if (pair.job) active = 'c';
  if (pair.clip !== pending) selected = null;
}
function save(id) {
  const {file,side} = find(id);
  const name = pair.nextName(side, file.name);
  modal('另存到' + sideName(side) + '端', '<p>' +
    (name !== file.name ? '文档目录已有同名文件，保留原件。' : '') +
    '副本仅保留在本页，刷新后清空。</p><pre>文档 / ' + escapeText(name) + '</pre>',
    '确认另存', () => pair.save(side,file,name));
}
function changeMode(mode) {
  if (mode === pair.mode) return;
  const change = () => {
    pair.start(mode);
    active = target = 'c';
    selected = null;
    draft = pair.code;
    history.replaceState(null,'','#' + mode);
  };
  modal('切换到' + (mode === 'desktop' ? '远控桌面' : '文件窗口') + '？',
    '<p>本轮邀请、连接和临时复制项会清除。两端已另存的文件和私有收件仍保留在本页。新连接需要重新授权。</p>',
    '结束本轮并切换', change, true);
}
function onDeadline() {
  if (!pair.expire()) return false;
  popup.close();
  confirmAction = selected = null;
  draft = pair.code;
  render();
  return true;
}
function perform(action, id) {
  if (onDeadline()) return;
  const before = pair.job;
  const number = Number(id);
  let focus;
  switch (action) {
    case 'mode': return changeMode(id);
    case 'reset':
      return modal('重置本页演练？', '<p>清空两端的演示收件、已另存副本和操作记录。</p>', '重置', () => {
        pair = new FilePair(pair.mode);
        active = target = 'c';
        selected = null;
        draft = pair.code;
      }, true);
    case 'tab': displaySide(id); return;
    case 'fill': draft = pair.code; byId('code').value = draft; byId('code').focus(); return;
    case 'connect':
      pair.connect(draft);
      if (pair.phase !== 'invited') draft = '';
      if (pair.phase === 'review') { active = 'h'; focus = 'allow'; }
      break;
    case 'new': pair.start(pair.mode); draft = pair.code; selected = null; active = 'c'; break;
    case 'allow': pair.decideConnection(true); active = 'c'; break;
    case 'deny': pair.decideConnection(false); break;
    case 'withdraw': pair.stop('已撤回申请，本轮邀请失效。'); break;
    case 'stop':
      return modal(pair.phase === 'invited' ? '撤销文件邀请？' : '断开本轮连接？',
        '<p>未完成的传输将取消。本页已接收的文件可继续另存。</p>', '确认结束', () => {
          pair.stop(); draft = ''; selected = null; active = pair.desktop ? 'c' : 'h';
        }, true);
    case 'request': pair.requestPermission(); active = 'h'; focus = 'permit'; break;
    case 'permit': pair.decidePermission(true); active = 'c'; break;
    case 'reject-permission': pair.decidePermission(false); active = 'c'; break;
    case 'revoke': pair.revoke(); active = 'c'; break;
    case 'view': return preview(find(number).file);
    case 'share': pair.share(number); selected = null; break;
    case 'refresh': pair.refresh(); selected = null; break;
    case 'select': {
      selected = { id:number, from:find(number).side };
      target = selected.from;
      break;
    }
    case 'copy': {
      const from = find(number).side;
      selected = { id:number, from };
      pair.copy(from, number);
      break;
    }
    case 'paste': acceptCopy(id); if (pair.job?.phase === 'approval') focus = 'allow-file'; break;
    case 'allow-file': pair.decideUpload(true); break;
    case 'deny-file': pair.decideUpload(false); active = 'c'; break;
    case 'cancel': pair.cancel(); selected = null; active = 'c'; break;
    case 'save': return save(number);
    case 'discard': {
      const {side,file} = find(number);
      return modal('丢弃这份收件？', '<p>本次只丢弃「' + escapeText(file.name) + '」这份收件。</p>',
        '丢弃', () => pair.discard(side,file), true);
    }
    case 'dismiss': popup.close(); confirmAction = null; return;
    case 'confirm': {
      const accept = confirmAction;
      popup.close();
      confirmAction = null;
      accept?.();
      break;
    }
    default: return;
  }
  if (popup.open) return;
  render();
  if (pair.job && pair.job !== before) run(pair.job);
  if (action === 'select') control('select',id)?.focus({preventScroll:true});
  else if (action === 'copy' && pair.clip) focusFolder(pair.clip.to);
  else if (focus) {
    // Keep approval explicit. Move focus to the panel, never the approve button.
    const panel = control(focus)?.closest('.review');
    if (panel) {
      panel.tabIndex = -1;
      panel.focus({preventScroll:true});
      panel.scrollIntoView({block:'nearest'});
    }
  } else if (pair.job || action === 'cancel' || pair.tone === 'warn') {
    byId('task').scrollIntoView({block:'nearest'});
  }
}

document.addEventListener('click', event => {
  const button = event.target.closest('button[data-action]');
  if (button && !button.disabled) perform(button.dataset.action,button.dataset.id);
  else {
    const folder = event.target.closest('[data-folder]');
    if (folder) folder.focus({preventScroll:true});
  }
});
document.addEventListener('focusin', event => {
  const device = event.target.closest('.device');
  if (device) displaySide(device.id);
  const folder = event.target.closest('[data-folder]');
  if (folder) target = folder.dataset.folder;
});
document.addEventListener('input', event => {
  if (event.target.id === 'code') draft = event.target.value;
  if (event.target.id === 'distort') pair.distort = event.target.checked;
});
document.addEventListener('keydown', event => {
  if (popup.open || event.isComposing) return;
  if (event.key === 'Enter' && event.target.id === 'code' && !event.repeat) {
    event.preventDefault(); perform('connect'); return;
  }
  if (event.target.closest('input, textarea, [contenteditable]') || window.getSelection()?.toString()) return;
  if (event.key === 'Escape' && pair.clip) {
    event.preventDefault(); perform('cancel'); return;
  }
  if (!pair.canCopy || !(event.ctrlKey || event.metaKey) || event.altKey || event.shiftKey) return;
  const key = event.key.toLowerCase();
  if (!event.target.closest('[data-folder]') && event.target !== document.body) return;
  if (key === 'v' && (pair.clip || pair.job)) {
    event.preventDefault();
    if (!event.repeat && !pair.job) perform('paste',target);
  } else if (key === 'c') {
    const id = event.target.closest('[data-action="select"],[data-action="copy"]')?.dataset.id ||
      (selected?.from === target && selected.id);
    if (!id) return;
    event.preventDefault();
    if (!event.repeat && !pair.job) perform('copy',id);
  }
});
popup.addEventListener('cancel', () => { confirmAction = null; });
window.addEventListener('hashchange', () => {
  const next = route();
  history.replaceState(null,'','#' + pair.mode);
  if (!popup.open) changeMode(next);
});
setInterval(() => { if (!onDeadline()) tickClock(); }, 500);
render();
