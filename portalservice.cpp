#include "portalservice.h"

#include "nasmodel.h"
#include "portalactions.h"

#include <QFile>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QSet>
#include <QThread>
#include <QStorageInfo>
#include <QUrl>

#include <algorithm>
#include <climits>

QString PortalData::defaultSpecialName(const QString &kind)
{
    if (kind == "ipmi") return QString("IPMI 电源管理");
    if (kind == "fans") return QString("IPMI 风扇管理");
    if (kind == "power") return QString("IPMI 功耗管理");
    if (kind == "poweroff") return QString("主机关机");
    if (kind == "reboot") return QString("主机重启");
    return kind;
}

QString PortalData::defaultSpecialNote(const QString &kind)
{
    if (kind == "ipmi")
        return QString("本机 IPMI（bmc-ctl）：开机 / 关机 / 重启 / 定位灯");
    if (kind == "fans")
        return QString("风扇档（自动 / 低 / 中 / 高）与自定义最低转速，走本机 IPMI");
    if (kind == "power")
        return QString("ThermalProfile：默认 / 最大性能 / 最小功耗（功耗与散热取舍）");
    if (kind == "poweroff") return QString("把整台机器关掉（systemctl poweroff），点之前会确认");
    if (kind == "reboot") return QString("重启整台机器（systemctl reboot），点之前会确认");
    return QString();
}

PortalData::PortalData(const QString &configPath)
    : m_store(configPath)
{
    m_store.load();
}

void PortalData::reloadConfig()
{
    m_store.load();
}

QString PortalData::detectHost()
{
    const QList<QHostAddress> addrs = QNetworkInterface::allAddresses();
    for (const QHostAddress &a : addrs)
        if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback())
            return a.toString();
    return QStringLiteral("127.0.0.1");
}

QStringList PortalData::detectAddresses()
{
    QStringList out;
    const QList<QHostAddress> addrs = QNetworkInterface::allAddresses();
    for (const QHostAddress &a : addrs) {
        if (a.protocol() != QAbstractSocket::IPv4Protocol) continue;
        if (a.isLoopback()) continue;
        if (!out.contains(a.toString())) out << a.toString();
    }
    out << QStringLiteral("127.0.0.1");   // 只在本机看的时候用
    return out;
}

QString PortalData::host() const
{
    const QString configured = m_store.host();
    return configured.isEmpty() ? detectHost() : configured;
}

QString PortalData::humanBytes(qint64 bytes)
{
    return Nas::humanSize(bytes);
}

// 卡片地址里的主机名；"10.0.0.5:22" 这种没写协议的也要能解析出来
static QString cardUrlHost(const QString &url)
{
    QUrl u(url);
    if (u.host().isEmpty() && !url.contains("://"))
        u = QUrl(QStringLiteral("http://") + url);
    return u.host().toLower();
}

QVector<Ports::PortNote> PortalData::notes()
{
    QVector<Ports::PortNote> out = Ports::portNotes();

    // 「带内 IPMI」这一行跟机器有关：真有 IPMI 才列出来，名字按机型写
    // （Dell 才叫 iDRAC）。公开分发的程序不能把作者的服务器型号写死在表里。
    const PortalAct::IpmiEnv env = PortalAct::ipmiEnv();
    if (env.ok) {
        Ports::PortNote ipmi;
        ipmi.portLabel = QStringLiteral("8093");
        ipmi.name = QString("带内 IPMI（%1）").arg(env.name);
        ipmi.detail = QString("门户的动作卡片走这里：127.0.0.1:8093 bmc-ctl → "
                              "本机 ipmitool / racadm（sudo -n 白名单）");
        int at = out.size();
        for (int i = 0; i < out.size(); ++i)
            if (out.at(i).portLabel == QLatin1String("8088")) { at = i + 1; break; }
        out.insert(at, ipmi);
    }
    return out;
}

void PortalData::refresh(bool includeUdp)
{
    const QString host = this->host();
    m_listeners = Ports::scan(includeUdp);

    m_cards.clear();
    for (const Ports::Listener &l : m_listeners) {
        const PortalCardEdit *e = m_store.find(l.port, l.proto);

        PortalCard c;
        c.port = l.port;
        c.proto = l.proto;
        c.listening = true;
        c.known = l.known;
        c.web = l.web;
        c.process = l.process;
        c.binds = l.bindText();
        c.cmdline = l.cmdline;
        c.uid = l.uid;
        c.name = (e && !e->name.isEmpty())
                     ? e->name
                     : (l.known ? l.knownName
                                : (l.process.isEmpty() ? QString("端口 %1").arg(int(l.port))
                                                       : l.process));
        if (e && !e->note.isEmpty())
            c.note = e->note;
        else if (l.known)
            c.note = l.purpose;
        else
            c.note = l.cmdline.isEmpty() ? QString("端口表里没有这个端口，按 HTTP 试打开")
                                         : l.cmdline;
        c.url = (e && !e->url.isEmpty()) ? e->url : Ports::urlFor(l, host);
        c.hidden = e && e->hidden;
        c.manual = e && e->manual;
        m_cards << c;
    }

    // 动作卡片（IPMI / 关机 / 重启）：没有端口，名字与说明来自配置
    for (const PortalCardEdit &e : m_store.edits()) {
        if (e.kind == "port") continue;
        PortalCard c;
        c.kind = e.kind;
        c.manual = true;
        c.hidden = e.hidden;
        c.name = e.name.isEmpty() ? defaultSpecialName(e.kind) : e.name;
        c.note = e.note.isEmpty() ? defaultSpecialNote(e.kind) : e.note;
        m_cards << c;
    }

    // 手动卡片：扫描不到（服务停了、或者干脆是外链）也要在
    for (const PortalCardEdit &e : m_store.edits()) {
        if (!e.manual) continue;
        bool exists = false;
        for (const PortalCard &c : m_cards)
            if (c.port == e.port && c.proto == e.proto) { exists = true; break; }
        if (exists) continue;

        PortalCard c;
        c.port = e.port;
        c.proto = e.proto;
        c.manual = true;
        c.hidden = e.hidden;
        c.name = e.name.isEmpty() ? QString("手动卡片 %1").arg(int(e.port)) : e.name;
        c.note = e.note;
        c.url = e.url.isEmpty() ? QString("http://%1:%2").arg(host).arg(int(e.port)) : e.url;
        m_cards << c;
    }

    // 默认顺序：在跑的排前面，然后按协议、端口号。
    auto defaultLess = [](const PortalCard &a, const PortalCard &b) {
        if (a.listening != b.listening) return a.listening;   // 在跑的排前面
        if (a.proto != b.proto) return int(a.proto) < int(b.proto);
        return a.port < b.port;
    };

    // 外部地址（别的机器 / 域名，或者干脆是外链）：本机不监听是正常的 ——
    // 那台机器上才应该在监听，界面上不该把它报成"掉线的服务"。
    {
        const QStringList locals = detectAddresses();
        for (PortalCard &c : m_cards) {
            if (c.isSpecial() || c.listening) continue;
            const QString h = cardUrlHost(c.url);
            if (h.isEmpty()) continue;
            if (locals.contains(h, Qt::CaseInsensitive)) continue;
            if (h == "localhost" || h == "::1" || h.startsWith("127.")) continue;
            c.external = true;
        }
    }

    // 用户在网页版上拖动过就按那份顺序（存在 portal.toml 的 order 里）。
    // 没出现在 order 里的卡片（新开的端口、新加的手动卡）排在后面，仍按默认序 ——
    // 这样"拖动过的位置"不会被一次扫描结果打乱，新东西也不会插到中间。
    const QStringList order = m_store.order();
    if (order.isEmpty()) {
        std::stable_sort(m_cards.begin(), m_cards.end(), defaultLess);
    } else {
        QHash<QString, int> rank;
        for (int i = 0; i < order.size(); ++i) rank.insert(order.at(i), i);
        std::stable_sort(m_cards.begin(), m_cards.end(),
                         [&](const PortalCard &a, const PortalCard &b) {
                             const int ra = rank.value(a.key(), INT_MAX);
                             const int rb = rank.value(b.key(), INT_MAX);
                             if (ra != rb) return ra < rb;
                             return defaultLess(a, b);
                         });
    }
}

PortalMetrics PortalData::sampleMetrics()
{
    PortalMetrics m;

    // ── CPU：两次 /proc/stat 才有区间占用 ──
    {
        QFile stat("/proc/stat");
        if (stat.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QStringList p =
                QString::fromUtf8(stat.readLine()).split(' ', Qt::SkipEmptyParts);
            if (p.size() >= 5) {
                quint64 total = 0;
                for (int i = 1; i < p.size(); ++i) total += p.at(i).toULongLong();
                const quint64 idle = p.at(4).toULongLong()
                                     + (p.size() > 5 ? p.at(5).toULongLong() : 0);
                if (m_havePrevCpu && total > m_prevTotal) {
                    const double busy =
                        100.0 * double((total - m_prevTotal) - (idle - m_prevIdle))
                        / double(total - m_prevTotal);
                    m.cpuPct = qBound(0, int(qRound(busy)), 100);
                    m.cpuValid = true;
                }
                m_prevTotal = total;
                m_prevIdle = idle;
                m_havePrevCpu = true;
            } else {
                m.error = QString("读不出 /proc/stat");
            }
        } else {
            m.error = QString("打不开 /proc/stat");
        }
        m.cores = QThread::idealThreadCount();
        QFile la("/proc/loadavg");
        if (la.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QStringList p =
                QString::fromUtf8(la.readLine()).split(' ', Qt::SkipEmptyParts);
            if (p.size() >= 3) m.load = QString("%1 / %2 / %3").arg(p.at(0), p.at(1), p.at(2));
        }
    }

    // ── 内存：MemAvailable 才是"现在还能拿多少" ──
    {
        qint64 total = 0, available = 0;
        QFile mi("/proc/meminfo");
        // /proc 里的伪文件 size 报 0，QFile::atEnd() 一上来就 true —— 必须 readAll
        if (mi.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QStringList lines = QString::fromUtf8(mi.readAll()).split('\n');
            for (const QString &line : lines) {
                if (line.startsWith("MemTotal:"))
                    total = line.split(' ', Qt::SkipEmptyParts).value(1).toLongLong() * 1024;
                else if (line.startsWith("MemAvailable:"))
                    available = line.split(' ', Qt::SkipEmptyParts).value(1).toLongLong() * 1024;
            }
        }
        if (total > 0) {
            m.memTotal = total;
            m.memAvailable = available;
            m.memPct = qBound(0, int(qRound(100.0 * double(total - available) / double(total))),
                              100);
        }
    }

    // ── 磁盘：只看块设备挂载点（不碰网络挂载），同一块设备只留一条 ──
    {
        QSet<QString> seenDev;
        QFile ms("/proc/mounts");
        if (ms.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QStringList lines = QString::fromUtf8(ms.readAll()).split('\n');
            for (const QString &line : lines) {
                const QStringList f = line.split(' ', Qt::SkipEmptyParts);
                if (f.size() < 3) continue;
                if (!f.at(0).startsWith("/dev/")) continue;
                if (f.at(2) == "squashfs") continue;
                if (seenDev.contains(f.at(0))) continue;
                seenDev.insert(f.at(0));
                QStorageInfo si(f.at(1));
                if (!si.isValid() || si.bytesTotal() <= 0) continue;
                if (si.bytesAvailable() < 0) continue;
                PortalMetrics::Vol v;
                v.mount = f.at(1);
                v.total = si.bytesTotal();
                v.free = si.bytesAvailable();
                v.pct = qBound(0, int(qRound(100.0 * double(v.total - v.free)
                                             / double(v.total))), 100);
                m.vols.append(v);
            }
        }
        std::sort(m.vols.begin(), m.vols.end(),
                  [](const PortalMetrics::Vol &a, const PortalMetrics::Vol &b) {
                      return a.pct > b.pct;
                  });
    }

    return m;
}
