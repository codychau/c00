#include "portalwebserver.h"

#include "portalactions.h"
#include "portalgate.h"
#include "portalservice.h"
#include "portalwebhtml.h"

#include <QRegularExpression>

#include <QDateTime>
#include <QDateTime>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include <QTimer>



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
    return QString("http://%1:%2").arg(m_data ? m_data->host() : PortalData::detectHost())
        .arg(int(m_port));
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
    const int headEnd = head.indexOf("\r\n\r\n");
    if (headEnd < 0) return;                       // 请求头还没收齐
    const QByteArray header = head.left(headEnd);
    const QByteArray body = head.mid(headEnd + 4);

    const QByteArray firstLine = header.left(header.indexOf("\r\n"));
    const QList<QByteArray> parts = firstLine.split(' ');
    const QByteArray method = parts.value(0);
    QByteArray path = parts.value(1);
    const int q = path.indexOf('?');
    if (q >= 0) path = path.left(q);

    // POST 要先等 body 收齐（readyRead 会带着累积的请求再进来一次）
    int want = 0;
    for (const QByteArray &line : header.split('\n')) {
        const QByteArray l = line.trimmed();
        if (l.toLower().startsWith("content-length:"))
            want = l.mid(15).trimmed().toInt();
    }
    if (method == "POST" && body.size() < want) return;

    m_served++;
    m_lastRequestAt = QDateTime::currentDateTime().toString("HH:mm:ss");

    if (method == "POST" && path == "/api/order") {
        // 拖动排序的落库接口。只接受 "tcp/8088" 这种键，别的字一律当失败 ——
        // 这个接口会把里面的东西写进 portal.toml，不做白名单就是给自己开一个
        // 任意写配置的洞。
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
            respond(sock, 400, "application/json; charset=utf-8",
                    R"({"ok":false,"error":"body 不是合法 JSON 对象"})");
            return;
        }
        const QJsonArray arr = doc.object().value("order").toArray();
        if (arr.size() > 500) {
            respond(sock, 400, "application/json; charset=utf-8",
                    R"({"ok":false,"error":"order 太长了"})");
            return;
        }
        // 服务卡是 "tcp/8088"，性能卡是 "stat/cpu|mem|disk"，动作卡是不带端口
        // 的类型名（ipmi / fans / power / poweroff / reboot），虚机卡是
        // "vm/<虚机名>" —— 别的都不认。
        static const QRegularExpression keyRe(QStringLiteral(
            "^(tcp|udp)/[0-9]{1,5}$|^stat/(cpu|mem|disk)$"
            "|^(ipmi|fans|power|poweroff|reboot)$|^vm/[A-Za-z0-9_.:\\-]{1,80}$"));
        QStringList keys;
        for (const QJsonValue &v : arr) {
            const QString key = v.toString();
            if (!keyRe.match(key).hasMatch()) {
                QJsonObject err;
                err["ok"] = false;
                err["error"] = QString("非法键：%1（只接受 tcp/端口、udp/端口、"
                                       "stat/资源、动作卡类型 和 vm/虚机名）")
                                   .arg(key);
                respond(sock, 400, "application/json; charset=utf-8",
                        QJsonDocument(err).toJson(QJsonDocument::Compact));
                return;
            }
            if (!keys.contains(key)) keys << key;   // 去重，顺序以第一次出现为准
        }
        m_data->store().setOrder(keys);
        if (!m_data->store().save()) {
            respond(sock, 500, "application/json; charset=utf-8",
                    R"({"ok":false,"error":"写不进 portal.toml"})");
            return;
        }
        m_data->reloadConfig();
        m_data->refresh(false);
        emit orderChanged();
        QJsonObject ok;
        ok["ok"] = true;
        ok["count"] = keys.size();
        respond(sock, 200, "application/json; charset=utf-8",
                QJsonDocument(ok).toJson(QJsonDocument::Compact));
        return;
    }

    // 打码 token：不需要密码，只露前 4 后 4
    if (method == "GET" && path == "/api/dsh/mask") {
        const Gate::TokenInfo ti = Gate::tokenFor(63569);
        QJsonObject o;
        o["available"] = ti.ok;
        if (ti.ok) {
            o["mask"] = ti.mask;
            o["len"] = ti.len;
        } else {
            o["error"] = ti.error;
        }
        respond(sock, ti.ok ? 200 : 503, "application/json; charset=utf-8",
                QJsonDocument(o).toJson(QJsonDocument::Compact));
        return;
    }

    // 解锁 token：密码校验在工具箱里（宿主 /etc/shadow，兜底门户 htpasswd）
    if (method == "POST" && path == "/api/dsh/token") {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (m_pwFails >= 5 && now - m_pwFirstFailMs < 60000) {
            respond(sock, 429, "application/json; charset=utf-8",
                    R"({"ok":false,"error":"密码错误次数太多，等一分钟再试"})");
            return;
        }
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
        const QString pw = doc.isObject()
                               ? doc.object().value("password").toString() : QString();
        if (perr.error != QJsonParseError::NoError || pw.isEmpty()) {
            respond(sock, 400, "application/json; charset=utf-8",
                    R"({"ok":false,"error":"要一个 password 字段"})");
            return;
        }
        const QString user = m_data->store().gateUser();
        QString err;
        if (!Gate::verifyPassword(user, pw, &err)) {
            if (m_pwFails == 0) m_pwFirstFailMs = now;
            ++m_pwFails;
            QJsonObject o;
            o["ok"] = false;
            o["error"] = err;
            respond(sock, 401, "application/json; charset=utf-8",
                    QJsonDocument(o).toJson(QJsonDocument::Compact));
            return;
        }
        m_pwFails = 0;
        const Gate::TokenInfo ti = Gate::tokenFor(63569);
        if (!ti.ok) {
            QJsonObject o;
            o["ok"] = false;
            o["error"] = ti.error;
            respond(sock, 503, "application/json; charset=utf-8",
                    QJsonDocument(o).toJson(QJsonDocument::Compact));
            return;
        }
        QJsonObject o;
        o["ok"] = true;
        o["token"] = ti.token;
        respond(sock, 200, "application/json; charset=utf-8",
                QJsonDocument(o).toJson(QJsonDocument::Compact));
        return;
    }

    // 动作卡片：IPMI 电源 / 定位灯 / 主机关机 / 重启
    if (method == "POST" && path == "/api/action") {
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
            respond(sock, 400, "application/json; charset=utf-8", R"({"ok":false,"error":"要 JSON"})");
            return;
        }
        const QJsonObject in = doc.object();
        const QString kind = in.value("kind").toString();
        const QString verb = in.value("verb").toString();
        const QString pw = in.value("password").toString();
        const int value = in.value("value").toInt(-1);

        // 只认这几种，别的一律拒
        const bool isIpmi = kind == "ipmi";
        const bool isFans = kind == "fans";
        const bool isPower = kind == "power";
        const bool isHost = kind == "poweroff" || kind == "reboot";
        const bool isVm = kind == "vm";
        if (!isIpmi && !isFans && !isPower && !isHost && !isVm) {
            respond(sock, 400, "application/json; charset=utf-8",
                    R"({"ok":false,"error":"不认识的卡片类型"})");
            return;
        }
        // 虚机开关机都是"改变机器状态"级别的动作，和 IPMI / 主机关机同规则：
        // 要密码。运行状态本身在 /api/state 里每次刷新自动带，没有 status 这一说。
        if (isVm) {
            const QString vmName = in.value("name").toString().trimmed();
            if (vmName.isEmpty()) {
                respond(sock, 400, "application/json; charset=utf-8",
                        R"({"ok":false,"error":"虚机动作要带 name（哪一台虚机）"})");
                return;
            }
        }

        // 读状态免密（和旧门户一样）；其它都会改变机器状态 → 要密码
        if (verb == "status") {
            QString summary, fans, power, err;
            bool ok = false;
            if (isIpmi) {
                ok = PortalAct::ipmiStatus(&summary, &err, 6000);
            } else if (isFans || isPower) {
                ok = PortalAct::ipmiCfg(&fans, &power, &err, 20000);
                if (ok) summary = isFans ? fans : power;
            } else {
                err = QStringLiteral("这张卡片没有状态可查");
            }
            QJsonObject o;
            o["ok"] = ok;
            if (!err.isEmpty()) o["error"] = err;
            if (!summary.isEmpty()) o["summary"] = summary;
            respond(sock, ok ? 200 : 500, "application/json; charset=utf-8",
                    QJsonDocument(o).toJson(QJsonDocument::Compact));
            return;
        }

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (m_pwFails >= 5 && now - m_pwFirstFailMs < 60000) {
            respond(sock, 429, "application/json; charset=utf-8",
                    R"({"ok":false,"error":"密码错误次数太多，等一分钟再试"})");
            return;
        }
        const QString user = m_data->store().gateUser();
        QString err;
        if (!Gate::verifyPassword(user, pw, &err)) {
            if (m_pwFails == 0) m_pwFirstFailMs = now;
            ++m_pwFails;
            QJsonObject o;
            o["ok"] = false;
            o["error"] = err;
            respond(sock, 401, "application/json; charset=utf-8",
                    QJsonDocument(o).toJson(QJsonDocument::Compact));
            return;
        }
        m_pwFails = 0;

        bool ok = false;
        if (isVm) {
            const QString vmName = in.value("name").toString().trimmed();
            ok = m_data->vmAction(vmName, verb, &err);
        } else if (isIpmi) {
            ok = PortalAct::ipmiAction(verb, &err, 15000);
        } else if (isFans) {
            if (verb == "mode") {
                if (value < 0 || value > 3) {
                    respond(sock, 400, "application/json; charset=utf-8",
                            R"({"ok":false,"error":"风扇档只能是 0..3"})");
                    return;
                }
                ok = PortalAct::ipmiSetFans(value, &err, 15000);
            } else if (verb == "minfan") {
                if (value < 25 || value > 100) {
                    respond(sock, 400, "application/json; charset=utf-8",
                            R"({"ok":false,"error":"最低转速只能是 25..100"})");
                    return;
                }
                ok = PortalAct::ipmiSetMinFan(value, &err, 15000);
            } else {
                respond(sock, 400, "application/json; charset=utf-8",
                        R"({"ok":false,"error":"风扇卡片只认 status / mode / minfan"})");
                return;
            }
        } else if (isPower) {
            if (verb != "mode" || value < 0 || value > 3) {
                respond(sock, 400, "application/json; charset=utf-8",
                        R"({"ok":false,"error":"ThermalProfile 只认 mode 0..3"})");
                return;
            }
            ok = PortalAct::ipmiSetProfile(value, &err, 15000);
        } else {
            ok = PortalAct::hostAction(kind, &err, 6000);
        }
        QJsonObject o;
        o["ok"] = ok;
        if (!ok) o["error"] = err;
        respond(sock, ok ? 200 : 500, "application/json; charset=utf-8",
                QJsonDocument(o).toJson(QJsonDocument::Compact));
        return;
    }

    if (method != "GET") {
        respond(sock, 405, "text/plain; charset=utf-8", "只支持 GET（/api/order 除外）");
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

QByteArray PortalWebServer::indexHtml()
{
    ensureFresh();   // 标题也在配置文件里，可能刚被改过

    const QString custom = m_data->store().webTitle();
    const QString title = custom.isEmpty() ? QStringLiteral("服务门户") : custom.toHtmlEscaped();
    // 浏览器标签带上英文副标题，页面大标题只用自己的名字
    const QString pageTitle = custom.isEmpty()
        ? QStringLiteral("服务门户 · Service Portal")
        : QString("%1 · 服务门户").arg(title);

    QByteArray html(PortalWeb::kHtml);
    html.replace("{{TITLE}}", title.toUtf8());
    html.replace("{{PAGE_TITLE}}", pageTitle.toUtf8());
    return html;
}

QByteArray PortalWebServer::stateJson()
{
    ensureFresh();
    const PortalMetrics m = m_data->sampleMetrics();
    const QVector<PortalCard> cards = m_data->cards();

    const bool webOnly = m_data->store().webOnly();
    QJsonArray cardArr;
    for (const PortalCard &c : cards) {
        if (c.hidden) continue;
        // 「只看网页服务」在桌面页勾着时，网页版跟着少列卡片（手动卡片照留）
        if (webOnly && !c.web && !c.manual) continue;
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
        o["external"] = c.external;
        o["manual"] = c.manual;
        o["kind"] = c.kind;
        if (c.kind == QLatin1String("vm")) {
            o["vmName"] = c.vmName;
            o["console"] = c.consoleUrl;
            o["state"] = c.vmState;
            o["src"] = c.vmSource;
        }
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
    for (const Ports::PortNote &n : m_data->notes()) {
        QJsonObject o;
        o["port"] = n.portLabel;
        o["name"] = n.name;
        o["detail"] = n.detail;
        noteArr.append(o);
    }

    QJsonObject root;

    // 需要解锁的卡片（目前只有 DSH）：前端据此把「打开」换成「解锁」
    {
        const Gate::TokenInfo ti = Gate::tokenFor(63569);
        QJsonObject gate;
        gate["port"] = 63569;
        gate["query"] = QStringLiteral("token");
        gate["available"] = ti.ok;
        if (ti.ok) {
            gate["mask"] = ti.mask;
            gate["len"] = ti.len;
        } else {
            gate["error"] = ti.error;
        }
        gate["user"] = m_data->store().gateUser();
        root["gate"] = gate;
    }

    // 这台机器有没有 IPMI：没有的话前端把 IPMI 动作卡片画成"不可用"，
    // 而不是给一排点了会失败的按钮。
    {
        const PortalAct::IpmiEnv &env = PortalAct::ipmiEnv();
        QJsonObject ipmi;
        ipmi["ok"] = env.ok;
        ipmi["name"] = env.name;
        if (!env.reason.isEmpty()) ipmi["reason"] = env.reason;
        root["ipmi"] = ipmi;
    }

    root["host"] = m_data->host();
    root["port"] = int(m_port);
    root["takenAt"] = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss");
    root["cards"] = cardArr;
    root["webOnly"] = webOnly;
    {
        // 前端要在一个网格里同时排性能卡与服务卡，所以把原始顺序一起给它
        QJsonArray orderArr;
        for (const QString &k : m_data->store().order()) orderArr.append(k);
        root["order"] = orderArr;
    }
    root["metrics"] = metrics;
    root["notes"] = noteArr;

    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}
