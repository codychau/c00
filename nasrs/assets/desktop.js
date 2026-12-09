'use strict';
/*
 nasrs 桌面前端（登录 + 仿 Windows 桌面 + 共享目录浏览）。

 审计时最该盯的三条约束：
  1. 未登录不请求任何文件 API：启动只问 /api/me，登录页上只有登录请求。
  2. 后端的 why 一律原样显示（窗口底部的状态行、登录页的失败行），不 alert、不吞、不改写。
  3. 窗口、确认条、菜单都是 DOM 自建，没有浏览器原生 dialog，也没有一处把文件名拼进 HTML。

 没有外部依赖：后端是零依赖的 Rust 服务，"要装个东西才能跑"的前提在这里不成立。
*/

const S = {
  auth: null,          // 'system' | 'local'，只在登录后知道
  user: '', root: '', wallpaper: 'builtin:blue',
  wins: [],            // 打开中的窗口
  zTop: 10,            // z-order 计数器，只增不减
  seq: 0,              // 窗口编号，用来决定新窗口的落点
  top: null,           // 当前活动窗口
  // 剪贴板：复制/剪切的是"共享里的哪一条"，粘贴时才知道往哪儿放。
  // 存在页面里而不是后端：这一版没有会话、没有登录，后端存不住"是谁剪的"。
  clip: null,          // {mode:'copy'|'cut', dir:相对目录, n:名字}
};

function $(id) { return document.getElementById(id); }
function clamp(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }
function qs(s) { return encodeURIComponent(s); }
function joinp(d, n) { return d ? d + '/' + n : n; }

// ── 后端通信 ─────────────────────────────────────────
// 全部走同源 fetch：同源请求自动带 cookie，前端不碰 cookie，
// 登录态只认状态码（401 是唯一权威信号）。这一层把"失败"统一成 {ok:false,why}，
// 调用方只需要把 why 显示出去，不需要自己猜状态码是什么意思。
function jreq(method, url, body, ctype) {
  const opt = { method: method, headers: {} };
  if (body !== undefined) {
    opt.headers['Content-Type'] = ctype || 'application/json';
    // 对象要自己变成 JSON 字符串。fetch 只认字符串/Blob/FormData：给它一个
    // 普通对象，它会 String(obj) 成 "[object Object]" 发出去 —— 后端收到的
    // 是一句废话，所有 POST 全废。
    // 上传那一条传的是 File（已经是合法的 body），别动它。
    opt.body = (typeof body === 'string' || body instanceof Blob) ? body : JSON.stringify(body);
  }
  return fetch(url, opt).then(function (r) {
    // 200 的字节流（/api/get）不会进这一层：那里只用 img.src 和 a.href。
    return r.json().catch(function () { return null; }).then(function (d) {
      if (!r.ok) {
        const out = {
          ok: false,
          why: (d && d.why) ? d.why : '后端返回 HTTP ' + r.status + '（未给出原因）',
        };
        if (d && d.auth) out.auth = d.auth;   // 401 的 body 里也可能带 auth，登录页要用它写提示
        return out;
      }
      return d === null ? { ok: true } : d;
    });
  }, function (e) {
    // fetch 只在"请求没到后端"时 reject：这时候没有 why 可显示，只能说清楚这一点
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
// 用 toLocaleString 按浏览器所在时区格式化，不写成 UTC —— 看共享数据的人就在本地看。
function fmtTime(m) {
  return new Date((Number(m) || 0) * 1000).toLocaleString('zh-CN', { hour12: false });
}

// ── 壁纸 ─────────────────────────────────────────────
// 内置值 builtin:xxx 用 CSS 渐变画（不发请求）；f:<目录>/<文件> 走 /api/get。
// 内置 key 是后端定义的，后端加一个前端不认识的 key 时界面不能画不出来，所以留兜底渐变。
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
  const d = v.slice(2);   // f:<目录>/<文件> -> 共享里的相对路径
  return 'url("/api/get?d=' + qs(d) + '") center/cover no-repeat';
}

// 壁纸元素在桌面最底层（z-index 1），窗口层在它上面独立滚动，所以壁纸不随窗口动。
function applyWallpaper(v) {
  S.wallpaper = v;
  $('wall').style.background = wallpaperCSS(v);
}

// ── 窗口管理 ─────────────────────────────────────────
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
  // z-order 靠递增计数器：一个窗口被置顶后 z 永久高于之前所有窗口，之后谁被点击谁再往上加。
  // 不能靠数组顺序（把窗口摘出来插回，遇到最小化/关闭就会错位），
  // 也不能把 z 设成"第 N 次点击"（两次点击的窗口会叠在同一层）。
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
    // 新窗口尺寸不能超过桌面可视区，否则小窗口里最大化按钮没有意义
    w: Math.min(w0, a.clientWidth), h: Math.min(h0, a.clientHeight),
    x: 16 + (S.seq % 6) * 24, y: 16 + (S.seq % 6) * 24,   // 从左上开始阶梯排，多个窗口能分辨
  };
  const el = document.createElement('div');
  el.className = 'win';
  // w.el 在第一次 place() 之前就要挂上：place 读的是 w.el，不是这个局部的 el。
  // 顺序反了的表现是"点了图标窗口不出来"—— place 在 undefined 上读 style，
  // 整条 openBrowser 链在这里断掉（真浏览器里是 Uncaught TypeError）。
  w.el = el;
  const bar = document.createElement('div'); bar.className = 'wbar';
  const nm = document.createElement('span'); nm.className = 'wname'; nm.textContent = title;
  const btns = document.createElement('div'); btns.className = 'wbtns';
  // 标题、按钮、任务栏条目都用 DOM 建：窗口标题里会出现后端给的文件名，
  // 把文件名拼进 HTML 等于让文件名当代码执行。
  btns.appendChild(wbtn('—', '最小化', function () { minimize(w); }));
  btns.appendChild(wbtn('□', '最大化 / 还原', function () { w.max ? restore(w) : maximize(w); }));
  btns.appendChild(wbtn('✕', '关闭', function () { closeWin(w); }));
  bar.appendChild(nm); bar.appendChild(btns);
  el.appendChild(bar); el.appendChild(body);
  // 窗口要挂进窗口层（壁纸层之上、任务栏之下）。只在 S.wins 里记着、不挂 DOM 的
  // 表现是：任务栏有条目、窗口区一片空白 —— 窗口"存在"但看不见，最小化/还原
  // 也全都作用在一个不存在的元素上。
  a.appendChild(el);
  place(w);

  el.addEventListener('pointerdown', function () { focusWin(w); });   // 点窗口任意处 = 置顶
  bar.addEventListener('dblclick', function (e) {
    if (e.target.closest('.wbtn')) return;    // 双击按钮不该顺手最大化
    w.max ? restore(w) : maximize(w);
  });
  bar.addEventListener('pointerdown', function (e) { startDrag(w, bar, e); });

  // 任务栏条目：三种情况 —— 最小化的→还原并置顶；当前活动窗口→最小化；其它窗口→置顶
  const tab = document.createElement('button');
  tab.className = 'task'; tab.textContent = title;
  tab.title = title;
  tab.addEventListener('click', function () {
    if (w.min) { w.min = false; w.el.classList.remove('min'); focusWin(w); }
    else if (w.el.classList.contains('active')) minimize(w);
    else focusWin(w);
  });
  $('tasks').appendChild(tab);

  w.tab = tab;   // el 已经在上面挂过（place 要用）
  S.wins.push(w);
  focusWin(w);
  return w;
}

function startDrag(w, bar, e) {
  if (e.button !== 0) return;               // 只跟左键拖：右键留给系统菜单
  if (e.target.closest('.wbtn')) return;    // 标题栏按钮不该把窗口拽走
  if (w.max) restore(w);                    // 最大化时没有可拖的余量，先还原（照 Windows 的行为）
  const sx = e.clientX - w.x, sy = e.clientY - w.y;
  bar.setPointerCapture(e.pointerId);       // 指针抓在标题栏上：拖出窗口后还能继续收到 move
  function mv(e2) {
    const a = area();
    // 夹在桌面可视区内：窗口漂出屏幕就再也点不回来，等于把窗口丢了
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
  // 最大化只改位置尺寸、不重建窗口：窗口内容是各功能自己挂上去的，重建等于丢掉状态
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
  if (next) focusWin(next); else S.top = null;   // 全最小化时没有活动窗口，任务栏不该还高亮某个条目
}

function closeWin(w) {
  w.el.remove(); w.tab.remove();
  const i = S.wins.indexOf(w);
  if (i >= 0) S.wins.splice(i, 1);
  // zTop 不回收：计数器只增不减。回收会让"已经置顶过"的窗口和窗口栈错位。
  if (S.top === w) {
    S.top = null;
    const next = topmostVisible(w);
    if (next) focusWin(next);
  }
}

function closeAll() {
  // 注销时要连任务栏条目一起清：残留的条目点得到、窗口已经不在，等于留下一排死按钮
  for (const w of S.wins.slice()) closeWin(w);
  S.zTop = 10; S.seq = 0; S.top = null;
}

function setStatus(w, text, fail) {
  w.stat.textContent = text;
  w.stat.classList.toggle('err', !!fail);
}

// 窗口内的确认条。不用原生 confirm：原生弹窗不受窗口样式约束、抢走整页焦点，
// 也放不下"共享目录里的数据会被删除，不可恢复"这种必须让人看清的文案。
// resolve({ok, v})：v 只在带输入框时有效（新文件夹名 / 新文件名）。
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
      // 确认条带输入框时回车=确定、Esc=取消：这两条是改名的肌肉记忆，缺了会逼人用鼠标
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

// ── 文件浏览器窗口 ───────────────────────────────────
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
  // 上传用原生 file 选择器（多选），不自己写文件对话框：
  // 浏览器已经处理了权限、路径和"文件被占用"这些边界，重写只会漏。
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
    fileInp.value = '';   // 清空，下一次选同一个文件才会触发 change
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

  // 右键列表的空白处：只有"粘贴"能用（粘到当前这一层）。行的右键是
  // 行自己处理的（stopPropagation），所以这里只管空白。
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
  // 下载 / 重命名 / 删除都作用在选中项上，没选中时把按钮禁用，比"点了才报错"干净
  const has = !!w.sel;
  w.dlB.disabled = !has;   // 目录也能下：走 /api/tar 打包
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
      // 只把 why 写在状态行，列表保留上一次的内容：清空列表会让人以为目录被删空了
      setStatus(w, r.why, true);
      return;
    }
    w.dir = r.d === undefined ? dir : r.d;   // 后端可能把路径规范化，以它为准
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
  // parent 为 null（旧后端也可能给空）表示已在共享根：用真值判断，不写 === null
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
  // 目录永远排文件前面：目录是导航入口，和文件混排会让人找不到"能进的地方"
  dirs.sort(cmp); files.sort(cmp);
  dirs.concat(files).forEach(function (e) {
    const tr = document.createElement('tr');
    tr.className = e.d ? 'dir' : 'file';
    tr.dataset.n = e.n;
    // 剪掉的条目画成灰的：Windows 的习惯，让人一眼看出"这条待会儿会消失"
    if (isCut(w.dir, e.n)) tr.classList.add('cut');
    const t1 = document.createElement('td'); t1.className = 'name'; t1.textContent = e.n;
    const t2 = document.createElement('td'); t2.className = 'sz';
    // 目录不给大小：后端对目录给的字节数没有含义，显示出来会被读成"目录里文件的总量"
    t2.textContent = e.d ? '—' : fmtSize(e.s);
    const t3 = document.createElement('td'); t3.className = 'tm'; t3.textContent = fmtTime(e.m);
    tr.append(t1, t2, t3);
    tr.addEventListener('click', function () { w.sel = e.n; w.selDir = !!e.d; syncSel(w); markSel(w); });
    tr.addEventListener('dblclick', function () {
      if (e.d) browse(w, joinp(w.dir, e.n));
      else openPreview(w, e);
    });
    // 右键这一条：Windows 的习惯是"右键哪儿就操作哪儿"，所以菜单是按
    // 右键的那一条给的，不是按当前选中项给的（选中项可能在上一次点击的
    // 另一行上）。
    tr.addEventListener('contextmenu', function (ev) {
      ev.preventDefault();
      ev.stopPropagation();
      openFileMenu(w, e, ev.clientX, ev.clientY);
    });
    tb.appendChild(tr);
  });
}

// 触发下载。工具栏的按钮和右键菜单都走这里，两条路不会各说各话。
// 目录打包成 tar：后端 /api/tar 是流式生成的，653 GB 的目录也不会把服务
// 撑爆（整块读进内存的那种做法会）。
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

// ── 右键菜单（文件/文件夹）─────────────────────────────
//
// 菜单挂在**窗口**里，不在页面里：窗口能被拖、能最小化，菜单跟着窗口走
// 才对。桌面那一层已经有自己的右键菜单（#ctxMenu），这里另开一个，
// 两边互不干扰。
//
// 复制/剪切是"记下这一条"，粘贴才真的动数据。所以剪贴板存在页面里
// （S.clip），后端是无状态的：没有会话、没有登录，后端存不住"是谁剪的"。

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

// 菜单里哪些项在什么情况下可用。分开写是因为"能不能粘贴"取决于剪贴板，
// "能不能打开"取决于是不是目录，"能不能下载"取决于是不是右点了东西。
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

// 剪切状态变了，所有开着这个目录的窗口都要重画（灰的那条要跟着变）。
// 不重画的话：剪完之后列表还是正常色，粘到别处之后源文件还在那儿显示
// 着 —— 看着像没剪掉。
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
    // 剪到它自己所在的这一层：等于不动。Windows 也是这么处理的。
    setStatus(w, '这一条就在这一层里，剪切到原地没有意义', true);
    return;
  }
  if (c.mode === 'copy' && c.dir === w.dir) {
    // 复制到同一层：后端会自动改成 "x (2).txt" 之类，不覆盖原文件
    setStatus(w, '正在复制「' + c.n + '」到这一层…');
  } else {
    setStatus(w, (c.mode === 'cut' ? '正在移动' : '正在复制') + '「' + c.n + '」…');
  }
  const api = c.mode === 'cut' ? '/api/move' : '/api/copy';
  return jreq('POST', api, { d: c.dir, n: c.n, t: w.dir }).then(function (res) {
    if (!res.ok) { setStatus(w, res.why, true); return; }
    // 剪切成功 = 剪贴板空了（Windows 的行为）；复制成功 = 剪贴板还在
    if (c.mode === 'cut') { S.clip = null; repaintCut(); }
    const name = res.name || c.n;
    const what = c.mode === 'cut' ? '已移动' : '已复制';
    setStatus(w, what + '「' + name + '」到这一层');
    // 移动之后，**源目录**里那一条也没了：开着源目录的窗口要一起刷。
    // 只刷目标窗口的话，源窗口还显示着一条已经不在那儿的东西。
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
  // 贴着鼠标放，但不能超出窗口（窗口有 overflow:hidden，出去的部分会被裁掉）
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

// 点窗口的别处 = 收起菜单。放在 window 上（捕获阶段）才能在菜单的
// 点击处理器之前把菜单关掉 —— 不然"复制"之后菜单还杵在那儿。
window.addEventListener('pointerdown', function (e) {
  for (const w of S.wins) {
    if (!w.menu) continue;
    if (w.menu.contains(e.target)) continue;
    w.menu.remove();
    w.menu = null;
  }
}, true);


// 用 a.href 触发，不用 window.open：window.open 常被弹窗拦截，
// 而且"是不是下载"由后端的 Content-Disposition（dl=1）决定，前端只负责触发。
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
      if (!res.ok) { setStatus(w, res.why, true); return; }   // why 原样进状态行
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

// 上传：一个文件一次 POST。串行而不是并发：后端一次只收一个（name 是单数），
// 并发会让状态行说不清是哪一条在动，覆盖确认条也会互相踩。
// 先带 ov=0；后端拒绝（说明已有同名文件）才弹确认，确认后才带 ov=1。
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
    return browse(w, w.dir);   // 上传完刷新列表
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

// ── 预览窗口（也是一个真窗口：可以最大化、可以开多个并存）──────────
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
    // 图片直接给 img.src：浏览器自己取字节，不需要前端先读进内存（大图会占满内存）
    const img = document.createElement('img');
    img.src = '/api/get?d=' + qs(path);
    img.alt = e.n;
    view.appendChild(img);
    img.addEventListener('load', function () { setStatus(pw, e.n + '（' + fmtSize(e.s) + '）'); });
    // 图片取不到时后端给的是 JSON 错误，浏览器只会给"加载失败"，这里把原因说清楚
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

// ── 个性化（壁纸）────────────────────────────────────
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
  // 预览和桌面用同一个函数画，所见即所得：两套代码画出来的壁纸迟早会不一致
  sw.style.background = wallpaperCSS(val);
  const nm = document.createElement('span'); nm.textContent = label;
  item.append(sw, nm);
  item.addEventListener('click', function () {
    setStatus(w, '保存中…');
    jreq('POST', '/api/wallpaper', { p: val }).then(function (r) {
      if (!r.ok) {
        // 保存失败就不动桌面：只改前端的壁纸会骗人（下次登录看到别的）
        setStatus(w, r.why, true);
        return;
      }
      applyWallpaper(val);
      setStatus(w, '已保存：' + label);
    });
  });
  w.wplist.appendChild(item);
}

// ── 桌面图标 / 开始菜单 / 右键菜单 / 任务栏 ───────────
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
  // 桌面图标是双击打开（Windows 惯例），单选只是选中，不触发功能
  el.addEventListener('click', function () {
    for (const c of $('icons').children) c.classList.toggle('sel', c === el);
    $('startMenu').hidden = true; $('ctxMenu').hidden = true;
  });
  el.addEventListener('dblclick', open);
  $('icons').appendChild(el);
}

function buildDesktop() {
  // 图标只有『文档管理』一个：需求就是这么定的，桌面不该被前端塞满按钮
  addIcon('文档管理', '双击打开', function () { openBrowser(''); });

  // 开始菜单的应用列表：从图标层取，保证"开始菜单里的应用"和"桌面上的图标"是同一批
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

  // 右键桌面的菜单：只挂"个性化"这条主路径，加一条注销
  const ctx = $('ctxMenu');
  ctx.append(ctxItem('个性化（壁纸）…', openPersonalize));
  ctx.append(ctxItem('刷新当前窗口', function () {
    const t = S.top;
    if (t && t.tbody) browse(t, t.dir);
    else applyWallpaper(S.wallpaper);   // 没有可刷新的窗口时只重画壁纸
  }));
  ctx.append(ctxItem('注销登录', logout));

  $('desk').addEventListener('contextmenu', function (e) {
    if (e.target.closest('.win') || e.target.closest('#taskbar') || e.target.closest('#startMenu')) return;
    e.preventDefault();   // 不弹浏览器自己的菜单：这里要的是桌面的菜单
    ctx.hidden = false;
    // 菜单不能贴出屏幕外：贴出去的那半部分点不到，等于把菜单功能砍掉一半
    ctx.style.left = Math.max(0, Math.min(e.clientX, window.innerWidth - ctx.offsetWidth - 4)) + 'px';
    ctx.style.top = Math.max(0, Math.min(e.clientY, window.innerHeight - ctx.offsetHeight - 4)) + 'px';
    $('startMenu').hidden = true;
    $('startBtn').classList.remove('on');
  });

  // 点桌面空白处收起两个菜单（点图标自己也会收起）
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

// 时钟实时走：1 秒一次，用浏览器所在时区，和文件列表的时间列同一口径
function startClock() {
  const tick = function () {
    const d = new Date();
    $('clock').textContent = d.toLocaleTimeString('zh-CN', { hour12: false }) +
      '  ' + d.toLocaleDateString('zh-CN');
  };
  tick();
  setInterval(tick, 1000);
}

// ── 登录 / 注销 ──────────────────────────────────────
function authText(a) {
  if (a) S.auth = a;
  if (S.auth === 'none') return '认证模式：没有认证（auth = none）。这一版谁连上这个端口都能读写共享目录。';
  if (S.auth === 'system') return '认证模式：跟随系统的账密（system）—— 用这台机器上已有的用户登录。';
  if (S.auth === 'local') return '认证模式：本工具自研账密（local）—— 用 nasrs 自己保存的账密登录。';
  // 未登录时后端不告诉我们模式：这一行只能写"未知"，不能写一个猜出来的模式
  return '认证模式：未登录时尚未知（登录后由后端给出）。';
}

function showLogin(why) {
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
  // 注销后清空登录信息：留着上一个人的 root / wallpaper，下一次登录会显示别人的状态
  S.user = ''; S.root = ''; S.auth = null; S.wallpaper = 'builtin:blue';
  showLogin('');
  jreq('POST', '/api/logout', {});   // 后端的会话注销，与前端显示无关，不阻塞
}

function boot() {
  startClock();
  buildDesktop();
  $('loginForm').addEventListener('submit', function (ev) {
    ev.preventDefault();   // 默认提交会 GET 到页面 URL，把整个桌面状态冲掉
    const u = $('lu').value, p = $('lp').value;
    $('loginBtn').disabled = true;
    $('loginWhy').textContent = '登录中…';
    jreq('POST', '/api/login', { u: u, p: p }).then(function (r) {
      $('loginBtn').disabled = false;
      if (r.ok) { enterDesktop(r); $('loginWhy').textContent = ''; }
      else {
        $('loginWhy').textContent = r.why;   // 后端给的原因原样显示
        $('loginHint').textContent = authText(r.auth);
        $('lp').focus();
      }
    });
  });

  // 页面启动只问 /api/me：401 就停在登录页，不请求任何文件 API
  jreq('GET', '/api/me').then(function (me) {
    if (me.ok) { enterDesktop(me); return; }
    // 401（未登录）和网络不通都写在登录页的失败行：两种情况都得让人看到后端说了什么
    showLogin(me.why);
  });
}

// 窗口缩小时把非最大化窗口收回来：窗口漂出可视区就点不回来，等于把窗口丢了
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
