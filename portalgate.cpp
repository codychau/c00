#include "portalgate.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <crypt.h>

namespace Gate {

QString hostPath(const QString &absPath)
{
    const QString inHost = QStringLiteral("/host") + absPath;
    if (QFileInfo::exists(inHost)) return inHost;
    if (QFileInfo::exists(absPath)) return absPath;
    return inHost;      // 都不在就返回 /host 那份，错误信息里能看出找的是哪
}

QVector<Spec> specs()
{
    // 加下一张"要 token 的卡片"就是在这里加一行
    return { { 63569, QStringLiteral("token"), QStringLiteral("/") } };
}

bool specFor(quint16 port, Spec *out)
{
    for (const Spec &s : specs())
        if (s.port == port) {
            if (out) *out = s;
            return true;
        }
    return false;
}

TokenInfo tokenFor(quint16 port)
{
    TokenInfo info;
    Spec spec;
    if (!specFor(port, &spec)) {
        info.error = QString("端口 %1 不需要 token").arg(int(port));
        return info;
    }

    // ① DSH 自己的日志：启动时会打印 `…?token=…`，取最后一条
    const QString log = hostPath(QStringLiteral("/home/cody/.dsh/logs/dsh-web.log"));
    QFile lf(log);
    if (lf.open(QIODevice::ReadOnly)) {
        const QString text = QString::fromUtf8(lf.readAll());
        static const QRegularExpression re(QStringLiteral("token=([A-Za-z0-9_-]{8,})"));
        auto it = re.globalMatch(text);
        QString last;
        while (it.hasNext()) last = it.next().captured(1);
        if (!last.isEmpty()) {
            info.ok = true;
            info.token = last;
        }
    }

    // ② 门户留的 token 文件（定时器每分钟刷一次；日志读不到时兜底）
    if (!info.ok) {
        const QString file = hostPath(QStringLiteral("/home/cody/portal/secrets/dsh.token"));
        QFile f(file);
        if (f.open(QIODevice::ReadOnly)) {
            const QString text = QString::fromUtf8(f.readAll());
            static const QRegularExpression re(QStringLiteral("\"token\"\\s*:\\s*\"([^\"]+)\""));
            const auto m = re.match(text);
            if (m.hasMatch()) {
                info.ok = true;
                info.token = m.captured(1);
            }
        }
    }

    if (!info.ok) {
        info.error = QString("读不到 DSH token（找过 %1 与 %2）")
                         .arg(log, hostPath(QStringLiteral("/home/cody/portal/secrets/dsh.token")));
        return info;
    }

    info.len = info.token.size();
    info.mask = info.len > 10
                    ? info.token.left(4) + QStringLiteral("••••••••••") + info.token.right(4)
                    : QString(info.len, QLatin1Char('•'));
    return info;
}

bool cryptMatches(const QString &hash, const QString &password)
{
    if (hash.isEmpty()) return false;
    // 锁定的账户：shadow 里是 "!" / "*" / "!!"
    if (!hash.startsWith('$')) return false;
    const QByteArray h = hash.toUtf8();
    const QByteArray p = password.toUtf8();
    const char *calc = crypt(p.constData(), h.constData());   // 单线程，够用
    if (!calc) return false;
    return h == QByteArray(calc);
}

namespace {

// 从 "user:$6$salt$hash:..." 这种行里取哈希
QString hashFromFile(const QString &path, const QString &user)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    const QString prefix = user + QLatin1Char(':');
    const QStringList lines = QString::fromUtf8(f.readAll()).split('\n');
    for (const QString &line : lines) {
        if (!line.startsWith(prefix)) continue;
        const QStringList f2 = line.split(QLatin1Char(':'));
        if (f2.size() < 2) continue;
        return f2.at(1);
    }
    return QString();
}

} // namespace

bool verifyPassword(const QString &user, const QString &password, QString *error,
                    const QString &shadowPath, const QString &htpasswdPath)
{
    const QString shadow = shadowPath.isEmpty()
                               ? hostPath(QStringLiteral("/etc/shadow")) : shadowPath;
    const QString passwd = htpasswdPath.isEmpty()
                               ? hostPath(QStringLiteral("/home/cody/portal/secrets/.dshpasswd"))
                               : htpasswdPath;

    const QString shadowHash = hashFromFile(shadow, user);
    if (!shadowHash.isEmpty()) {
        if (cryptMatches(shadowHash, password)) return true;
        if (error) *error = QString("密码不对");
        return false;
    }

    const QString htHash = hashFromFile(passwd, user);
    if (!htHash.isEmpty()) {
        if (cryptMatches(htHash, password)) return true;
        if (error) *error = QString("密码不对");
        return false;
    }

    if (error)
        *error = QString("找不到 %1 的密码记录（%2、%3 都读不到）").arg(user, shadow, passwd);
    return false;
}

} // namespace Gate
