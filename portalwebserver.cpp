#include "portalwebserver.h"

#include "portalservice.h"

#include <QDateTime>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include <QTimer>

namespace {

const char *kIndexHtml = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>服务门户 · 工具箱</title>
<style>
:root{--bg:#0b0f14;--surface:#131a23;--surface2:#1a2430;--border:#26333f;--borderHi:#33475b;
--text:#e6edf3;--dim:#8b9bab;--mute:#5b6b7b;--accent:#38bdf8;--ok:#4ade80;--warn:#fbbf24;--bad:#f87171}
*{box-sizing:border-box}
body{margin:0;background:radial-gradient(1200px 600px at 20% -10%,#12202e 0%,var(--bg) 60%);
color:var(--text);font:14px/1.55 "Noto Sans CJK SC","Source Han Sans SC",system-ui,sans-serif;
min-height:100vh}
header{padding:26px 32px 6px;display:flex;align-items:baseline;gap:14px;flex-wrap:wrap}
h1{margin:0;font-size:23px;letter-spacing:.5px}
.sub{color:var(--mute);font-size:13px}
main{padding:0 32px 36px}
h2{font-size:15px;margin:26px 0 10px;font-weight:600}
h2 .hint{color:var(--mute);font-weight:400;font-size:12px;margin-left:8px}
.metrics{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:12px;margin-top:8px}
.metric{background:var(--surface);border:1px solid var(--border);border-radius:12px;padding:14px}
.metric .t{color:var(--mute);font-size:12px}
.metric .v{font-size:26px;font-weight:700;margin:2px 0 4px}
.metric .d{color:var(--dim);font-size:12px;white-space:pre-line}
.bar{height:8px;background:#0e141b;border-radius:4px;overflow:hidden;margin:4px 0 8px}
.bar i{display:block;height:100%;background:var(--accent);border-radius:4px;transition:width .4s}
.bar.warn i{background:var(--warn)}.bar.bad i{background:var(--bad)}
.cards{display:grid;grid-template-columns:repeat(auto-fill,minmax(280px,1fr));gap:12px}
.card{background:var(--surface);border:1px solid var(--border);border-radius:12px;
padding:14px;display:flex;flex-direction:column;gap:5px}
.card:hover{border-color:var(--borderHi)}
.card .top{display:flex;align-items:flex-start;justify-content:space-between;gap:8px}
.card .name{font-weight:600;font-size:15px;word-break:break-word}
.pill{font:11px/1.7 ui-monospace,SFMono-Regular,Menlo,monospace;color:var(--accent);
border:1px solid var(--borderHi);border-radius:999px;padding:0 8px;white-space:nowrap}
.pill.off{color:var(--warn);border-color:#5a4a1e}
.card .meta{color:var(--mute);font-size:12px;word-break:break-all}
.card .url{color:var(--dim);font:12px ui-monospace,SFMono-Regular,Menlo,monospace;word-break:break-all}
.card .acts{display:flex;gap:8px;margin-top:2px}
a.btn,button.btn{font:12px/1.5 inherit;color:var(--text);background:var(--surface2);
border:1px solid var(--border);border-radius:8px;padding:2px 10px;cursor:pointer;text-decoration:none}
a.btn:hover,button.btn:hover{background:#202d3b;border-color:var(--borderHi)}
button.btn:disabled{color:var(--mute);background:var(--surface);cursor:default}
table{width:100%;border-collapse:collapse;font-size:13px;background:var(--surface);
border:1px solid var(--border);border-radius:12px;overflow:hidden}
th,td{text-align:left;padding:7px 12px;border-bottom:1px solid var(--border)}
th{color:var(--mute);font-weight:600;font-size:12px}
tr:last-child td{border-bottom:none}
td.p{color:var(--accent);font-family:ui-monospace,SFMono-Regular,Menlo,monospace;white-space:nowrap}
footer{color:var(--mute);font-size:12px;padding:0 32px 26px}
.empty{color:var(--mute);padding:14px 0}
#toast{position:fixed;left:50%;bottom:26px;transform:translateX(-50%);background:#1a2430;
border:1px solid var(--borderHi);color:var(--text);padding:7px 14px;border-radius:10px;
font-size:13px;opacity:0;transition:opacity .2s;pointer-events:none}
#toast.on{opacity:1}
@media(max-width:640px){header,main,footer{padding-left:16px;padding-right:16px}}
</style>
</head>
<body>
<header>
  <h1>服务门户</h1>
  <div class="sub" id="meta">加载中…</div>
</header>
<main>
  <section class="metrics" id="metrics"></section>

  <h2>服务入口 <span class="hint">扫描本机监听端口；名字与用途来自工具箱那份端口表</span></h2>
  <section class="cards" id="cards"><div class="empty">加载中…</div></section>

  <h2>端口速查表</h2>
  <section><table id="notes"><tr><th>端口</th><th>用途</th><th>说明</th></tr></table></section>
</main>
<footer>工具箱自带的服务门户（只读：不启停、不改任何服务）· 数据每 10 秒刷新</footer>
<div id="toast"></div>
<script>
function esc(s){return String(s===undefined||s===null?'':s).replace(/[&<>"']/g,function(c){
  return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c];});}
function pctClass(p){return p>=90?'bad':(p>=75?'warn':'');}
function mcard(t,v,d,pct){
  const bar = (pct>=0) ? '<div class="bar '+pctClass(pct)+'"><i style="width:'+Math.min(100,Math.max(0,pct))+'%"></i></div>' : '';
  return '<div class="metric"><div class="t">'+esc(t)+'</div><div class="v">'+esc(v)+'</div>'+bar+
         '<div class="d">'+esc(d)+'</div></div>';
}
function cardHtml(c){
  const url=c.url||'';
  const open = c.web
    ? '<a class="btn" href="'+esc(url)+'" target="_blank" rel="noopener">打开</a>'
    : '<button class="btn" disabled title="端口表里这个不是网页服务">打开</button>';
  const meta = c.listening ? ((c.process||'归属未知')+' · '+(c.binds||'-'))
                           : '没有在监听（手动卡片）';
  return '<article class="card"><div class="top"><div class="name">'+esc(c.name)+'</div>'+
         '<span class="pill '+(c.listening?'':'off')+'">'+esc(c.proto)+' '+c.port+'</span></div>'+
         '<div class="meta">'+esc(meta)+'</div>'+
         '<div class="url">'+esc(url)+'</div>'+
         '<div class="acts"><button class="btn" data-copy="'+esc(url)+'">复制</button>'+open+'</div></article>';
}
function render(s){
  document.getElementById('meta').textContent =
    '扫描到 '+(s.cards||[]).length+' 个服务 · '+s.takenAt+' · '+s.host+':'+s.port;
  var m=s.metrics||{}, cpu=m.cpu||{}, mem=m.mem||{}, vols=m.vols||[];
  var top=vols[0];
  document.getElementById('metrics').innerHTML =
      mcard('CPU 占用', cpu.valid?(cpu.pct+'%'):'—',
            (cpu.cores||'?')+' 核　负载 '+(cpu.load||'—'), cpu.valid?cpu.pct:-1)
    + mcard('内存', (typeof mem.pct==='number')?(mem.pct+'%'):'—',
            '已用 '+(mem.usedText||'—')+' / '+(mem.totalText||'—'),
            (typeof mem.pct==='number')?mem.pct:-1)
    + mcard('磁盘（最满的卷）', top?(top.pct+'%'):'—',
            vols.slice(0,3).map(function(v){return v.mount+'  '+v.pct+'%';}).join('\n')||'没有找到块设备挂载点',
            top?top.pct:-1);

  var cards=s.cards||[];
  document.getElementById('cards').innerHTML = cards.length
    ? cards.map(cardHtml).join('')
    : '<div class="empty">没有可显示的端口：检查一下过滤条件，或者刷新页面。</div>';

  var rows=['<tr><th>端口</th><th>用途</th><th>说明</th></tr>'];
  (s.notes||[]).forEach(function(n){
    rows.push('<tr><td class="p">'+esc(n.port)+'</td><td>'+esc(n.name)+'</td><td>'+esc(n.detail)+'</td></tr>');
  });
  document.getElementById('notes').innerHTML=rows.join('');
}
function toast(msg){
  var t=document.getElementById('toast');
  t.textContent=msg; t.classList.add('on');
  clearTimeout(t._h); t._h=setTimeout(function(){t.classList.remove('on');},1600);
}
function copyText(text){
  // 局域网是 http，navigator.clipboard 需要安全上下文（https/localhost），
  // 所以退回 execCommand —— 老办法，但在 http 下真能用。
  if(navigator.clipboard && window.isSecureContext){
    navigator.clipboard.writeText(text).then(function(){toast('已复制');},function(){fallback();});
  } else { fallback(); }
  function fallback(){
    var ta=document.createElement('textarea');
    ta.value=text; ta.style.position='fixed'; ta.style.opacity='0';
    document.body.appendChild(ta); ta.select();
    try{ document.execCommand('copy'); toast('已复制'); }
    catch(e){ toast('复制失败，请手动选中地址'); }
    ta.remove();
  }
}
document.addEventListener('click',function(e){
  var b=e.target.closest('[data-copy]');
  if(b){ copyText(b.getAttribute('data-copy')); }
});
async function load(){
  try{
    var r=await fetch('api/state',{cache:'no-store'});
    if(!r.ok) throw new Error('HTTP '+r.status);
    render(await r.json());
  }catch(err){
    document.getElementById('meta').textContent='刷新失败：'+err.message+'（每秒重试）';
    setTimeout(load,1000); return;
  }
  setTimeout(load,10000);
}
load();
</script>
</body>
</html>)HTML";

} // namespace

PortalWebServer::PortalWebServer(PortalData *data, QObject *parent)
    : QObject(parent), m_data(data)
{
    connect(&m_server, &QTcpServer::newConnection, this, &PortalWebServer::onNewConnection);

    m_retry = new QTimer(this);
    m_retry->setInterval(5000);
    connect(m_retry, &QTimer::timeout, this, [this]() {
        if (m_server.isListening()) { m_retry->stop(); return; }
        start(m_port);           // 端口腾出来了就接管
    });
}

bool PortalWebServer::start(quint16 port)
{
    m_port = port ? port : 8088;
    if (m_server.isListening()) m_server.close();

    if (m_server.listen(QHostAddress::Any, m_port)) {
        m_lastError.clear();
        m_retry->stop();
        return true;
    }
    m_lastError = m_server.errorString();
    m_retry->start();
    return false;
}

void PortalWebServer::stop()
{
    m_retry->stop();
    m_server.close();
}

QString PortalWebServer::url() const
{
    return QString("http://%1:%2").arg(PortalData::localHost()).arg(int(m_port));
}

void PortalWebServer::ensureFresh()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastRefreshMs < 3000) return;
    m_lastRefreshMs = now;
    m_data->reloadConfig();       // 卡片配置可能刚被改过
    m_data->refresh(false);       // 网页版只列 TCP（UDP 没有"入口"可言）
}

void PortalWebServer::onNewConnection()
{
    while (QTcpSocket *sock = m_server.nextPendingConnection()) {
        sock->setProperty("req", QByteArray());
        auto onReady = [this, sock]() {
            QByteArray req = sock->property("req").toByteArray();
            req += sock->readAll();
            if (req.size() > 16384) { sock->abort(); return; }   // 只处理请求头
            sock->setProperty("req", req);
            if (!req.contains("\r\n\r\n")) return;
            handleRequest(sock, req);
        };
        connect(sock, &QTcpSocket::readyRead, this, onReady);
        connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        // 请求可能在 connect 之前就已经到了缓冲区里 —— 那样 readyRead 不会再发
        // 一次，只在信号里处理会让连接一直挂着直到客户端超时（实测就是这么卡的）。
        if (sock->bytesAvailable() > 0) onReady();
    }
}

void PortalWebServer::handleRequest(QTcpSocket *sock, const QByteArray &head)
{
    const QByteArray firstLine = head.left(head.indexOf("\r\n"));
    const QList<QByteArray> parts = firstLine.split(' ');
    const QByteArray method = parts.value(0);
    QByteArray path = parts.value(1);
    const int q = path.indexOf('?');
    if (q >= 0) path = path.left(q);

    m_served++;
    m_lastRequestAt = QDateTime::currentDateTime().toString("HH:mm:ss");

    if (method != "GET") {
        respond(sock, 405, "text/plain; charset=utf-8", "只支持 GET");
        return;
    }

    if (path == "/" || path == "/index.html") {
        respond(sock, 200, "text/html; charset=utf-8", indexHtml());
    } else if (path == "/api/state") {
        respond(sock, 200, "application/json; charset=utf-8", stateJson());
    } else if (path == "/healthz") {
        respond(sock, 200, "text/plain; charset=utf-8", "ok");
    } else if (path == "/favicon.ico") {
        respond(sock, 204, "text/plain", QByteArray());
    } else {
        respond(sock, 404, "text/plain; charset=utf-8", "没有这个地址：" + path);
    }
}

void PortalWebServer::respond(QTcpSocket *sock, int code, const QByteArray &type,
                              const QByteArray &body)
{
    const char *reason = code == 200 ? "OK" : code == 204 ? "No Content"
                      : code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed"
                      : "Error";
    QByteArray out = "HTTP/1.1 " + QByteArray::number(code) + " " + reason + "\r\n";
    out += "Content-Type: " + type + "\r\n";
    out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    out += "Cache-Control: no-store\r\n";
    out += "Connection: close\r\n\r\n";
    out += body;
    sock->write(out);
    sock->disconnectFromHost();       // 数据会先 flush 再断开
}

QByteArray PortalWebServer::indexHtml() const
{
    return QByteArray(kIndexHtml);
}

QByteArray PortalWebServer::stateJson()
{
    ensureFresh();
    const PortalMetrics m = m_data->sampleMetrics();
    const QVector<PortalCard> cards = m_data->cards();

    QJsonArray cardArr;
    for (const PortalCard &c : cards) {
        if (c.hidden) continue;
        QJsonObject o;
        o["port"] = int(c.port);
        o["proto"] = c.protoText();
        o["name"] = c.name;
        o["note"] = c.note;
        o["url"] = c.url;
        o["process"] = c.process;
        o["binds"] = c.binds;
        o["web"] = c.web;
        o["known"] = c.known;
        o["listening"] = c.listening;
        o["manual"] = c.manual;
        cardArr.append(o);
    }

    QJsonObject cpu;
    cpu["valid"] = m.cpuValid;
    cpu["pct"] = m.cpuPct;
    cpu["cores"] = m.cores;
    cpu["load"] = m.load;

    QJsonObject mem;
    mem["pct"] = m.memTotal > 0 ? m.memPct : -1;
    mem["totalText"] = PortalData::humanBytes(m.memTotal);
    mem["usedText"] = PortalData::humanBytes(m.memTotal - m.memAvailable);

    QJsonArray volArr;
    for (const PortalMetrics::Vol &v : m.vols) {
        QJsonObject o;
        o["mount"] = v.mount;
        o["pct"] = v.pct;
        o["totalText"] = PortalData::humanBytes(v.total);
        o["freeText"] = PortalData::humanBytes(v.free);
        volArr.append(o);
    }

    QJsonObject metrics;
    metrics["cpu"] = cpu;
    metrics["mem"] = mem;
    metrics["vols"] = volArr;
    if (!m.error.isEmpty()) metrics["error"] = m.error;

    QJsonArray noteArr;
    for (const Ports::PortNote &n : Ports::portNotes()) {
        QJsonObject o;
        o["port"] = n.portLabel;
        o["name"] = n.name;
        o["detail"] = n.detail;
        noteArr.append(o);
    }

    QJsonObject root;
    root["host"] = PortalData::localHost();
    root["port"] = int(m_port);
    root["takenAt"] = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss");
    root["cards"] = cardArr;
    root["metrics"] = metrics;
    root["notes"] = noteArr;

    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}
