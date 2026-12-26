'use strict';
const S = {
  auth: null,
  user: '', root: '', wallpaper: 'builtin:blue',
  wins: [],
  zTop: 10,
  seq: 0,
  top: null,
  clip: null,
};
function $(id) { return document.getElementById(id); }
function clamp(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }
function qs(s) { return encodeURIComponent(s); }
function joinp(d, n) { return d ? d + '/' + n : n; }
// 全部走同源 fetch：同源请求自动带 cookie，前端不碰 cookie， 登录态只认状态码（401 是唯一权威信号）。
function jreq(method, url, body, ctype) {
  const opt = { method: method, headers: {} };
  if (body !== undefined) {
    opt.headers['Content-Type'] = ctype || 'application/json';
    opt.body = (typeof body === 'string' || body instanceof Blob) ? body : JSON.stringify(body);
  }
  return fetch(url, opt).then(function (r) {
    return r.json().catch(function () { return null; }).then(function (d) {
      if (!r.ok) {
        const out = {
          ok: false,
          why: (d && d.why) ? d.why : '后端返回 HTTP ' + r.status + '（未给出原因）',
        };
        if (d && d.auth) out.auth = d.auth;
        return out;
      }
      return d === null ? { ok: true } : d;
    });
  }, function (e) {
    return { ok: false, why: '请求发不出去（后端无响应）：' + e };
  });
}
// 1024 进制，单位名写准（KiB/MiB/GiB，不是 KB/MB）：用十进制读数会让人误估共享数据的大小。
function fmtSize(b) {
  const U = ['B', 'KiB', 'MiB', 'GiB', 'TiB', 'PiB'];
  let v = Number(b) || 0, i = 0;
  while (v >= 1024 && i < U.length - 1) { v /= 1024; i += 1; }
  return (i === 0 ? String(v) : v.toFixed(2)) + ' ' + U[i];
}
// 后端的 m 是"秒"，JS 的 Date 要毫秒：不乘 1000 会显示成 1970 年。
function fmtTime(m) {
  return new Date((Number(m) || 0) * 1000).toLocaleString('zh-CN', { hour12: false });
}
const BUILTIN = {
  blue: 'linear-gradient(150deg,#1b3a6b,#2f6fb0 55%,#58a7e0)',
  dark: 'linear-gradient(150deg,#141821,#2a3140 55%,#3d4553)',
  green: 'linear-gradient(150deg,#12372a,#276b4a 55%,#4c9a6a)',
  teal: 'linear-gradient(150deg,#0f2f33,#1f5f63 55%,#3f9a98)',
  purple: 'linear-gradient(150deg,#221b32,#453764 55%,#6f5a95)',
};
const FALLBACK_WALL = 'linear-gradient(150deg,#20262f,#3a4553 55%,#59636f)';
const BUILTIN_NAME = { blue: '蓝色', dark: '深色', green: '绿色', teal: '青绿', purple: '紫灰' };
function wallpaperCSS(v) {
  if (!v) return FALLBACK_WALL;
  if (v.indexOf('builtin:') === 0) return BUILTIN[v.slice(8)] || FALLBACK_WALL;
  const d = v.slice(2);
  return 'url("/api/get?d=' + qs(d) + '") center/cover no-repeat';
}
// 壁纸元素在桌面最底层（z-index 1），窗口层在它上面独立滚动，所以壁纸不随窗口动。
function applyWallpaper(v) {
  S.wallpaper = v;
  $('wall').style.background = wallpaperCSS(v);
}
function area() { return $('windows'); }
function place(w) {
  w.el.style.left = w.x + 'px';
  w.el.style.top = w.y + 'px';
  w.el.style.width = w.w + 'px';
  w.el.style.height = w.h + 'px';
}
function wbtn(label, tip, fn) {
  const b = document.createElement('button');
  b.className = 'wbtn' + (label === '✕' ? ' close' : '');
  b.textContent = label;
  b.title = tip;
  b.setAttribute('aria-label', tip);
  b.addEventListener('click', fn);
  return b;
}
function focusWin(w) {
  S.zTop += 1;
  w.el.style.zIndex = String(S.zTop);
  S.top = w;
  for (const o of S.wins) {
    o.el.classList.toggle('active', o === w);
    o.tab.classList.toggle('active', o === w && !w.min);
    o.tab.classList.toggle('mini', o.min);
  }
}
function topmostVisible(except) {
  let best = null;
  for (const o of S.wins) {
    if (o.min || o === except) continue;
    if (!best || Number(o.el.style.zIndex || 0) > Number(best.el.style.zIndex || 0)) best = o;
  }
  return best;
}
function makeWin(title, body, w0, h0) {
  const a = area();
  const w = {
    id: ++S.seq, title: title, min: false, max: false, prev: null,
    w: Math.min(w0, a.clientWidth), h: Math.min(h0, a.clientHeight),
    x: 16 + (S.seq % 6) * 24, y: 16 + (S.seq % 6) * 24,
  };
  const el = document.createElement('div');
  el.className = 'win';
  w.el = el;
  const bar = document.createElement('div'); bar.className = 'wbar';
  const nm = document.createElement('span'); nm.className = 'wname'; nm.textContent = title;
  const btns = document.createElement('div'); btns.className = 'wbtns';
  btns.appendChild(wbtn('—', '最小化', function () { minimize(w); }));
  btns.appendChild(wbtn('□', '最大化 / 还原', function () { w.max ? restore(w) : maximize(w); }));
  btns.appendChild(wbtn('✕', '关闭', function () { closeWin(w); }));
  bar.appendChild(nm); bar.appendChild(btns);
  el.appendChild(bar); el.appendChild(body);
  a.appendChild(el);
  place(w);
  el.addEventListener('pointerdown', function () { focusWin(w); });
  bar.addEventListener('dblclick', function (e) {
    if (e.target.closest('.wbtn')) return;
    w.max ? restore(w) : maximize(w);
  });
  bar.addEventListener('pointerdown', function (e) { startDrag(w, bar, e); });
  const tab = document.createElement('button');
  tab.className = 'task'; tab.textContent = title;
  tab.title = title;
  tab.addEventListener('click', function () {
    if (w.min) { w.min = false; w.el.classList.remove('min'); focusWin(w); }
    else if (w.el.classList.contains('active')) minimize(w);
    else focusWin(w);
  });
  $('tasks').appendChild(tab);
  w.tab = tab;
  S.wins.push(w);
  focusWin(w);
  return w;
}
function startDrag(w, bar, e) {
  if (e.button !== 0) return;
  if (e.target.closest('.wbtn')) return;
  if (w.max) restore(w);
  const sx = e.clientX - w.x, sy = e.clientY - w.y;
  bar.setPointerCapture(e.pointerId);
  function mv(e2) {
    const a = area();
    w.x = clamp(e2.clientX - sx, 0, Math.max(0, a.clientWidth - w.w));
    w.y = clamp(e2.clientY - sy, 0, Math.max(0, a.clientHeight - w.h));
    place(w);
  }
  function up() {
    bar.removeEventListener('pointermove', mv);
    bar.removeEventListener('pointerup', up);
  }
  bar.addEventListener('pointermove', mv);
  bar.addEventListener('pointerup', up);
}
function maximize(w) {
  w.prev = { x: w.x, y: w.y, w: w.w, h: w.h };
  w.max = true;
  w.el.classList.add('max');
}
function restore(w) {
  w.max = false;
  w.el.classList.remove('max');
  const p = w.prev || { x: 16, y: 16, w: 760, h: 500 };
  w.x = p.x; w.y = p.y; w.w = p.w; w.h = p.h;
  place(w);
}
function minimize(w) {
  w.min = true;
  w.el.classList.add('min');
  w.tab.classList.remove('active');
  w.tab.classList.add('mini');
  const next = topmostVisible(w);
  if (next) focusWin(next); else S.top = null;
}
function closeWin(w) {
  w.el.remove(); w.tab.remove();
  const i = S.wins.indexOf(w);
  if (i >= 0) S.wins.splice(i, 1);
  if (S.top === w) {
    S.top = null;
    const next = topmostVisible(w);
    if (next) focusWin(next);
  }
}
function closeAll() {
  for (const w of S.wins.slice()) closeWin(w);
  S.zTop = 10; S.seq = 0; S.top = null;
}
function setStatus(w, text, fail) {
  w.stat.textContent = text;
  w.stat.classList.toggle('err', !!fail);
}
// 窗口内的确认条。不用原生 confirm：原生弹窗不受窗口样式约束、抢走整页焦点， 也放不下"共享目录里的数据会被删除，不可恢复"这种必须让人看清的文案。
function askBar(w, opt) {
  return new Promise(function (resolve) {
    const bar = w.bar;
    bar.el.hidden = false;
    bar.text.textContent = opt.text;
    bar.ok.textContent = opt.okLabel;
    const wantInput = opt.input !== undefined;
    bar.input.hidden = !wantInput;
    bar.input.value = wantInput ? opt.input : '';
    const cleanup = function () {
      bar.el.hidden = true;
      bar.ok.onclick = null; bar.cancel.onclick = null; bar.input.onkeydown = null;
    };
    bar.ok.onclick = function () {
      const v = wantInput ? bar.input.value.trim() : undefined;
      cleanup(); resolve({ ok: true, v: v });
    };
    bar.cancel.onclick = function () { cleanup(); resolve({ ok: false, v: '' }); };
    bar.input.onkeydown = function (e) {
      if (e.key === 'Enter') { e.preventDefault(); bar.ok.onclick(); }
      if (e.key === 'Escape') { e.preventDefault(); bar.cancel.onclick(); }
    };
    if (wantInput) bar.input.focus(); else bar.ok.focus();
  });
}
function makeBar() {
  const el = document.createElement('div'); el.className = 'pbar'; el.hidden = true;
  const text = document.createElement('span'); text.className = 'ptext';
  const input = document.createElement('input'); input.hidden = true;
  const ok = document.createElement('button'); ok.className = 'pok';
  const cancel = document.createElement('button'); cancel.className = 'pcancel'; cancel.textContent = '取消';
  el.append(text, input, ok, cancel);
  return { el: el, text: text, input: input, ok: ok, cancel: cancel };
}
function fbtn(label, tip) {
  const b = document.createElement('button');
  b.className = 'fbtn'; b.textContent = label; b.title = tip;
  return b;
}
const TEXT_EXT = new Set(['txt', 'md', 'csv', 'log', 'json', 'ini', 'conf', 'yaml', 'yml',
  'toml', 'c', 'cpp', 'h', 'hpp', 'js', 'ts', 'sh', 'py', 'rs', 'sql', 'xml', 'html', 'css']);
const IMG_EXT = new Set(['png', 'jpg', 'jpeg', 'gif', 'bmp', 'webp', 'svg', 'avif', 'ico', 'tif', 'tiff']);
function extOf(n) {
  const i = n.lastIndexOf('.');
  return i < 0 ? '' : n.slice(i + 1).toLowerCase();
}
function openBrowser(dir) {
  const body = document.createElement('div'); body.className = 'fb';
  const tbar = document.createElement('div'); tbar.className = 'fbar';
  const up = fbtn('⬅ 上一级', '回到上一级目录');
  const reload = fbtn('刷新', '重新读取当前目录');
  const upload = fbtn('上传', '选一个或多个文件上传到当前目录');
  const mkdirB = fbtn('新建文件夹', '在当前目录建文件夹');
  const dlB = fbtn('下载', '下载选中的项（目录会打包成 tar）');
  const renB = fbtn('重命名', '重命名选中的条目');
  const delB = fbtn('删除', '删除选中的条目（不可恢复）');
  const sortSel = document.createElement('select');
  sortSel.className = 'fsort'; sortSel.title = '排序方式';
  [['n+', '名称 ↑'], ['n-', '名称 ↓'], ['s+', '大小 ↑'], ['s-', '大小 ↓'],
   ['m+', '时间 ↑'], ['m-', '时间 ↓']].forEach(function (o) {
    const op = document.createElement('option');
    op.value = o[0]; op.textContent = o[1];
    sortSel.appendChild(op);
  });
  const fileInp = document.createElement('input');
  fileInp.type = 'file'; fileInp.multiple = true; fileInp.hidden = true;
  const crumbs = document.createElement('div'); crumbs.className = 'crumbs';
  const list = document.createElement('div'); list.className = 'list';
  const table = document.createElement('table'); table.className = 'files';
  const thead = document.createElement('thead');
  const htr = document.createElement('tr');
  ['名称', '大小', '修改时间'].forEach(function (h) {
    const th = document.createElement('th'); th.textContent = h; htr.appendChild(th);
  });
  thead.appendChild(htr);
  const tbody = document.createElement('tbody');
  table.append(thead, tbody);
  list.appendChild(table);
  const bar = makeBar();
  const stat = document.createElement('div'); stat.className = 'stat';
  body.append(tbar, crumbs, list, bar.el, stat);
  const w = makeWin('文档管理', body, 820, 500);
  w.dir = dir; w.parent = null; w.sel = null; w.selDir = false;
  w.sort = { k: 'n', asc: true };
  w.entries = [];
  w.crumbs = crumbs; w.tbody = tbody; w.stat = stat; w.bar = bar;
  w.up = up; w.dlB = dlB; w.renB = renB; w.delB = delB;
  tbar.append(up, reload, upload, mkdirB, dlB, renB, delB, sortSel);
  up.addEventListener('click', function () { if (w.parent) browse(w, w.parent); });
  reload.addEventListener('click', function () { browse(w, w.dir); });
  upload.addEventListener('click', function () { fileInp.click(); });
  fileInp.addEventListener('change', function () {
    const fs = Array.from(fileInp.files);
    fileInp.value = '';
    if (fs.length) uploadFiles(w, fs);
  });
  mkdirB.addEventListener('click', function () { newFolder(w); });
  dlB.addEventListener('click', function () { downloadSel(w); });
  renB.addEventListener('click', function () { renameSel(w); });
  delB.addEventListener('click', function () { deleteSel(w); });
  sortSel.addEventListener('change', function () {
    w.sort = { k: sortSel.value[0], asc: sortSel.value[1] === '+' };
    renderList(w);
  });
  list.addEventListener('contextmenu', function (ev) {
    ev.preventDefault();
    ev.stopPropagation();
    openFileMenu(w, null, ev.clientX, ev.clientY);
  });
  syncSel(w);
  browse(w, dir);
  return w;
}
function syncSel(w) {
  const has = !!w.sel;
  w.dlB.disabled = !has;
  w.renB.disabled = !has;
  w.delB.disabled = !has;
}
function entryOf(w) {
  for (const e of w.entries) if (e.n === w.sel) return e;
  return null;
}
function markSel(w) {
  for (const tr of w.tbody.children) tr.classList.toggle('sel', tr.dataset.n === w.sel);
}
// 读目录。返回 promise，调用方（上传后）能等它刷完再写总结。
function browse(w, dir) {
  w.sel = null; syncSel(w);
  setStatus(w, '加载中…');
  return jreq('GET', '/api/ls?d=' + qs(dir)).then(function (r) {
    if (!r.ok) {
      setStatus(w, r.why, true);
      return;
    }
    w.dir = r.d === undefined ? dir : r.d;
    w.parent = r.parent;
    w.entries = r.entries || [];
    renderCrumbs(w, w.dir);
    renderList(w);
    setStatus(w, '共 ' + w.entries.length + ' 项（' + (w.dir ? w.dir : '共享根') + '）');
  });
}
// 面包屑从共享根开始，每一格都点得回去（后端给 parent，前端只按 / 切路径）。
function renderCrumbs(w, d) {
  const c = w.crumbs;
  c.textContent = '';
  const parts = d ? d.split('/') : [];
  const makeCrumb = function (label, target, isCur) {
    const b = document.createElement('button');
    b.className = 'cbtn' + (isCur ? ' cur' : '');
    b.textContent = label;
    if (!isCur) b.addEventListener('click', function () { browse(w, target); });
    return b;
  };
  c.appendChild(makeCrumb('共享根', '', parts.length === 0));
  let acc = '';
  parts.forEach(function (p, i) {
    const sep = document.createElement('span'); sep.className = 'csep'; sep.textContent = '›';
    acc = acc ? acc + '/' + p : p;
    c.appendChild(sep);
    c.appendChild(makeCrumb(p, acc, i === parts.length - 1));
  });
  w.up.disabled = !w.parent;
}
function renderList(w) {
  const tb = w.tbody;
  tb.textContent = '';
  if (w.entries.length === 0) {
    const tr = document.createElement('tr');
    const td = document.createElement('td');
    td.colSpan = 3; td.className = 'empty'; td.textContent = '（空）';
    tr.appendChild(td);
    tb.appendChild(tr);
    return;
  }
  const s = w.sort;
  const dirs = w.entries.filter(function (e) { return e.d; });
  const files = w.entries.filter(function (e) { return !e.d; });
  const cmp = function (a, b) {
    if (s.k === 'n') {
      const r = String(a.n).localeCompare(String(b.n), 'zh-CN');
      return s.asc ? r : -r;
    }
    const av = s.k === 's' ? (Number(a.s) || 0) : (Number(a.m) || 0);
    const bv = s.k === 's' ? (Number(b.s) || 0) : (Number(b.m) || 0);
    return s.asc ? av - bv : bv - av;
  };
  dirs.sort(cmp); files.sort(cmp);
  dirs.concat(files).forEach(function (e) {
    const tr = document.createElement('tr');
    tr.className = e.d ? 'dir' : 'file';
    tr.dataset.n = e.n;
    if (isCut(w.dir, e.n)) tr.classList.add('cut');
    const t1 = document.createElement('td'); t1.className = 'name'; t1.textContent = e.n;
    const t2 = document.createElement('td'); t2.className = 'sz';
    t2.textContent = e.d ? '—' : fmtSize(e.s);
    const t3 = document.createElement('td'); t3.className = 'tm'; t3.textContent = fmtTime(e.m);
    tr.append(t1, t2, t3);
    tr.addEventListener('click', function () { w.sel = e.n; w.selDir = !!e.d; syncSel(w); markSel(w); });
    tr.addEventListener('dblclick', function () {
      if (e.d) browse(w, joinp(w.dir, e.n));
      else openPreview(w, e);
    });
    tr.addEventListener('contextmenu', function (ev) {
      ev.preventDefault();
      ev.stopPropagation();
      openFileMenu(w, e, ev.clientX, ev.clientY);
    });
    tb.appendChild(tr);
  });
}
// 触发下载。工具栏的按钮和右键菜单都走这里，两条路不会各说各话。
function startDownload(w, ent) {
  if (!ent) { setStatus(w, '先选中一项再下载', true); return; }
  if (ent.d) {
    downloadTar(joinp(w.dir, ent.n));
    setStatus(w, '已触发打包下载：' + ent.n + '.tar');
  } else {
    download(joinp(w.dir, ent.n));
    setStatus(w, '已触发下载：' + ent.n);
  }
}
function downloadSel(w) {
  startDownload(w, entryOf(w));
}
const FILE_MENU = [
  { id: 'copy', label: '复制', tip: '复制这一条（之后在目标目录里粘贴）' },
  { id: 'cut', label: '剪切', tip: '剪切这一条（之后在目标目录里粘贴）' },
  { id: 'paste', label: '粘贴', tip: '把剪贴板里的内容放进这一层' },
  { id: 'sep' },
  { id: 'download', label: '下载', tip: '把这一条下载到本机' },
  { id: 'open', label: '打开', tip: '打开这一条' },
  { id: 'sep' },
  { id: 'rename', label: '重命名', tip: '给这一条改个名字' },
  { id: 'delete', label: '删除', tip: '删掉这一条（不可恢复）' },
];
// 菜单里哪些项在什么情况下可用。分开写是因为"能不能粘贴"取决于剪贴板， "能不能打开"取决于是不是目录，"能不能下载"取决于是不是右点了东西。
function menuEnabled(id, w, ent) {
  if (id === 'paste') return !!S.clip;
  if (id === 'download') return !!ent;
  if (id === 'open') return !!(ent && ent.d);
  if (id === 'copy' || id === 'cut') return !!ent;
  if (id === 'rename' || id === 'delete') return !!ent;
  return true;
}
// 菜单项的动作。ent 是被右键的那一条（没有就是右键了空白处）。
function menuAction(id, w, ent) {
  switch (id) {
    case 'copy':
      if (!ent) return;
      S.clip = { mode: 'copy', dir: w.dir, n: ent.n };
      setStatus(w, '已复制「' + ent.n + '」，到目标目录里右键“粘贴”');
      return;
    case 'cut':
      if (!ent) return;
      S.clip = { mode: 'cut', dir: w.dir, n: ent.n };
      setStatus(w, '已剪切「' + ent.n + '」，到目标目录里右键“粘贴”');
      repaintCut();
      return;
    case 'paste':
      return pasteInto(w);
    case 'download':
      startDownload(w, ent);
      return;
    case 'open':
      if (!ent || !ent.d) return;
      browse(w, joinp(w.dir, ent.n));
      return;
    case 'rename':
      if (!ent) return;
      w.sel = ent.n; w.selDir = !!ent.d; syncSel(w); markSel(w);
      renameSel(w);
      return;
    case 'delete':
      if (!ent) return;
      w.sel = ent.n; w.selDir = !!ent.d; syncSel(w); markSel(w);
      deleteSel(w);
      return;
  }
}
// 剪贴板里是不是正指着这条（剪切时列表要画成灰的）。
function isCut(dir, name) {
  return !!(S.clip && S.clip.mode === 'cut' && S.clip.dir === dir && S.clip.n === name);
}
// 剪切状态变了，所有开着这个目录的窗口都要重画（灰的那条要跟着变）。不重画的话：剪完之后列表还是正常色，粘到别处之后源文件还在那儿显示 着 —— 看着像没剪掉。
function repaintCut() {
  for (const w of S.wins) {
    if (!w.tbody || !w.entries) continue;
    renderList(w);
  }
}
// 把剪贴板里的东西放进 w 这一层。
function pasteInto(w) {
  const c = S.clip;
  if (!c) { setStatus(w, '剪贴板是空的（先右键“复制”或“剪切”）', true); return; }
  if (c.dir === w.dir && c.mode === 'cut') {
    setStatus(w, '这一条就在这一层里，剪切到原地没有意义', true);
    return;
  }
  if (c.mode === 'copy' && c.dir === w.dir) {
    setStatus(w, '正在复制「' + c.n + '」到这一层…');
  } else {
    setStatus(w, (c.mode === 'cut' ? '正在移动' : '正在复制') + '「' + c.n + '」…');
  }
  const api = c.mode === 'cut' ? '/api/move' : '/api/copy';
  return jreq('POST', api, { d: c.dir, n: c.n, t: w.dir }).then(function (res) {
    if (!res.ok) { setStatus(w, res.why, true); return; }
    if (c.mode === 'cut') { S.clip = null; repaintCut(); }
    const name = res.name || c.n;
    const what = c.mode === 'cut' ? '已移动' : '已复制';
    setStatus(w, what + '「' + name + '」到这一层');
    if (c.mode === 'cut') {
      for (const o of S.wins) {
        if (o === w || !o.tbody) continue;
        if (o.dir === c.dir) browse(o, o.dir);
      }
    }
    return browse(w, w.dir);
  });
}
// 打开窗口里的右键菜单。ent 为空 = 右键了空白处。
function openFileMenu(w, ent, clientX, clientY) {
  const old = w.menu;
  if (old) old.remove();
  const m = document.createElement('div');
  m.className = 'fmenu';
  FILE_MENU.forEach(function (it) {
    if (it.id === 'sep') {
      const s = document.createElement('div'); s.className = 'fsep'; m.appendChild(s);
      return;
    }
    const b = document.createElement('button');
    b.textContent = it.label;
    b.title = it.tip;
    if (!menuEnabled(it.id, w, ent)) {
      b.disabled = true;
    } else {
      b.addEventListener('click', function () {
        m.remove();
        w.menu = null;
        menuAction(it.id, w, ent);
      });
    }
    m.appendChild(b);
  });
  w.el.appendChild(m);
  const r = w.el.getBoundingClientRect();
  const mw = m.offsetWidth, mh = m.offsetHeight;
  let x = clientX - r.left;
  let y = clientY - r.top;
  if (x + mw > r.width - 4) x = Math.max(4, r.width - mw - 4);
  if (y + mh > r.height - 4) y = Math.max(4, r.height - mh - 4);
  m.style.left = x + 'px';
  m.style.top = y + 'px';
  w.menu = m;
}
window.addEventListener('pointerdown', function (e) {
  for (const w of S.wins) {
    if (!w.menu) continue;
    if (w.menu.contains(e.target)) continue;
    w.menu.remove();
    w.menu = null;
  }
}, true);
// 用 a.href 触发，不用 window.open：window.open 常被弹窗拦截。
function download(path) {
  const a = document.createElement('a');
  a.href = '/api/get?d=' + qs(path) + '&dl=1';
  document.body.appendChild(a);
  a.click();
  a.remove();
}
// 目录下载：打成 tar。后端流式生成，不在内存里攒。
function downloadTar(path) {
  const a = document.createElement('a');
  a.href = '/api/tar?d=' + qs(path);
  document.body.appendChild(a);
  a.click();
  a.remove();
}
function renameSel(w) {
  const e = entryOf(w);
  if (!e) { setStatus(w, '先选中一项再重命名', true); return; }
  askBar(w, { text: '把「' + e.n + '」改名为：', okLabel: '改名', input: e.n }).then(function (r) {
    if (!r.ok) { setStatus(w, '已取消改名'); return; }
    if (!r.v) { setStatus(w, '新名字是空的，已取消', true); return; }
    if (r.v === e.n) { setStatus(w, '名字没变，已取消'); return; }
    return jreq('POST', '/api/rename', { d: w.dir, n: e.n, t: r.v }).then(function (res) {
      if (!res.ok) { setStatus(w, res.why, true); return; }
      setStatus(w, '已改名：' + e.n + ' → ' + r.v);
      return browse(w, w.dir);
    });
  });
}
function newFolder(w) {
  askBar(w, { text: '新文件夹名称：', okLabel: '创建', input: '' }).then(function (r) {
    if (!r.ok) { setStatus(w, '已取消'); return; }
    if (!r.v) { setStatus(w, '名称是空的，已取消', true); return; }
    return jreq('POST', '/api/mkdir', { d: w.dir, n: r.v }).then(function (res) {
      if (!res.ok) { setStatus(w, res.why, true); return; }
      setStatus(w, '已创建文件夹：' + r.v);
      return browse(w, w.dir);
    });
  });
}
function deleteSel(w) {
  const e = entryOf(w);
  if (!e) { setStatus(w, '先选中一项再删除', true); return; }
  askBar(w, {
    text: '共享目录里的数据会被删除，不可恢复。删除「' + e.n + '」？',
    okLabel: '删除',
  }).then(function (r) {
    if (!r.ok) { setStatus(w, '已取消删除'); return; }
    return jreq('POST', '/api/rm', { d: w.dir, n: e.n }).then(function (res) {
      if (!res.ok) { setStatus(w, res.why, true); return; }
      setStatus(w, '已删除「' + e.n + '」');
      return browse(w, w.dir);
    });
  });
}
// 上传：一个文件一次 POST。串行而不是并发：后端一次只收一个（name 是单数）， 并发会让状态行说不清是哪一条在动，覆盖确认条也会互相踩。
function uploadFiles(w, files) {
  const ok = [], fail = [];
  let chain = Promise.resolve();
  files.forEach(function (f) {
    chain = chain.then(function () {
      setStatus(w, '上传中：' + f.name);
      return jreq('POST', putURL(w.dir, f.name, 0), f, 'application/octet-stream');
    }).then(function (r) {
      if (r.ok) { ok.push(f.name); return; }
      return askBar(w, {
        text: '共享目录里已有「' + f.name + '」，上传会覆盖它，不可恢复。要覆盖吗？',
        okLabel: '覆盖',
      }).then(function (c) {
        if (!c.ok) { fail.push(f.name + '（已取消）'); return; }
        return jreq('POST', putURL(w.dir, f.name, 1), f, 'application/octet-stream')
          .then(function (r2) { r2.ok ? ok.push(f.name) : fail.push(f.name + '：' + r2.why); });
      });
    });
  });
  chain.then(function () {
    return browse(w, w.dir);
  }).then(function () {
    const parts = [];
    if (ok.length) parts.push('成功 ' + ok.length + ' 个：' + ok.join('、'));
    if (fail.length) parts.push('失败 ' + fail.length + ' 个：' + fail.join('、'));
    setStatus(w, parts.length ? parts.join('　') : '没有文件被上传', fail.length > 0);
  });
}
function putURL(d, name, ov) {
  return '/api/put?d=' + qs(d) + '&name=' + qs(name) + '&ov=' + ov;
}
function openPreview(w, e) {
  const path = joinp(w.dir, e.n);
  const body = document.createElement('div'); body.className = 'pv';
  const view = document.createElement('div'); view.className = 'pvview';
  const stat = document.createElement('div'); stat.className = 'stat';
  body.append(view, stat);
  const pw = makeWin('预览：' + e.n, body, 620, 440);
  pw.stat = stat;
  setStatus(pw, '加载中…');
  const ex = extOf(e.n);
  if (IMG_EXT.has(ex)) {
    const img = document.createElement('img');
    img.src = '/api/get?d=' + qs(path);
    img.alt = e.n;
    view.appendChild(img);
    img.addEventListener('load', function () { setStatus(pw, e.n + '（' + fmtSize(e.s) + '）'); });
    img.addEventListener('error', function () { setStatus(pw, '取不到图片（后端 /api/get 未返回字节）', true); });
  } else if (TEXT_EXT.has(ex)) {
    const pre = document.createElement('pre');
    pre.textContent = '加载中…';
    view.appendChild(pre);
    jreq('GET', '/api/text?d=' + qs(path)).then(function (r) {
      if (!r.ok) { setStatus(pw, r.why, true); pre.textContent = ''; return; }
      pre.textContent = r.t === undefined ? '' : r.t;
      setStatus(pw, r.truncated ? '内容已截断（后端只给了开头一部分）'
                                : '共 ' + String(r.t || '').length + ' 字符');
    });
  } else {
    const p = document.createElement('div'); p.className = 'nopv';
    p.textContent = '不支持预览，可下载';
    const b = fbtn('下载', '下载这个文件');
    b.addEventListener('click', function () { download(path); setStatus(pw, '已触发下载：' + e.n); });
    view.append(p, b);
    setStatus(pw, e.n + '（' + fmtSize(e.s) + '）');
  }
  return pw;
}
function openPersonalize() {
  const body = document.createElement('div'); body.className = 'pl';
  const tip = document.createElement('div'); tip.className = 'tip';
  tip.textContent = '壁纸保存在后端：换浏览器、换机器看到的桌面是同一张。' +
    '可选项完全来自后端（/api/wallpapers），前端不写死列表。';
  const list = document.createElement('div'); list.className = 'wplist';
  const stat = document.createElement('div'); stat.className = 'stat';
  body.append(tip, list, stat);
  const w = makeWin('个性化', body, 460, 460);
  w.stat = stat; w.wplist = list;
  setStatus(w, '加载中…');
  jreq('GET', '/api/wallpapers').then(function (r) {
    if (!r.ok) { setStatus(w, r.why, true); return; }
    (r.list || []).forEach(function (b) { addWallOption(w, b, BUILTIN_NAME[b.slice(8)] || b); });
    (r.files || []).forEach(function (f) { addWallOption(w, 'f:' + joinp(f.d, f.n), f.n); });
    setStatus(w, '共 ' + ((r.list || []).length + (r.files || []).length) + ' 个可选项');
  });
  return w;
}
function addWallOption(w, val, label) {
  const item = document.createElement('button'); item.className = 'wp';
  const sw = document.createElement('span'); sw.className = 'sw';
  sw.style.background = wallpaperCSS(val);
  const nm = document.createElement('span'); nm.textContent = label;
  item.append(sw, nm);
  item.addEventListener('click', function () {
    setStatus(w, '保存中…');
    jreq('POST', '/api/wallpaper', { p: val }).then(function (r) {
      if (!r.ok) {
        setStatus(w, r.why, true);
        return;
      }
      applyWallpaper(val);
      setStatus(w, '已保存：' + label);
    });
  });
  w.wplist.appendChild(item);
}
const SVG_NS = 'http://www.w3.org/2000/svg';
function svgIcon(paths) {
  const s = document.createElementNS(SVG_NS, 'svg');
  s.setAttribute('viewBox', '0 0 24 24');
  paths.forEach(function (d) {
    const p = document.createElementNS(SVG_NS, 'path');
    p.setAttribute('d', d);
    s.appendChild(p);
  });
  return s;
}
function addIcon(name, tip, open) {
  const el = document.createElement('div');
  el.className = 'icon';
  el.title = tip;
  el.append(svgIcon(['M3 6h6l2 2h10v10H3z', 'M3 6h6l2 2h10']));
  const lbl = document.createElement('div'); lbl.className = 'lbl'; lbl.textContent = name;
  const t = document.createElement('div'); t.className = 'tip'; t.textContent = tip;
  el.append(lbl, t);
  el.addEventListener('click', function () {
    for (const c of $('icons').children) c.classList.toggle('sel', c === el);
    $('startMenu').hidden = true; $('ctxMenu').hidden = true;
  });
  el.addEventListener('dblclick', open);
  $('icons').appendChild(el);
}
function buildDesktop() {
  addIcon('文档管理', '双击打开', function () { openBrowser(''); });
  $('startApps').append(startApp('文档管理', function () { openBrowser(''); }));
  $('startApps').append(startApp('个性化（壁纸）', openPersonalize));
  $('startBtn').addEventListener('click', function (e) {
    e.stopPropagation();
    const m = $('startMenu');
    m.hidden = !m.hidden;
    $('startBtn').classList.toggle('on', !m.hidden);
    $('ctxMenu').hidden = true;
  });
  $('startLogout').addEventListener('click', function () { $('startMenu').hidden = true; logout(); });
  const ctx = $('ctxMenu');
  ctx.append(ctxItem('个性化（壁纸）…', openPersonalize));
  ctx.append(ctxItem('刷新当前窗口', function () {
    const t = S.top;
    if (t && t.tbody) browse(t, t.dir);
    else applyWallpaper(S.wallpaper);
  }));
  ctx.append(ctxItem('注销登录', logout));
  $('desk').addEventListener('contextmenu', function (e) {
    if (e.target.closest('.win') || e.target.closest('#taskbar') || e.target.closest('#startMenu')) return;
    e.preventDefault();
    ctx.hidden = false;
    ctx.style.left = Math.max(0, Math.min(e.clientX, window.innerWidth - ctx.offsetWidth - 4)) + 'px';
    ctx.style.top = Math.max(0, Math.min(e.clientY, window.innerHeight - ctx.offsetHeight - 4)) + 'px';
    $('startMenu').hidden = true;
    $('startBtn').classList.remove('on');
  });
  $('icons').addEventListener('click', function (e) {
    if (e.target === $('icons')) {
      $('startMenu').hidden = true; $('ctxMenu').hidden = true;
      $('startBtn').classList.remove('on');
      for (const c of $('icons').children) c.classList.remove('sel');
    }
  });
}
function startApp(label, fn) {
  const b = document.createElement('button');
  b.textContent = label;
  b.addEventListener('click', function () { $('startMenu').hidden = true; $('startBtn').classList.remove('on'); fn(); });
  return b;
}
function ctxItem(label, fn) {
  const b = document.createElement('button');
  b.textContent = label;
  b.addEventListener('click', function () { $('ctxMenu').hidden = true; fn(); });
  return b;
}
// 时钟实时走：1 秒一次，用浏览器所在时区，和文件列表的时间列同一口径。
function startClock() {
  const tick = function () {
    const d = new Date();
    $('clock').textContent = d.toLocaleTimeString('zh-CN', { hour12: false }) +
      '  ' + d.toLocaleDateString('zh-CN');
  };
  tick();
  setInterval(tick, 1000);
}
// ── RSA（PKCS#1 v1.5）加密 ────────────────────────────────
// 服务本身是明文 HTTP：账号与口令不能原样发出去。先取 /api/pubkey（n、e 是 base64
// 大端字节），用 BigInt 做模幂，按 00 02 PS 00 M 的填充把每个字段加密后 POST。
// 服务的私钥只在内存里，抓包的人拿到密文也解不开。BigInt 所有现代浏览器都有。
function b64ToBytes(s) {
  const bin = atob(s);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}
function bytesToB64(bytes) {
  let bin = '';
  for (let i = 0; i < bytes.length; i++) bin += String.fromCharCode(bytes[i]);
  return btoa(bin);
}
function bytesToBig(bytes) {
  let hex = '';
  for (let i = 0; i < bytes.length; i++) hex += bytes[i].toString(16).padStart(2, '0');
  return BigInt('0x' + (hex || '0'));
}
function bigToBytes(v, len) {
  let hex = v.toString(16);
  if (hex.length % 2) hex = '0' + hex;
  if (hex.length < len * 2) hex = '0'.repeat(len * 2 - hex.length) + hex;
  const out = new Uint8Array(len);
  for (let i = 0; i < len; i++) out[i] = parseInt(hex.slice(i * 2, i * 2 + 2), 16);
  return out;
}
function modPow(base, exp, mod) {
  let result = 1n;
  base %= mod;
  while (exp > 0n) {
    if (exp & 1n) result = (result * base) % mod;
    base = (base * base) % mod;
    exp >>= 1n;
  }
  return result;
}
function rsaEncryptB64(text, nB64, eB64) {
  const nBytes = b64ToBytes(nB64);
  const n = bytesToBig(nBytes);
  const e = bytesToBig(b64ToBytes(eB64));
  const k = nBytes.length;
  const msg = new TextEncoder().encode(text);
  if (msg.length + 11 > k) throw new Error('要加密的内容太长（超过 ' + (k - 11) + ' 字节）');
  const psLen = k - msg.length - 3;
  const em = new Uint8Array(k);
  em[0] = 0; em[1] = 2;
  const rnd = new Uint8Array(psLen);
  crypto.getRandomValues(rnd);
  for (let i = 0; i < psLen; i++) em[2 + i] = rnd[i] === 0 ? 1 : rnd[i];
  em[2 + psLen] = 0;
  em.set(msg, 3 + psLen);
  const c = modPow(bytesToBig(em), e, n);
  return bytesToB64(bigToBytes(c, k));
}
// 登录：auth = local 时先取公钥、加密账号与口令再 POST；none 时走原样（后端会如实拒绝）。
function loginPost(u, p) {
  // 还没从 /api/me 拿到认证模式时先问一次：不然会把明文账密直接 POST 上去，
  // 后端（local）只会回「解密失败」。正常 boot() 里已经填过 S.auth，这里是兜底。
  if (!S.auth) {
    return jreq('GET', '/api/me').then(function (me) {
      if (me.auth) S.auth = me.auth;
      return loginPost(u, p);
    });
  }
  if (S.auth === 'local') {
    return jreq('GET', '/api/pubkey').then(function (pk) {
      if (!pk.ok) return { ok: false, why: pk.why || '取公钥失败' };
      let cu, cp;
      try {
        cu = rsaEncryptB64(u, pk.n, pk.e);
        cp = rsaEncryptB64(p, pk.n, pk.e);
      } catch (e) {
        return { ok: false, why: '加密失败：' + e };
      }
      return jreq('POST', '/api/login', { u: cu, p: cp });
    });
  }
  return jreq('POST', '/api/login', { u: u, p: p });
}
function authText(a) {
  if (a) S.auth = a;
  if (S.auth === 'none') return '认证模式：没有认证（auth = none，旧配置）。工具箱这一页现在只装自研账密 —— 重新安装一次才有账号密码。';
  if (S.auth === 'system') return '认证模式：跟随系统的账密（system）—— 用这台机器上已有的用户登录。';
  if (S.auth === 'local') return '认证模式：本工具自研账密（local）—— 账号与口令经 RSA 加密后传输。';
  return '认证模式：未登录时尚未知（登录后由后端给出）。';
}
function showLogin(why, auth) {
  if (auth) S.auth = auth;
  $('login').hidden = false;
  $('desk').hidden = true;
  $('loginHint').textContent = authText();
  $('loginWhy').textContent = why || '';
  $('loginBtn').disabled = false;
  $('lu').focus();
}
function enterDesktop(me) {
  S.auth = me.auth; S.user = me.user; S.root = me.root;
  $('login').hidden = true;
  $('desk').hidden = false;
  $('who').textContent = S.user + (S.auth === 'none' ? '（无认证）' : '');
  $('smUser').textContent = S.user + (S.auth === 'none' ? '（无认证）' : '');
  $('loginForm').reset();
  applyWallpaper(me.wallpaper || 'builtin:blue');
}
function logout() {
  closeAll();
  $('startMenu').hidden = true; $('ctxMenu').hidden = true;
  $('startBtn').classList.remove('on');
  S.user = ''; S.root = ''; S.wallpaper = 'builtin:blue';
  showLogin('');
  jreq('POST', '/api/logout', {});
}
function boot() {
  startClock();
  buildDesktop();
  $('loginForm').addEventListener('submit', function (ev) {
    ev.preventDefault();
    const u = $('lu').value, p = $('lp').value;
    $('loginBtn').disabled = true;
    $('loginWhy').textContent = '登录中…';
    loginPost(u, p).then(function (r) {
      $('loginBtn').disabled = false;
      if (r.ok) { enterDesktop(r); $('loginWhy').textContent = ''; }
      else {
        $('loginWhy').textContent = r.why;
        $('loginHint').textContent = authText(r.auth);
        $('lp').focus();
      }
    });
  });
  jreq('GET', '/api/me').then(function (me) {
    if (me.auth) S.auth = me.auth;
    if (me.ok) { enterDesktop(me); return; }
    showLogin(me.why, me.auth);
  });
}
window.addEventListener('resize', function () {
  const a = area();
  for (const w of S.wins) {
    if (w.max) continue;
    w.x = clamp(w.x, 0, Math.max(0, a.clientWidth - w.w));
    w.y = clamp(w.y, 0, Math.max(0, a.clientHeight - w.h));
    place(w);
  }
});
window.addEventListener('DOMContentLoaded', boot);
