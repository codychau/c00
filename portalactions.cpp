#include "portalactions.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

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

namespace {

QString dmiField(const char *name)
{
    QFile f(QString("/sys/class/dmi/id/%1").arg(QString::fromLatin1(name)));
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll()).trimmed();
}

} // namespace

const IpmiEnv &ipmiEnv()
{
    static IpmiEnv env;
    static qint64 lastProbe = 0;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (lastProbe != 0 && now - lastProbe < 30000) return env;
    lastProbe = now;

    env = IpmiEnv();

    // 我们所有 IPMI 动作都走 bmc-ctl，所以先看它在不在
    QByteArray body;
    QString err;
    const bool helperOk = httpCall("GET", QStringLiteral("/bmc/healthz"), &body, &err, 1200);
    const QJsonObject h = helperOk ? QJsonDocument::fromJson(body).object() : QJsonObject();
    env.authorized = h.value("authorized").toBool();

    const QString vendor = dmiField("sys_vendor");
    const QString product = dmiField("product_name");
    const bool dell = vendor.contains("Dell", Qt::CaseInsensitive);
    env.name = (dell && !product.isEmpty())
                   ? QString("iDRAC（%1）").arg(product)
                   : (vendor.isEmpty() && product.isEmpty()
                          ? QString("IPMI/BMC")
                          : QString("IPMI/BMC（%1 %2）").arg(vendor, product).trimmed());

    if (helperOk && env.authorized) {
        env.ok = true;
        return env;
    }
    if (helperOk && !env.authorized) {
        env.reason = QString("IPMI 助手 bmc-ctl 在，但没有免密权限（sudoers 白名单没装）");
        return env;
    }

    // 助手不在：把"这台机器上到底有什么"说清楚，别只丢一句"不可用"
    QStringList missing;
    if (!helperOk) missing << QString("bmc-ctl（127.0.0.1:8093）连不上");
    if (!QFileInfo::exists("/dev/ipmi0")) missing << QString("/dev/ipmi0 不存在");
    if (QStandardPaths::findExecutable("ipmitool").isEmpty()) missing << QString("ipmitool 不在 PATH");
    env.reason = QString("没检测到可用的 IPMI：%1").arg(missing.join(QString("；")));
    return env;
}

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

bool ipmiCfg(QString *fansText, QString *powerText, QString *error, int timeoutMs)
{
    QByteArray body;
    if (!httpCall("GET", QStringLiteral("/bmc/status"), &body, error, timeoutMs))
        return false;
    const QJsonObject cfg = QJsonDocument::fromJson(body).object().value("cfg").toObject();
    if (!cfg.value("ok").toBool()) {
        // bmc-ctl 的 cfg 这一步挂了：它调的是 /usr/local/bin/portal-ipmi.sh 的 cfg 分支。
        // 这台机器上装着的是旧版包装器 —— 用一条 racadm get 取三个属性，racadm 直接
        // RAC917（语法错），所以 profile/fanspeed/minfan 全是空的。修法是重跑一次
        // 门户的安装脚本（源码里已经是"逐个属性取"的正确写法）。
        if (error)
            *error = QString("bmc-ctl 读不到风扇/功耗配置（cfg.ok=false）。"
                             "多半是 /usr/local/bin/portal-ipmi.sh 是旧版："
                             "racadm get 一次要三个属性会被 RAC917 拒掉。"
                             "重跑 sudo bash /home/cody/portal/setup-ipmi-sudoers.sh 即可。");
        return false;
    }

    auto label = [](const QString &raw, const char *table) -> QString {
        // 0..3 的枚举映射；认不出就把原值显示出来，别装作知道
        static const char *fan[] = { "自动", "低", "中", "高" };
        static const char *prof[] = { "默认", "最大性能", "最小功耗", "自定义" };
        bool ok = false;
        const int i = raw.toInt(&ok);
        if (ok && i >= 0 && i <= 3)
            return QString::fromUtf8(table == nullptr ? fan[i] : prof[i]);
        return raw.isEmpty() ? QString("未知") : raw;
    };
    if (fansText) {
        *fansText = QString("风扇档：%1 · 最低转速：%2%")
                        .arg(label(cfg.value("fanspeed").toString(), nullptr),
                             cfg.value("minfan").toString().isEmpty()
                                 ? QString("未知")
                                 : cfg.value("minfan").toString());
    }
    if (powerText) {
        *powerText = QString("ThermalProfile：%1")
                         .arg(label(cfg.value("profile").toString(), "prof"));
    }
    return true;
}

bool ipmiSetFans(int mode, QString *error, int timeoutMs)
{
    if (mode < 0 || mode > 3) {
        if (error) *error = QString("风扇档只能是 0..3");
        return false;
    }
    QByteArray body;
    if (!httpCall("POST", QString("/bmc/fanspeed?mode=%1").arg(mode), &body, error, timeoutMs))
        return false;
    const QJsonObject o = QJsonDocument::fromJson(body).object();
    if (o.contains("ok") && !o.value("ok").toBool()) {
        if (error) *error = o.value("error").toString(QStringLiteral("bmc-ctl 拒绝了这次请求"));
        return false;
    }
    return true;
}

bool ipmiSetMinFan(int pct, QString *error, int timeoutMs)
{
    if (pct < 25 || pct > 100) {
        if (error) *error = QString("最低转速只能是 25..100");
        return false;
    }
    QByteArray body;
    if (!httpCall("POST", QString("/bmc/minfan?value=%1").arg(pct), &body, error, timeoutMs))
        return false;
    const QJsonObject o = QJsonDocument::fromJson(body).object();
    if (o.contains("ok") && !o.value("ok").toBool()) {
        if (error) *error = o.value("error").toString(QStringLiteral("bmc-ctl 拒绝了这次请求"));
        return false;
    }
    return true;
}

bool ipmiSetProfile(int mode, QString *error, int timeoutMs)
{
    if (mode < 0 || mode > 3) {
        if (error) *error = QString("ThermalProfile 只能是 0..3");
        return false;
    }
    QByteArray body;
    if (!httpCall("POST", QString("/bmc/profile?mode=%1").arg(mode), &body, error, timeoutMs))
        return false;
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
