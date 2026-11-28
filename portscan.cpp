#include "portscan.h"

#include <QFile>
#include <QDir>
#include <unistd.h>   // readlink：/proc/<pid>/fd 的链接目标要用它读
#include <QFileInfo>
#include <algorithm>

namespace Ports {

namespace {

// /proc/net/tcp 的地址是"按 32 位小端分组"的十六进制：
//   IPv4 0100007F → 字节 01 00 00 7F → 倒过来 127.0.0.1
//   IPv6 32 个 hex 字符 = 4 个 8 位组，每组内部也要倒
QString decodeAddr4(const QString &hex)
{
    if (hex.size() != 8) return hex;
    QStringList b;
    for (int i = 6; i >= 0; i -= 2) b << QString::number(hex.mid(i, 2).toUInt(nullptr, 16));
    return b.join('.');
}

QString decodeAddr6(const QString &hex)
{
    if (hex.size() != 32) return hex;
    QStringList groups;           // 8 个 16 位分组
    for (int i = 0; i < 32; i += 8) {
        const QString w = hex.mid(i, 8);           // b0b1b2b3（大端显示、小端存放）
        const QString be = w.mid(6, 2) + w.mid(4, 2);   // 高 16 位
        const QString lo = w.mid(2, 2) + w.mid(0, 2);   // 低 16 位
        groups << be.toLower() << lo.toLower();
    }
    // 组内去掉前导零（IPv6 的文本写法），例如 0001 → 1
    auto brief = [](const QString &g) {
        bool ok = false;
        const uint v = g.toUInt(&ok, 16);
        return ok ? QString::number(v, 16) : g;
    };
    // 用 :: 压缩最长的一段连续 0（标准写法）；全 0 时直接 ::
    int bestStart = -1, bestLen = 0;
    for (int i = 0; i < groups.size(); ++i) {
        if (groups.at(i) != "0000") continue;
        int j = i;
        while (j < groups.size() && groups.at(j) == "0000") ++j;
        if (j - i > bestLen) { bestStart = i; bestLen = j - i; }
        i = j;
    }
    if (bestLen < 2) {
        QStringList all;
        for (const QString &g : groups) all << brief(g);
        return all.join(':');
    }
    QStringList head, tail;
    for (int i = 0; i < bestStart; ++i) head << brief(groups.at(i));
    for (int i = bestStart + bestLen; i < groups.size(); ++i) tail << brief(groups.at(i));
    return head.join(':') + "::" + tail.join(':');
}

QString readProcFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}

QString processName(int pid)
{
    if (pid <= 0) return QString();
    QString s = readProcFile(QString("/proc/%1/comm").arg(pid)).trimmed();
    return s;
}

QString processCmdline(int pid)
{
    if (pid <= 0) return QString();
    QString s = readProcFile(QString("/proc/%1/cmdline").arg(pid));
    s.replace(QChar('\0'), QChar(' '));
    s = s.trimmed();
    if (s.size() > 180) s = s.left(177) + "...";
    return s;
}

} // namespace

QVector<Listener> parseProcNet(const QString &text, Proto proto)
{
    QVector<Listener> out;
    const QStringList lines = text.split('\n');
    for (const QString &line : lines) {
        const QStringList f = line.split(' ', Qt::SkipEmptyParts);
        // 表头第一列是 "sl"，数据行是 "0:"；用这个区分，比按行号跳过稳
        if (f.size() < 10 || !f.first().endsWith(':')) continue;
        bool slOk = false;
        f.first().chopped(1).toInt(&slOk);
        if (!slOk) continue;

        const QString st = f.at(3);
        if (proto == Proto::Tcp && st != "0A") continue;      // 0A = LISTEN
        if (proto == Proto::Udp && st != "07") continue;      // 07 = 已绑定未连接

        const QString local = f.at(1);
        const int colon = local.indexOf(':');
        if (colon <= 0) continue;
        bool ok = false;
        const uint port = local.mid(colon + 1).toUInt(&ok, 16);
        if (!ok || port == 0 || port > 65535) continue;

        const QString addrHex = local.left(colon);
        Listener l;
        l.proto = proto;
        l.port = static_cast<quint16>(port);
        l.binds << (addrHex.size() == 8 ? decodeAddr4(addrHex) : decodeAddr6(addrHex));
        l.uid = f.at(7).toInt();
        l.inode = f.at(9).toULongLong();
        out << l;
    }
    return out;
}

QHash<quint64, int> socketOwners(const QSet<quint64> &wanted)
{
    QHash<quint64, int> out;
    if (wanted.isEmpty()) return out;

    QDir proc("/proc");
    const QStringList pids = proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    int remaining = wanted.size();
    for (const QString &pidStr : pids) {
        if (remaining <= 0) break;
        bool ok = false;
        const int pid = pidStr.toInt(&ok);
        if (!ok) continue;
        QDir fdDir(QString("/proc/%1/fd").arg(pid));
        // 必须带 System + AllEntries：/proc/<pid>/fd 里全是**符号链接**，目标
        // "socket:[n]" 又不是真文件，光用 QDir::Files 一条都列不出来（踩过）。
        const QStringList fds =
            fdDir.entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot);
        for (const QString &fd : fds) {
            // 必须用 readlink(2)，不能用 QFile::symLinkTarget：/proc/<pid>/fd/N
            // 的链接目标是 "socket:[12345]" 这种**相对**字符串，Qt 会把它当成
            // 相对路径拼上目录，回给你 "/proc/<pid>/fd/socket:[12345]"（实测）。
            char buf[256] = {0};
            const QByteArray target = fdDir.filePath(fd).toLocal8Bit();
            const ssize_t n = ::readlink(target.constData(), buf, sizeof(buf) - 1);
            if (n <= 0) continue;
            const QString link = QString::fromLatin1(buf, int(n));
            // "socket:[12345]"
            if (!link.startsWith("socket:[")) continue;
            const QString num = link.mid(8, link.size() - 9);
            const quint64 inode = num.toULongLong();
            if (!wanted.contains(inode)) continue;
            if (!out.contains(inode)) {
                out.insert(inode, pid);
                if (--remaining <= 0) break;
            }
        }
    }
    return out;
}

QVector<Listener> scan(bool includeUdp)
{
    QVector<Listener> raw;
    auto addFile = [&raw](const char *path, Proto p) {
        QFile f(QString::fromLatin1(path));
        if (!f.open(QIODevice::ReadOnly)) return;
        raw += parseProcNet(QString::fromUtf8(f.readAll()), p);
    };
    addFile("/proc/net/tcp", Proto::Tcp);
    addFile("/proc/net/tcp6", Proto::Tcp);
    if (includeUdp) {
        addFile("/proc/net/udp", Proto::Udp);
        addFile("/proc/net/udp6", Proto::Udp);
    }
    if (raw.isEmpty()) return raw;

    QSet<quint64> wanted;
    for (const Listener &l : raw)
        if (l.inode) wanted.insert(l.inode);
    const QHash<quint64, int> owners = socketOwners(wanted);

    QHash<QString, int> index;      // "tcp/8088" → out 下标
    QVector<Listener> out;
    for (Listener l : raw) {
        l.pid = owners.value(l.inode, -1);
        if (l.pid > 0) {
            l.process = processName(l.pid);
            l.cmdline = processCmdline(l.pid);
        }
        const KnownPort kp = knownPort(l.port);
        if (kp.port != 0) {
            l.known = true;
            l.knownName = kp.name;
            l.purpose = kp.purpose;
            l.web = kp.web;
            l.path = kp.path;
            l.scheme = kp.scheme;
        }

        const QString k = l.key();
        const auto it = index.constFind(k);
        if (it == index.constEnd()) {
            index.insert(k, out.size());
            out << l;
            continue;
        }
        // 同一端口的多条记录（v4/v6 各一条、或 0.0.0.0 与 127.0.0.1 各一条）：
        // 合成一条卡片。地址并起来，归属挑"看得到 pid 的那条"。
        Listener &ex = out[it.value()];
        for (const QString &b : l.binds)
            if (!ex.binds.contains(b)) ex.binds << b;
        if (ex.pid <= 0 && l.pid > 0) {
            ex.pid = l.pid;
            ex.process = l.process;
            ex.cmdline = l.cmdline;
            ex.uid = l.uid;
        }
    }

    std::sort(out.begin(), out.end(), [](const Listener &a, const Listener &b) {
        if (a.proto != b.proto) return int(a.proto) < int(b.proto);
        return a.port < b.port;
    });
    return out;
}

// ── 已知端口 ─────────────────────────────────────────────────
QVector<KnownPort> knownPorts()
{
    // 名字与"用途"这一列来自门户（/home/cody/portal/html/index.html 的
    // SERVICES 与端口速查表）。有意带上端口在门户里到底怎么用 —— 这个名字
    // 要能直接当卡片标题，而不是又一句"未知服务"。
    static const QVector<KnownPort> kPorts = {
        { 4711, QString::fromUtf8("aMule 网页端"),
          QString::fromUtf8("eMule/aMule 的 Web 界面：队列、上传下载、服务器列表。"), true, "/", "http" },
        { 4712, QString::fromUtf8("aMule daemon"),
          QString::fromUtf8("amuled 的局域网客户端端口，非 HTTP。"), false, {}, "http" },
        { 4662, QString::fromUtf8("eMule/aMule 监听口"),
          QString::fromUtf8("P2P 传输端口，非 HTTP。"), false, {}, "http" },
        { 6800, QString::fromUtf8("AriaNg 下载台"),
          QString::fromUtf8("aria2 的图形面板：BT / HTTP 任务、限速与连接数。"), true, "/", "http" },
        { 6801, QString::fromUtf8("aria2 JSON-RPC"),
          QString::fromUtf8("aria2 的 RPC 端点（AriaNg 通过它下发任务），不是网页。"), false, {}, "http" },
        { 63569, QString::fromUtf8("DSH Web GUI"),
          QString::fromUtf8("DeepSeek Harness 的会话与网页控制台。"), true, "/", "http" },
        { 6080, QString::fromUtf8("noVNC 桌面"),
          QString::fromUtf8("浏览器里的远程桌面（VNC 5901），自动连接 + 自适应缩放。"), true,
          "/vnc.html?autoconnect=true&resize=scale", "http" },
        { 6081, QString::fromUtf8("noVNC 桌面（备用）"),
          QString::fromUtf8("同一个桌面的备用入口，websockify 另一个监听。"), true,
          "/vnc.html?autoconnect=true&resize=scale", "http" },
        { 6090, QString::fromUtf8("QEMU 虚机 1 noVNC"),
          QString::fromUtf8("VM1 的网页控制台，免密码；选页在 8088 的 /vm-list.html。"), true,
          "/vnc.html?autoconnect=true&resize=scale", "http" },
        { 6091, QString::fromUtf8("QEMU 虚机 2 noVNC"),
          QString::fromUtf8("VM2 的网页控制台，免密码。"), true,
          "/vnc.html?autoconnect=true&resize=scale", "http" },
        { 6092, QString::fromUtf8("QEMU 虚机 3 noVNC"),
          QString::fromUtf8("VM3 的网页控制台，免密码。"), true,
          "/vnc.html?autoconnect=true&resize=scale", "http" },
        { 5901, QString::fromUtf8("VNC 原生 · 桌面"),
          QString::fromUtf8("给外部 VNC 客户端直连的桌面端口，非 HTTP。"), false, {}, "http" },
        { 5910, QString::fromUtf8("VNC 原生 · VM1"),
          QString::fromUtf8("外部 VNC 客户端直连 QEMU 虚机 1，非 HTTP。"), false, {}, "http" },
        { 5911, QString::fromUtf8("VNC 原生 · VM2"), QString::fromUtf8("同上，虚机 2。"), false, {}, "http" },
        { 5912, QString::fromUtf8("VNC 原生 · VM3"), QString::fromUtf8("同上，虚机 3。"), false, {}, "http" },
        { 8088, QString::fromUtf8("服务门户（工具箱）"),
          QString::fromUtf8("工具箱自己起的网页版：服务卡片 / 资源卡 / 端口速查表。"), true, "/", "http" },
        { 8093, QString::fromUtf8("bmc-ctl（门户同源代理）"),
          QString::fromUtf8("门户的 /bmc/* 落到这里，再转 ipmitool/racadm；不是给人看的网页。"), false, {}, "http" },
        { 8443, QString::fromUtf8("ZTE 服务器 BMC"),
          QString::fromUtf8("中兴 R5300 带外管理（外部入口 pan.nacgame.com:8443，自签证书）。"), true,
          "/", "https" },
        { 22, QString::fromUtf8("SSH"),
          QString::fromUtf8("opensshd。本工具的所有远程动作最后都走它。"), false, {}, "http" },
        { 111, QString::fromUtf8("rpcbind"),
          QString::fromUtf8("RPC 端口映射器（NFS 之类会用到），非 HTTP。"), false, {}, "http" },
        { 33901, QString::fromUtf8("RDP 转发 · VM1"),
          QString::fromUtf8("QEMU 虚机 1 的 3389 转发到本机 33901，非 HTTP。"), false, {}, "http" },
        { 33902, QString::fromUtf8("RDP 转发 · VM2"), QString::fromUtf8("同上，虚机 2。"), false, {}, "http" },
        { 33903, QString::fromUtf8("RDP 转发 · VM3"), QString::fromUtf8("同上，虚机 3。"), false, {}, "http" },
    };
    return kPorts;
}

KnownPort knownPort(quint16 port)
{
    const QVector<KnownPort> all = knownPorts();
    for (const KnownPort &k : all)
        if (k.port == port) return k;
    // 查不到就返回**空**结构（port = 0）。早先这里返回的是"port 非 0、名字为空"，
    // 调用方按 kp.port != 0 判"命中"，于是所有未知端口都被当成已知、名字成了空串。
    return KnownPort{};
}

QVector<PortNote> portNotes()
{
    // 门户那张速查表 + 这里补的几条（门户没列但机器上真在监听的口）。
    return {
        { "4711", QString::fromUtf8("aMule web server"),
          QString::fromUtf8("浏览器直连，需 aMule 登录密码") },
        { "4712", QString::fromUtf8("aMule daemon（amuled）"),
          QString::fromUtf8("局域网客户端端口，非 HTTP") },
        { "4662", QString::fromUtf8("eMule/aMule 监听端口"),
          QString::fromUtf8("P2P 传输") },
        { "6800", QString::fromUtf8("aria2 JSON-RPC + AriaNg"),
          QString::fromUtf8("AriaNg 面板已代理 RPC 到 6800") },
        { "6801", QString::fromUtf8("aria2 RPC（回环）"),
          QString::fromUtf8("aria2c 自己监听的 RPC 端点，只在 127.0.0.1") },
        { "63569", QString::fromUtf8("DSH Web GUI"),
          QString::fromUtf8("本门户所在会话的控制台") },
        { "6080 / 6081", QString::fromUtf8("noVNC 桌面（Xvnc + websockify）"),
          QString::fromUtf8("原生 VNC 5901；6081 为同一桌面的备用入口") },
        { "6090 / 6091 / 6092", QString::fromUtf8("QEMU 虚机 noVNC"),
          QString::fromUtf8("VM1-3 网页控制台，免密码；选页 /vm-list.html") },
        { "5901", QString::fromUtf8("VNC 原生（桌面）"),
          QString::fromUtf8("外部 VNC 客户端直连这台机器的桌面") },
        { "5910 / 5911 / 5912", QString::fromUtf8("VNC 原生（虚机）"),
          QString::fromUtf8("外部 VNC 客户端直连 QEMU 虚机") },
        { "33901-33903", QString::fromUtf8("RDP 转发"), QString::fromUtf8("虚机的 3389 各自转发出来") },
        { "8088", QString::fromUtf8("本门户（工具箱自带）"),
          QString::fromUtf8("工具箱的网页版；这里原来是 nginx pod 的静态页") },
        { "8093", QString::fromUtf8("带内 IPMI（bmc-ctl）"),
          QString::fromUtf8("iDRAC8（KCS，经 sudoers 白名单）") },
        { "8443", QString::fromUtf8("ZTE 服务器 BMC（外部）"),
          QString::fromUtf8("pan.nacgame.com:8443 · 带外管理 · 自签证书（CN=10.43.167.233）") },
        { "22", QString::fromUtf8("SSH"), QString::fromUtf8("远程登录") },
        { "111", QString::fromUtf8("rpcbind"), QString::fromUtf8("RPC 端口映射器（NFS 等）") },
    };
}

QString protoLabel(Proto p)
{
    return p == Proto::Tcp ? QStringLiteral("TCP") : QStringLiteral("UDP");
}

QString urlFor(const Listener &l, const QString &host)
{
    if (!l.web)
        return QString("%1:%2").arg(host).arg(l.port);
    return QString("%1://%2:%3%4").arg(l.scheme, host).arg(l.port).arg(l.path);
}

} // namespace Ports
