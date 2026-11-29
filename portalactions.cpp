#include "portalactions.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include <QProcess>

#include <unistd.h>

namespace {

constexpr quint16 kBmcPort = 8093;

// 极简的阻塞 HTTP 客户端：只用于本机 8093（bmc-ctl）。自己写而不是用
// QNetworkAccessManager，是因为这里需要"带超时的同步调用" —— 状态/动作都是
// 用户点一下才跑的，宁可卡这一下，也不要为了异步把调用点拆成回调。
bool httpCall(const QByteArray &method, const QString &path, QByteArray *body,
              QString *error, int timeoutMs)
{
    QTcpSocket sock;
    sock.connectToHost(QStringLiteral("127.0.0.1"), kBmcPort);
    if (!sock.waitForConnected(1500)) {
        if (error) *error = QString("连不上 bmc-ctl（127.0.0.1:%1）：%2")
                                .arg(kBmcPort).arg(sock.errorString());
        return false;
    }
    QByteArray req = method + " " + path.toUtf8() + " HTTP/1.1\r\n"
                     "Host: 127.0.0.1\r\n"
                     "Connection: close\r\n\r\n";
    sock.write(req);
    sock.waitForBytesWritten(1500);

    QElapsedTimer t;
    t.start();
    QByteArray all;
    while (t.elapsed() < timeoutMs) {
        if (!sock.waitForReadyRead(qMin(500, timeoutMs - int(t.elapsed())))) {
            if (sock.state() == QAbstractSocket::UnconnectedState) break;
            continue;
        }
        all += sock.readAll();
        if (sock.state() == QAbstractSocket::UnconnectedState) break;
    }
    all += sock.readAll();

    const int sep = all.indexOf("\r\n\r\n");
    if (sep < 0) {
        if (error) *error = QString("bmc-ctl 没有回完整的响应（%1）").arg(int(all.size()));
        return false;
    }
    const QByteArray statusLine = all.left(all.indexOf("\r\n"));
    const QByteArray payload = all.mid(sep + 4);
    if (body) *body = payload;
    // "HTTP/1.1 200 OK" / "HTTP/1.1 202 Accepted"
    const int sp = statusLine.indexOf(' ');
    const int code = sp > 0 ? statusLine.mid(sp + 1, 3).toInt() : 0;
    if (code >= 200 && code < 300) return true;
    if (error) {
        const QJsonObject o = QJsonDocument::fromJson(payload).object();
        const QString msg = o.value("error").toString();
        *error = QString("bmc-ctl 返回 %1%2").arg(code).arg(msg.isEmpty() ? QString()
                                                                       : QString("：%1").arg(msg));
    }
    return false;
}

} // namespace

namespace PortalAct {

bool isDestructive(const QString &kind)
{
    return kind == "ipmi" || kind == "poweroff" || kind == "reboot";
}

bool ipmiActionNeedsAuth(const QString &verb)
{
    return verb != "status";
}

bool ipmiStatus(QString *summary, QString *error, int timeoutMs)
{
    QByteArray body;
    if (!httpCall("GET", QStringLiteral("/bmc/status"), &body, error, timeoutMs))
        return false;
    const QJsonObject o = QJsonDocument::fromJson(body).object();
    const QJsonObject power = o.value("power").toObject();
    const QString state = power.value("state").toString();
    const int fans = o.value("fans").toArray().size();
    const bool authorized = o.value("authorized").toBool();
    if (summary) {
        *summary = QString("电源 %1 · %2 个风扇%3")
                       .arg(state.isEmpty() ? QString("未知") : state)
                       .arg(fans)
                       .arg(authorized ? QString() : QString("（ipmitool 未授权）"));
    }
    return true;
}

bool ipmiAction(const QString &verb, QString *error, int timeoutMs)
{
    QString path;
    if (verb == "on" || verb == "off" || verb == "cycle")
        path = QString("/bmc/power?act=%1").arg(verb);
    else if (verb == "identify-on")
        path = QStringLiteral("/bmc/identify?act=on");
    else if (verb == "identify-off")
        path = QStringLiteral("/bmc/identify?act=off");
    else {
        if (error) *error = QString("不认识的动作：%1").arg(verb);
        return false;
    }
    // bmc-ctl 的 POST 立刻回 202，作业在它那边异步跑
    QByteArray body;
    if (!httpCall("POST", path, &body, error, timeoutMs)) return false;
    const QJsonObject o = QJsonDocument::fromJson(body).object();
    if (o.contains("ok") && !o.value("ok").toBool()) {
        if (error) *error = o.value("error").toString(QStringLiteral("bmc-ctl 拒绝了这次请求"));
        return false;
    }
    return true;
}

bool hostAction(const QString &kind, QString *error, int timeoutMs)
{
    const QString cmd = kind == "poweroff" ? QStringLiteral("poweroff")
                       : kind == "reboot"   ? QStringLiteral("reboot")
                                            : QString();
    if (cmd.isEmpty()) {
        if (error) *error = QString("不认识的动作：%1").arg(kind);
        return false;
    }
    // 容器里本来就是这个身份的 root，再套一层 sudo/pkexec 只会失败；
    // 非 root 跑（直接在宿主机上跑 AppImage 的那种）才退回 sudo。
    QStringList args;
    QString program = QStringLiteral("systemctl");
    if (::geteuid() == 0) {
        args = { cmd };
    } else {
        program = QStringLiteral("sudo");
        args = { "-n", "systemctl", cmd };
    }

    QProcess p;
    p.start(program, args);
    if (!p.waitForStarted(3000)) {
        if (error) *error = QString("启动 %1 失败：%2").arg(program, p.errorString());
        return false;
    }
    if (!p.waitForFinished(timeoutMs)) {
        // 关机/重启命令本来就可能在系统开始停服务时被一起带走 —— 这不算失败
        p.kill();
        return true;
    }
    if (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) return true;

    const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
    const QString out = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    if (error) *error = err.isEmpty() ? (out.isEmpty() ? QString("命令失败（无输出）") : out) : err;
    return false;
}

} // namespace PortalAct
