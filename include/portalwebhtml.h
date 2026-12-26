#ifndef PORTALWEBHTML_H
#define PORTALWEBHTML_H
// 网页版的整页（HTML + CSS + JS 都在这一份里）。
namespace PortalWeb {
inline const char *kHtml = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{{PAGE_TITLE}}</title>
<style>
  :root{
    --bg:#0b1020; --panel:rgba(255,255,255,.045); --panel-brd:rgba(255,255,255,.10);
    --text:#e7ecf5; --muted:#98a3b8; --line:rgba(255,255,255,.08);
    --online:#2ee56b; --offline:#8c98ad;
    --radius:16px;
  }
  *{box-sizing:border-box}
  html,body{margin:0;padding:0}
  body{
    min-height:100vh; background:var(--bg); color:var(--text);
    font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","PingFang SC","Hiragino Sans GB","Microsoft YaHei",sans-serif;
    -webkit-font-smoothing:antialiased; text-rendering:optimizeLegibility;
    background-image:
      radial-gradient(900px 520px at 12% -8%, rgba(96,120,255,.28), transparent 60%),
      radial-gradient(760px 480px at 88% 0%, rgba(255,120,180,.20), transparent 60%),
      radial-gradient(900px 600px at 50% 110%, rgba(46,229,107,.14), transparent 60%);
    background-attachment:fixed;
  }
  .wrap{max-width:1180px;margin:0 auto;padding:28px 22px 56px}
  header{display:flex;align-items:flex-end;justify-content:space-between;gap:16px;flex-wrap:wrap;margin-bottom:20px}
  .brand{display:flex;align-items:center;gap:14px}
  .logo{width:46px;height:46px;border-radius:13px;display:grid;place-items:center;
        background:linear-gradient(140deg,#6a8dff,#b06bff 55%,#ff7ab6);box-shadow:0 10px 26px rgba(120,90,220,.35)}
  .logo svg{width:24px;height:24px;fill:none;stroke:#fff;stroke-width:1.8;stroke-linecap:round}
  h1{font-size:21px;margin:0;letter-spacing:.4px;font-weight:650}
  .sub{font-size:12.5px;color:var(--muted);margin-top:3px}
  .meta{display:flex;gap:12px;align-items:center;font-size:12.5px;color:var(--muted);flex-wrap:wrap}
  .meta .clock{font-variant-numeric:tabular-nums;color:var(--text)}
  .pill{padding:6px 11px;border-radius:999px;border:1px solid var(--panel-brd);background:var(--panel)}
  button.pill{font:inherit;font-size:12.5px;color:var(--muted);cursor:pointer}
  button.pill:hover{color:var(--text);border-color:rgba(255,255,255,.25)}
  h2{font-size:13.5px;color:var(--muted);font-weight:600;margin:30px 0 12px;letter-spacing:.4px}
  h2 .hint{font-weight:400;font-size:12px;opacity:.8;margin-left:8px}
  /* 统一网格：性能卡与服务卡一起排、一起拖 */
  .grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(252px,1fr));gap:16px}
  .card{position:relative;overflow:hidden;border:1px solid var(--panel-brd);border-radius:var(--radius);
        background:linear-gradient(180deg,rgba(255,255,255,.055),rgba(255,255,255,.02));
        padding:16px 16px 14px;display:flex;flex-direction:column;gap:10px;
        transition:transform .16s ease, border-color .16s ease, box-shadow .16s ease}
  .card::before{content:"";position:absolute;inset:0 0 auto 0;height:3px;background:var(--accent,#6a8dff);opacity:.85}
  .card:hover{transform:translateY(-3px);border-color:rgba(255,255,255,.22);box-shadow:0 18px 34px rgba(4,8,22,.55)}
  .top{display:flex;align-items:center;gap:11px}
  .icon{width:38px;height:38px;border-radius:11px;display:grid;place-items:center;flex:none;
        background:color-mix(in srgb,var(--accent,#6a8dff) 22%,transparent);
        border:1px solid color-mix(in srgb,var(--accent) 35%,transparent)}
  .icon svg{width:20px;height:20px;fill:none;stroke:var(--accent,#6a8dff);stroke-width:1.7;
            stroke-linecap:round;stroke-linejoin:round}
  .name{font-size:15px;font-weight:620;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
  .port{margin-left:auto;flex:none;font-size:11.5px;color:var(--muted);font-variant-numeric:tabular-nums;
        border:1px solid var(--line);padding:3px 7px;border-radius:8px;background:rgba(0,0,0,.22)}
  .desc{font-size:12.5px;color:var(--muted);line-height:1.55;min-height:34px;
        display:-webkit-box;-webkit-line-clamp:2;-webkit-box-orient:vertical;overflow:hidden}
  .meta2{font-size:11.5px;color:var(--muted);font-variant-numeric:tabular-nums;
         white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
  /* 卡片上把「打开」用的地址也写出来 —— 网页版原先只有按钮里带着它，
     所以改了 portal.toml 的 url，页面上那行只有 process·binds（内核里的绑定
     地址），看不到自己改的东西生效没有。桌面版一直有这一行（portalpage.cpp）。 */
  .addr{font-size:11.5px;color:var(--text);opacity:.78;font-variant-numeric:tabular-nums;
        white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
  /* gate 卡片地址行是可点的：未解锁先弹密码框，解锁后直接带当前 token 打开 */
  .addr a{color:inherit;text-decoration:none;border-bottom:1px dashed var(--line)}
  .addr a:hover{opacity:1;border-bottom-color:var(--online)}
  .row{display:flex;align-items:center;gap:10px;margin-top:auto}
  .status{display:flex;align-items:center;gap:7px;font-size:12px;color:var(--muted);white-space:nowrap}
  .dot{width:8px;height:8px;border-radius:50%;background:var(--offline)}
  /* 外部地址：不是本机服务，别用"掉线"的红点 */
  .dot.ext{background:var(--muted)}
  .dot.on{background:var(--online);animation:pulse 2.6s ease-out infinite}
  @keyframes pulse{0%{box-shadow:0 0 0 0 rgba(46,229,107,.45)}
                   70%{box-shadow:0 0 0 8px rgba(46,229,107,0)}100%{box-shadow:0 0 0 0 rgba(46,229,107,0)}}
  .acts{margin-left:auto;display:flex;gap:8px;flex-wrap:wrap;justify-content:flex-end}
  .btn{display:inline-flex;align-items:center;gap:6px;font-size:12.5px;font-weight:600;text-decoration:none;
       color:#0b1020;background:var(--accent,#6a8dff);padding:6px 11px;border-radius:9px;border:0;cursor:pointer;
       transition:filter .15s ease}
  .btn:hover{filter:brightness(1.12)}
  .ghost{background:transparent;color:var(--muted);border:1px solid var(--line);font-weight:500;
         padding:6px 10px;border-radius:9px;cursor:pointer;font-size:12.5px}
  .ghost:hover{color:var(--text);border-color:rgba(255,255,255,.25)}
  .btn[disabled],.btn.disabled{opacity:.45;cursor:not-allowed;filter:none}
  /* 性能卡：同一个 .card，只是把大数字放进来 */
  .metric .v{font-size:30px;font-weight:650;margin:-2px 0 0;font-variant-numeric:tabular-nums;
             letter-spacing:.5px}
  .metric .bar{height:7px;border-radius:999px;background:rgba(255,255,255,.09);overflow:hidden}
  .metric .bar i{display:block;height:100%;border-radius:999px;background:var(--accent,#6a8dff);
                 transition:width .4s}
  .metric .bar.warn i{background:#ffb347}
  .metric .bar.bad i{background:#f2555a}
  .metric .detail{font-size:12px;color:var(--muted);line-height:1.55;white-space:pre-line;
                  min-height:32px}
  /* 拖动排序：抓手在卡片右上角 */
  .grip{margin-left:2px;flex:none;width:15px;height:26px;display:grid;place-items:center;
        color:var(--muted);opacity:.32;cursor:grab;touch-action:none;user-select:none}
  .grip svg{width:11px;height:15px;fill:currentColor;stroke:none}
  .card:hover .grip{opacity:.9}
  .grip:active{cursor:grabbing}
  body.dragging-on{user-select:none}
  .card.dragging{opacity:.4;transform:none;border-style:dashed;box-shadow:none}
  .drag-ghost{position:fixed;z-index:60;pointer-events:none;margin:0;opacity:.96;transition:none;
              border-color:color-mix(in srgb,var(--accent,#6a8dff) 60%,transparent);
              box-shadow:0 24px 50px rgba(4,8,22,.6);transform:rotate(.7deg) scale(1.02)}
  .card.drop-before{box-shadow:-9px 0 0 -3px var(--accent,#6a8dff)}
  .card.drop-after{box-shadow:9px 0 0 -3px var(--accent,#6a8dff)}
  .grid.drop-in{outline:2px dashed rgba(255,255,255,.3);outline-offset:8px;border-radius:18px}
  /* 解锁 token 的模态框（照旧门户） */
  .modal{position:fixed;inset:0;display:grid;place-items:center;background:rgba(6,10,22,.62);
    backdrop-filter:blur(6px);opacity:0;pointer-events:none;transition:opacity .18s ease;z-index:50}
  .modal.show{opacity:1;pointer-events:auto}
  .sheet{width:min(420px,92vw);border:1px solid var(--panel-brd);border-radius:16px;
    background:linear-gradient(180deg,rgba(24,32,54,.98),rgba(14,19,34,.98));padding:22px;
    box-shadow:0 30px 60px rgba(0,0,0,.55)}
  .sheet h3{margin:0 0 8px;font-size:15px}
  .sheet p{margin:0 0 14px;font-size:12.5px;color:var(--muted);line-height:1.6}
  .sheet input{width:100%;font-size:14px;padding:10px 12px;border-radius:10px;
    border:1px solid var(--panel-brd);background:rgba(0,0,0,.3);color:var(--text);outline:none}
  .sheet input:focus{border-color:#a98bff}
  .perr{color:#ff9aa0;font-size:12px;min-height:18px;margin:8px 0 2px}
  .sheet .row{display:flex;justify-content:flex-end;gap:8px;margin-top:10px}
  /* 表格 */
  table{width:100%;border-collapse:collapse;font-size:12.5px}
  th,td{text-align:left;padding:9px 10px;border-bottom:1px solid var(--line)}
  th{color:var(--muted);font-weight:600;font-size:11.5px;letter-spacing:.3px}
  td{font-variant-numeric:tabular-nums}
  td.p{color:#7fd1ff;font-family:ui-monospace,SFMono-Regular,Menlo,monospace;white-space:nowrap}
  td.p a{color:inherit;text-decoration:none}
  td.p a:hover{text-decoration:underline dotted}
  td.note{color:var(--muted)}
  footer{margin-top:26px;font-size:12px;color:var(--muted);display:flex;justify-content:space-between;
         gap:12px;flex-wrap:wrap}
  .toast{position:fixed;left:50%;bottom:26px;transform:translateX(-50%) translateY(14px);opacity:0;
         background:rgba(20,26,44,.92);border:1px solid var(--panel-brd);color:var(--text);
         padding:10px 16px;border-radius:11px;font-size:12.5px;transition:opacity .18s ease,transform .18s ease;
         pointer-events:none;z-index:80}
  .toast.show{opacity:1;transform:translateX(-50%) translateY(0)}
  .empty{color:var(--muted);padding:18px 0}
  @media (prefers-reduced-motion:reduce){.card{transition:none}.dot.on{animation:none}.drag-ghost{transform:none}}
</style>
</head>
<body>
<div class="wrap">
  <header>
    <div class="brand">
      <div class="logo" aria-hidden="true">
        <svg viewBox="0 0 24 24"><path d="M4 6h16M4 12h16M4 18h10"/><circle cx="19" cy="18" r="2.4"/></svg>
      </div>
      <div>
        <h1>{{TITLE}}</h1>
        <div class="sub" id="sub">扫描本机监听端口</div>
      </div>
    </div>
    <div class="meta">
      <span class="clock" id="clock">--:--:--</span>
      <span class="pill" id="count">—</span>
      <button class="pill" id="resetOrder" title="把卡片顺序恢复成默认（性能卡在前，服务按端口号）">恢复默认顺序</button>
    </div>
  </header>
  <h2>服务与资源 <span class="hint">按住卡片右上角的抓手可以拖动排序——性能卡也能拖到服务卡片后面，顺序存在工具箱里（换浏览器也一样）</span></h2>
  <section class="grid" id="grid"><div class="empty">加载中…</div></section>
  <h2>端口速查表 <span class="hint">表由扫描生成：只列本机真在监听的端口，名字与用途按进程识别规则现认；服务没在跑的条目不进表（要留着建卡片请用「新增卡片」）· 点端口号会在新标签页打开「本机 IP + 该端口」</span></h2>
  <section><table id="notes"><tr><th>端口</th><th>用途</th><th>说明</th></tr></table></section>
  <footer>
    <span>工具箱自带的服务门户 · 只读（不启停、不改任何服务）</span>
    <span>数据每 10 秒刷新</span>
  </footer>
</div>
<div class="modal" id="pwModal">
  <div class="sheet">
    <h3 id="pwTitle">解锁 token</h3>
    <p>输入本用户（<span id="pwUser">cody</span>）的登录密码。密码只用于这一次校验，不会保存。</p>
    <form id="pwForm" autocomplete="off">
      <input type="password" id="pwInput" placeholder="登录密码" aria-label="登录密码">
      <div class="perr" id="pwErr"></div>
      <div class="row">
        <button type="button" class="ghost" id="pwCancel">取消</button>
        <button type="submit" class="btn" id="pwSubmit">解锁</button>
      </div>
    </form>
  </div>
</div>
<div class="toast" id="toast"></div>
<script>
const ACCENTS = ['#6a8dff','#a98bff','#7fd1ff','#ffd166','#f2836b','#8ce8c1','#ff7ab6','#5ec8ff'];
const STAT_ACCENT = { 'stat/cpu':'#6a8dff', 'stat/mem':'#a98bff', 'stat/disk':'#ffd166' };
const ICON_WEB = '<path d="M12 3a9 9 0 1 0 0 18a9 9 0 0 0 0-18Z"/><path d="M3.6 9h16.8M3.6 15h16.8"/><path d="M12 3c2.4 2.4 3.6 5.4 3.6 9s-1.2 6.6-3.6 9c-2.4-2.4-3.6-5.4-3.6-9S9.6 5.4 12 3Z"/>';
const ICON_PLUG = '<path d="M9 3v5M15 3v5"/><path d="M6 8h12v3a6 6 0 0 1-6 6a6 6 0 0 1-6-6V8Z"/><path d="M12 17v4"/>';
const ICON_POWER = '<path d="M12 3v8"/><path d="M6.5 6.5a8 8 0 1 0 11 0"/>';
const ICON_GAUGE = '<path d="M4 18a8 8 0 1 1 16 0"/><path d="M12 18l4.2-5"/><circle cx="12" cy="18" r="1.6"/>';
const GRIP = '<span class="grip" title="按住拖动可挪位置，顺序存在工具箱里" aria-label="拖动排序"><svg viewBox="0 0 12 16"><circle cx="4" cy="3.2" r="1.25"/><circle cx="8" cy="3.2" r="1.25"/><circle cx="4" cy="8" r="1.25"/><circle cx="8" cy="8" r="1.25"/><circle cx="4" cy="12.8" r="1.25"/><circle cx="8" cy="12.8" r="1.25"/></svg></span>';
let state = null;
let dragging = false;
let unlocked = {};        // 端口 → token（存 sessionStorage，刷新页面不丢，tab 关闭即失效）
try { unlocked = JSON.parse(sessionStorage.getItem('dshTokens') || '{}'); } catch (e) { unlocked = {}; }
function saveUnlocked(){ try { sessionStorage.setItem('dshTokens', JSON.stringify(unlocked)); } catch (e) {} }
let cfgSummary = { ipmi:'', fans:'', power:'' };   // 动作卡片上的状态（查一次更新一次）
let pwSubmit = null;      // 密码模态框当前要执行的动作
function withToken(base, tok, q){
  const sep = base.indexOf('?') >= 0 ? '&' : '?';
  return base + sep + q + '=' + encodeURIComponent(tok);
}
function esc(s){return String(s===undefined||s===null?'':s).replace(/[&<>"']/g,function(c){
  return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c];});}
// 速查表里的端口链接：取当前页面地址里的 IP（或主机名），拼上端口号，点开新标签页。
function portHref(port){
  return location.protocol + '//' + location.hostname + ':' + port + '/';
}
// 一行速查表的端口格可能带多个端口（"5900 / 5901"）或 UDP 后缀（"3306/UDP"），
// 每个端口号都做成链接；认不出的格式就原样显示。
function portCell(label){
  return String(label).split(' / ').map(function(part){
    const m = part.match(/^(\d+)(\/UDP)?$/);
    if (!m) return esc(part);
    const udp = !!m[2];
    const g = (state && state.gate) ? state.gate : null;
    const gated = !udp && g && parseInt(m[1], 10) === g.port;
    const attrs = gated ? ' data-gated-open="' + m[1] + '" title="带当前 token 打开（需要先解锁）"'
                         : ' title="UDP 端口，浏览器打不开，点开只是占位"';
    return '<a href="' + portHref(m[1]) + '" target="_blank" rel="noopener"' + attrs +
           '>' + esc(part) + '</a>';
  }).join(' / ');
}
function accentFor(key){
  let h = 0;
  for (let i=0;i<key.length;i++) h = (h*31 + key.charCodeAt(i)) >>> 0;
  return ACCENTS[h % ACCENTS.length];
}
function pctClass(p){return p>=90?'bad':(p>=75?'warn':'');}
function toast(msg){
  const t = document.getElementById('toast');
  t.textContent = msg; t.classList.add('show');
  clearTimeout(t._h); t._h = setTimeout(function(){ t.classList.remove('show'); }, 1800);
}
function copyText(text){
  if (navigator.clipboard && window.isSecureContext){
    navigator.clipboard.writeText(text).then(function(){ toast('已复制：' + text); },
                                            function(){ fallback(); });
  } else { fallback(); }
  function fallback(){
    const ta = document.createElement('textarea');
    ta.value = text; ta.style.position = 'fixed'; ta.style.opacity = '0';
    document.body.appendChild(ta); ta.select();
    try { document.execCommand('copy'); toast('已复制：' + text); }
    catch (e) { toast('复制失败，请手动选中地址'); }
    ta.remove();
  }
}
function actionBtn(label, act, primary){
  const cls = primary ? 'btn' : 'ghost';
  return '<button class="' + cls + '" data-act="' + act + '">' + label + '</button>';
}
function specialCard(c){
  const kind = c.kind;
  if (kind === 'vm'){
    // QEMU 虚机：状态行 + 开机 / 优雅关机 / 强制停止（都要输密码），
    // 认得出 noVNC 网页控制台时多一个「打开控制台」
    const running = !!c.listening;
    const accent = running ? '#8ce8c1' : '#5b6b7b';
    const vmAttr = ' data-vm="' + esc(c.vmName) + '"';
    let acts = running
      ? '<button class="ghost" data-act="vm:stop"' + vmAttr + '>优雅关机</button>' +
        '<button class="ghost" data-act="vm:force"' + vmAttr + '>强制停止</button>'
      : '<button class="btn" data-act="vm:start"' + vmAttr + '>开机</button>';
    if (c.console){
      acts += running
        ? '<a class="ghost" href="' + esc(c.console) + '" target="_blank" rel="noopener">打开控制台</a>'
        : '<button class="btn disabled" title="虚机没在运行，控制台现在连不上">打开控制台</button>';
    }
    return '<article class="card" data-key="vm/' + esc(c.vmName) + '" style="--accent:' + accent + '">' +
      '<div class="top">' +
        '<div class="icon"><svg viewBox="0 0 24 24">' + ICON_POWER + '</svg></div>' +
        '<div class="name" title="' + esc(c.src || '') + '">' + esc(c.name) + '</div>' +
        '<span class="port">虚机</span>' + GRIP +
      '</div>' +
      '<div class="desc" title="' + esc(c.note) + '">' + esc(c.note) + '</div>' +
      '<div class="meta2" title="' + esc(c.src || '') + '">' + esc(c.state || '') + '</div>' +
      '<div class="row">' +
        '<span class="status"><i class="dot ' + (running ? 'on' : '') + '"></i>' +
          (running ? '运行中' : '已停止') + '</span>' +
        '<span class="acts">' + acts + '</span>' +
      '</div>' +
    '</article>';
  }
  const accent = kind === 'poweroff' ? '#f2836b' : (kind === 'reboot' ? '#ffd166' : '#8ce8c1');
  let inner = '';
  if (kind === 'ipmi' || kind === 'fans' || kind === 'power'){
    const env = (state && state.ipmi) ? state.ipmi : null;
    if (env && env.ok === false){
      // 这台机器没有 IPMI：卡片照样显示（配置还在），但按钮全部换成一句原因
      return '<article class="card" data-key="' + esc(kind) + '" style="--accent:#5b6b7b">' +
        '<div class="top">' +
          '<div class="icon"><svg viewBox="0 0 24 24">' + ICON_POWER + '</svg></div>' +
          '<div class="name">' + esc(c.name) + '</div>' +
          '<span class="port">不可用</span>' + GRIP +
        '</div>' +
        '<div class="desc" title="' + esc(env.reason || '') + '">' +
          esc(env.reason || '这台机器没有检测到 IPMI') + '</div>' +
      '</article>';
    }
    const stat = cfgSummary[kind] || '状态：还没查过';
    let acts = '';
    if (kind === 'ipmi'){
      acts = actionBtn('开机', 'ipmi:on') + actionBtn('关机', 'ipmi:off') +
             actionBtn('重启', 'ipmi:cycle') + actionBtn('定位灯', 'ipmi:identify-on');
    } else if (kind === 'fans'){
      acts = actionBtn('自动', 'fans:mode:0') + actionBtn('低', 'fans:mode:1') +
             actionBtn('中', 'fans:mode:2') + actionBtn('高', 'fans:mode:3');
    } else {
      acts = actionBtn('默认', 'power:mode:0') + actionBtn('最大性能', 'power:mode:1') +
             actionBtn('最小功耗', 'power:mode:2');
    }
    inner = '<div class="meta2">' + esc(stat) + '</div>' +
      '<div class="acts">' + acts + actionBtn('查状态', kind + ':status') + '</div>';
    if (kind === 'fans'){
      inner += '<div class="acts" style="margin-top:6px">' +
        '<input type="number" min="25" max="100" value="30" id="minfanInput" ' +
        'style="width:78px;padding:5px 8px;border-radius:8px;border:1px solid var(--line);' +
        'background:rgba(0,0,0,.3);color:var(--text)">' +
        '<button class="ghost" data-act="fans:minfan">设最低转速</button></div>';
    }
  } else {
    const label = kind === 'poweroff' ? '关机' : '重启';
    inner = '<div class="acts">' + actionBtn(label, kind + ':' + kind, true) + '</div>';
  }
  return '<article class="card" data-key="' + esc(kind) + '" style="--accent:' + accent + '">' +
    '<div class="top">' +
      '<div class="icon"><svg viewBox="0 0 24 24">' + ICON_POWER + '</svg></div>' +
      '<div class="name">' + esc(c.name) + '</div>' +
      '<span class="port">动作</span>' + GRIP +
    '</div>' +
    '<div class="desc" title="' + esc(c.note) + '">' + esc(c.note) + '</div>' +
    inner +
  '</article>';
}
function cardFor(c){
  return (c.kind && c.kind !== 'port') ? specialCard(c) : serviceCard(c);
}
function serviceCard(c){
  const key = c.proto.toLowerCase() + '/' + c.port;
  const accent = accentFor(key);
  const g = (state && state.gate) ? state.gate : null;
  const gated = !!(g && c.port === g.port);
  const tok = gated ? unlocked[c.port] : null;
  const locked = gated && !tok;
  const url = tok ? withToken(c.url, tok, g.query || 'token') : c.url;
  let open;
  if (locked){
    open = '<button class="btn" data-unlock="' + c.port + '">解锁 token</button>';
  } else if (c.web || c.manual){
    open = '<a class="btn" href="' + esc(url) + '" target="_blank" rel="noopener">打开</a>';
  } else {
    open = '<span class="btn disabled" title="识别规则说这个端口不是网页服务">打开</span>';
  }
  let desc = c.note;
  if (gated){
    if (tok) desc = 'token（已解锁，仅本页有效）：' + tok;
    else if (g.available) desc = 'token ' + g.mask + ' · 输密码解锁后「打开」会自动带上 token';
    else desc = 'token 不可用：' + (g.error || '读不到');
  }
  const meta = c.listening ? ((c.process || '归属未知') + ' · ' + (c.binds || '-'))
             : c.external ? '外部地址（本机不检查监听）'
                          : '没有在监听（手动卡片）';
  const stateTxt = c.listening ? '监听中' : (c.external ? '外部链接' : '未监听');
  const dotCls = c.listening ? 'on' : (c.external ? 'ext' : '');
  return '<article class="card" data-key="' + esc(key) + '" style="--accent:' + accent + '">' +
    '<div class="top">' +
      '<div class="icon"><svg viewBox="0 0 24 24">' + (c.web ? ICON_WEB : ICON_PLUG) + '</svg></div>' +
      '<div class="name" title="' + esc(c.name) + '">' + esc(c.name) + '</div>' +
      '<span class="port">' + esc(c.proto) + ' ' + c.port + '</span>' + GRIP +
    '</div>' +
    '<div class="desc" title="' + esc(desc) + '">' + esc(desc) + '</div>' +
    '<div class="meta2" title="' + esc(meta) + '">' + esc(meta) + '</div>' +
    (c.url ? (gated
        ? '<div class="addr"><a data-gated-open="' + c.port + '" href="' + esc(url) + '" title="' +
            (locked ? '先解锁，再自动带当前 token 打开' : '带当前 token 打开') + '">' + esc(c.url) + '</a></div>'
        : '<div class="addr" title="' + esc(c.url) + '">' + esc(c.url) + '</div>') : '') +
    '<div class="row">' +
      '<span class="status"><i class="dot ' + dotCls + '"></i>' + stateTxt + '</span>' +
      '<span class="acts"><button class="ghost" data-copy="' + esc(url) + '">复制</button>' + open + '</span>' +
    '</div>' +
  '</article>';
}
function metricCard(key, title, value, pct, detail, accent){
  const bar = (pct >= 0)
    ? '<div class="bar ' + pctClass(pct) + '"><i style="width:' +
      Math.min(100, Math.max(0, pct)) + '%"></i></div>'
    : '<div class="bar"><i style="width:0"></i></div>';
  return '<article class="card metric" data-key="' + esc(key) + '" style="--accent:' + accent + '">' +
    '<div class="top">' +
      '<div class="icon"><svg viewBox="0 0 24 24">' + ICON_GAUGE + '</svg></div>' +
      '<div class="name">' + esc(title) + '</div>' +
      '<span class="port">资源</span>' + GRIP +
    '</div>' +
    '<div class="v">' + esc(value) + '</div>' + bar +
    '<div class="detail">' + esc(detail) + '</div>' +
    '<div class="row"><span class="status"><i class="dot on"></i>每 10 秒采样</span></div>' +
  '</article>';
}
function buildGrid(s){
  const m = s.metrics || {}, cpu = m.cpu || {}, mem = m.mem || {}, vols = m.vols || [];
  const top = vols[0];
  const statHtml = {
    'stat/cpu': metricCard('stat/cpu', 'CPU 占用',
                           cpu.valid ? (cpu.pct + '%') : '—', cpu.valid ? cpu.pct : -1,
                           (cpu.cores || '?') + ' 核　负载 ' + (cpu.load || '—'), STAT_ACCENT['stat/cpu']),
    'stat/mem': metricCard('stat/mem', '内存',
                           (typeof mem.pct === 'number') ? (mem.pct + '%') : '—',
                           (typeof mem.pct === 'number') ? mem.pct : -1,
                           '已用 ' + (mem.usedText || '—') + ' / ' + (mem.totalText || '—'),
                           STAT_ACCENT['stat/mem']),
    'stat/disk': metricCard('stat/disk', '磁盘（最满的卷）',
                            top ? (top.pct + '%') : '—', top ? top.pct : -1,
                            vols.slice(0,3).map(function(v){ return v.mount + '  ' + v.pct + '%'; }).join('\n') ||
                            '没有找到块设备挂载点', STAT_ACCENT['stat/disk']),
  };
  const byKey = {};
  (s.cards || []).forEach(function(c){
    byKey[(c.kind && c.kind !== 'port') ? c.kind : (c.proto.toLowerCase() + '/' + c.port)] = c;
  });
  // 顺序：先按服务端记的 order 排（性能卡与服务卡混在一起），
  // 没出现在 order 里的（新开的端口、新加的手动卡）按默认序补在后面。
  const seen = {};
  const out = [];
  (s.order || []).forEach(function(k){
    if (statHtml[k]) { out.push(statHtml[k]); seen[k] = 1; }
    else if (byKey[k]) { out.push(cardFor(byKey[k])); seen[k] = 1; }
  });
  ['stat/cpu', 'stat/mem', 'stat/disk'].forEach(function(k){
    if (!seen[k]) { out.push(statHtml[k]); seen[k] = 1; }
  });
  (s.cards || []).forEach(function(c){
    const k = (c.kind && c.kind !== 'port') ? c.kind : (c.proto.toLowerCase() + '/' + c.port);
    if (!seen[k]) { out.push(cardFor(c)); seen[k] = 1; }
  });
  return out;
}
function render(s){
  state = s;
  document.getElementById('sub').textContent =
    '扫描本机监听端口 · ' + s.host + ':' + s.port +
    (s.webOnly ? ' · 只看网页服务' : '');
  document.getElementById('count').textContent =
    ((s.cards || []).length) + ' 个服务 · 3 项资源';
  const grid = document.getElementById('grid');
  const html = buildGrid(s);
  grid.innerHTML = html.length ? html.join('') : '<div class="empty">没有可显示的端口</div>';
  const rows = ['<tr><th>端口</th><th>用途</th><th>说明</th></tr>'];
  (s.notes || []).forEach(function(n){
    rows.push('<tr><td class="p">' + portCell(n.port) + '</td><td>' + esc(n.name) +
              '</td><td class="note">' + esc(n.detail) + '</td></tr>');
  });
  document.getElementById('notes').innerHTML = rows.join('');
}
async function saveOrder(){
  const keys = Array.from(document.querySelectorAll('#grid .card'))
    .map(function(el){ return el.getAttribute('data-key'); });
  try{
    const r = await fetch('api/order', {
      method:'POST', headers:{'Content-Type':'application/json'},
      body: JSON.stringify({ order: keys })
    });
    if (!r.ok) throw new Error('HTTP ' + r.status);
    toast('顺序已保存（换浏览器也一样）');
  }catch(err){
    toast('顺序没保存成功：' + err.message + '（页面刷新后会回到原顺序）');
  }
}
async function load(){
  if (dragging) { setTimeout(load, 1000); return; }
  try{
    const r = await fetch('api/state', {cache:'no-store'});
    if (!r.ok) throw new Error('HTTP ' + r.status);
    render(await r.json());
  }catch(err){
    document.getElementById('sub').textContent = '刷新失败：' + err.message + '（会自动重试）';
  }
  setTimeout(load, 10000);
}
document.addEventListener('click', function(e){
  const b = e.target.closest('[data-copy]');
  if (b) { copyText(b.getAttribute('data-copy')); return; }
  const go = e.target.closest('[data-gated-open]');
  if (go) {
    const port = parseInt(go.getAttribute('data-gated-open'), 10);
    const g = (state && state.gate) || {};
    const c = (state.cards || []).find(function(x){ return x.port === port; });
    const base = c ? c.url : go.getAttribute('href');
    if (unlocked[port]) {
      window.open(withToken(base, unlocked[port], g.query || 'token'), '_blank');
      return;
    }
    openPw('解锁 ' + port + ' 的 token', async function(pw){
      const r = await fetch('api/dsh/token', {
        method: 'POST', headers: {'Content-Type':'application/json'},
        body: JSON.stringify({ password: pw })
      });
      const d = await r.json().catch(function(){ return {}; });
      if (!r.ok) throw new Error(d.error || ('HTTP ' + r.status));
      unlocked[port] = d.token; saveUnlocked(); render(state);
      window.open(withToken(base, d.token, g.query || 'token'), '_blank');
      toast('已解锁并打开：地址自动带上了当前 token');
    });
    return;
  }
  const u = e.target.closest('[data-unlock]');
  if (u) {
    const port = parseInt(u.getAttribute('data-unlock'), 10);
    openPw('解锁 ' + port + ' 的 token', async function(pw){
      const r = await fetch('api/dsh/token', {
        method: 'POST', headers: {'Content-Type':'application/json'},
        body: JSON.stringify({ password: pw })
      });
      const d = await r.json().catch(function(){ return {}; });
      if (r.status === 401) throw new Error(d.error || '密码不对');
      if (!r.ok) throw new Error(d.error || ('HTTP ' + r.status));
      unlocked[port] = d.token; saveUnlocked();
      render(state);
      toast('已解锁：卡片里的「打开」会带上 token');
    });
    return;
  }
  const a = e.target.closest('[data-act]');
  if (a) {
    let act = a.getAttribute('data-act');
    if (act === 'fans:minfan'){
      const inp = document.getElementById('minfanInput');
      const v = inp ? parseInt(inp.value, 10) : NaN;
      if (!(v >= 25 && v <= 100)) { toast('最低转速要 25..100'); return; }
      act += ':' + v;
    }
    doAction(act, a.getAttribute('data-vm') || '');
    return;
  }
  if (e.target.id === 'pwCancel' ||
      e.target === document.getElementById('pwModal')) closePw();
});
/* ── 密码模态框：解锁 token 和破坏性动作共用 ── */
function openPw(title, onSubmit){
  pwSubmit = onSubmit;
  const g = (state && state.gate) ? state.gate : {};
  document.getElementById('pwTitle').textContent = title || '输入登录密码';
  document.getElementById('pwUser').textContent = g.user || 'cody';
  document.getElementById('pwErr').textContent = '';
  document.getElementById('pwInput').value = '';
  document.getElementById('pwModal').classList.add('show');
  setTimeout(function(){ document.getElementById('pwInput').focus(); }, 60);
}
function closePw(){ document.getElementById('pwModal').classList.remove('show'); pwSubmit = null; }
document.getElementById('pwForm').addEventListener('submit', async function(e){
  e.preventDefault();
  const pw = document.getElementById('pwInput').value;
  const errEl = document.getElementById('pwErr');
  if (!pw) { errEl.textContent = '请输入密码'; return; }
  if (!pwSubmit) { errEl.textContent = '没有待执行的动作'; return; }
  try{
    await pwSubmit(pw);
    closePw();
  }catch(err){
    errEl.textContent = err.message || String(err);
  }
});
/* ── 动作卡片：IPMI / 关机 / 重启 ── */
const ACTION_LABEL = {
  'ipmi:on':'开机', 'ipmi:off':'关机', 'ipmi:cycle':'重启',
  'ipmi:identify-on':'定位灯', 'ipmi:status':'查状态',
  'fans:mode:0':'风扇档 → 自动', 'fans:mode:1':'风扇档 → 低',
  'fans:mode:2':'风扇档 → 中', 'fans:mode:3':'风扇档 → 高',
  'fans:minfan':'设最低转速', 'fans:status':'查状态',
  'power:mode:0':'ThermalProfile → 默认', 'power:mode:1':'ThermalProfile → 最大性能',
  'power:mode:2':'ThermalProfile → 最小功耗', 'power:status':'查状态',
  'poweroff:poweroff':'关机', 'reboot:reboot':'重启',
  'vm:start':'开机', 'vm:stop':'优雅关机', 'vm:force':'强制停止'
};
async function runAction(kind, verb, value, pw, name){
  const body = { kind: kind, verb: verb, password: pw };
  if (value >= 0) body.value = value;
  if (name) body.name = name;
  const r = await fetch('api/action', {
    method: 'POST', headers: {'Content-Type':'application/json'},
    body: JSON.stringify(body)
  });
  const d = await r.json().catch(function(){ return {}; });
  if (r.status === 401) throw new Error(d.error || '密码不对');
  if (!r.ok) throw new Error(d.error || ('HTTP ' + r.status));
  if (verb === 'status'){
    cfgSummary[kind] = '状态：' + (d.summary || '未知');
    render(state);
    toast(d.summary || '已读取');
  } else {
    toast('已执行：' + (ACTION_LABEL[kind + ':' + verb + (value >= 0 ? ':' + value : '')] || verb));
    if (kind === 'fans' || kind === 'power') setTimeout(function(){ runAction(kind, 'status', -1, '').catch(function(){}); }, 1500);
    // 虚机：状态是扫出来的，稍等一下重拉一次，卡片自己变
    if (kind === 'vm') setTimeout(function(){ load().catch(function(){}); }, 900);
  }
}
async function doAction(act, name){
  const parts = act.split(':');
  const kind = parts[0], verb = parts[1];
  const value = parts.length > 2 ? parseInt(parts[2], 10) : -1;
  let label = ACTION_LABEL[kind + ':' + verb + (value >= 0 ? ':' + value : '')] || act;
  if (kind === 'vm' && name) label += '虚机「' + name + '」';
  if (verb === 'status'){
    try{ await runAction(kind, verb, -1, ''); }catch(err){ toast('查不到状态：' + err.message); }
    return;
  }
  let ask = '确认执行「' + label + '」？';
  if (kind === 'vm' && verb === 'stop')
    ask = '给客户机发一次电源键（system_powerdown），让它自己走关机流程。\n\n确认优雅关机虚机「' + name + '」？';
  if (kind === 'vm' && verb === 'force')
    ask = '强制停止相当于拔电源：先 SIGTERM，5 秒不走再 SIGKILL，\n客户机里没保存的东西会丢。\n\n确认强制停止虚机「' + name + '」？';
  if (!confirm(ask)) return;
  openPw('执行「' + label + '」', async function(pw){ await runAction(kind, verb, value, pw, name); });
}
document.getElementById('resetOrder').addEventListener('click', async function(){
  try{
    const r = await fetch('api/order', {method:'POST', headers:{'Content-Type':'application/json'},
                                        body: JSON.stringify({ order: [] })});
    if (!r.ok) throw new Error('HTTP ' + r.status);
    toast('已恢复默认顺序');
  }catch(err){ toast('恢复失败：' + err.message); }
  await load();
});
/* ── 拖动排序：Pointer Events（鼠标/触屏同一套），松手后 POST 顺序 ── */
function clearMarks(){
  document.querySelectorAll('.drop-before,.drop-after,.drop-in').forEach(function(el){
    el.classList.remove('drop-before','drop-after','drop-in');
  });
}
let dg = null;
document.addEventListener('pointerdown', function(e){
  const grip = e.target.closest('.grip');
  if (!grip) return;
  const card = grip.closest('.card');
  if (!card) return;
  e.preventDefault();
  dragging = true;
  const r = card.getBoundingClientRect();
  const ghost = card.cloneNode(true);
  ghost.querySelectorAll('[id]').forEach(function(el){ el.removeAttribute('id'); });
  ghost.classList.add('drag-ghost');
  ghost.style.cssText += ';width:' + r.width + 'px;height:' + r.height + 'px;left:' + r.left + 'px;top:' + r.top + 'px';
  document.body.appendChild(ghost);
  card.classList.add('dragging');
  document.body.classList.add('dragging-on');
  dg = { card: card, ghost: ghost, dx: e.clientX - r.left, dy: e.clientY - r.top, target: null };
});
document.addEventListener('pointermove', function(e){
  if (!dg) return;
  dg.ghost.style.left = (e.clientX - dg.dx) + 'px';
  dg.ghost.style.top  = (e.clientY - dg.dy) + 'px';
  clearMarks();
  dg.target = null;
  const under = document.elementsFromPoint(e.clientX, e.clientY);
  const other = under.find(function(el){
    return el.classList && el.classList.contains('card') && el !== dg.card && el.parentElement;
  });
  const overSelf = under.some(function(el){ return el === dg.card || (el.closest && el.closest('.card') === dg.card); });
  if (other){
    const rr = other.getBoundingClientRect();
    const before = (e.clientX - rr.left) < rr.width / 2;
    other.classList.add(before ? 'drop-before' : 'drop-after');
    dg.target = { ref: other, before: before };
  } else if (!overSelf){
    const g = under.find(function(el){ return el.id === 'grid'; });
    if (g){ g.classList.add('drop-in'); dg.target = { ref: null, before: true }; }
  }
});
function endDrag(commit){
  if (!dg) return;
  const wasDragging = dg;
  clearMarks();
  wasDragging.card.classList.remove('dragging');
  wasDragging.ghost.remove();
  document.body.classList.remove('dragging-on');
  dg = null;
  dragging = false;
  if (commit && wasDragging.target){
    const grid = document.getElementById('grid');
    if (wasDragging.target.ref) grid.insertBefore(wasDragging.card,
        wasDragging.target.before ? wasDragging.target.ref : wasDragging.target.ref.nextSibling);
    else grid.appendChild(wasDragging.card);
    saveOrder();
  }
}
document.addEventListener('pointerup', function(){ endDrag(true); });
document.addEventListener('pointercancel', function(){ endDrag(false); });
window.addEventListener('blur', function(){ endDrag(false); });
setInterval(function(){
  const d = new Date();
  const p = function(n){ return String(n).padStart(2,'0'); };
  document.getElementById('clock').textContent = p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds());
}, 1000);
load();
</script>
</body>
</html>)HTML";
} // namespace PortalWeb
#endif // PORTALWEBHTML_H
