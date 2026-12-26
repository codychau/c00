#include "portscan.h"
#include <QFile>
#include <QDir>
#include <QRegularExpression>
#include <unistd.h>
#include <QFileInfo>
#include <algorithm>
namespace Ports {
namespace {
// /proc/net/tcp 的地址是"按 32 位小端分组"的十六进制： IPv4 0100007F → 字节 01 00 00 7F → 倒过来 127.0.0.1。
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
    QStringList groups;
    for (int i = 0; i < 32; i += 8) {
        const QString w = hex.mid(i, 8);
        const QString be = w.mid(6, 2) + w.mid(4, 2);
        const QString lo = w.mid(2, 2) + w.mid(0, 2);
        groups << be.toLower() << lo.toLower();
    }
    auto brief = [](const QString &g) {
        bool ok = false;
        const uint v = g.toUInt(&ok, 16);
        return ok ? QString::number(v, 16) : g;
    };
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
// 网页文档管理（nasrs docs serve）把自己的实际监听端口写在 /run/nasrs-docs/port（port= / pid= 两行，0644）。
// 服务以 root 跑时，非 root 的扫描器读不到 /proc/<pid>/fd 的归属进程 —— 没有这张小纸条，
// 自定义端口就只能显示成「端口 N」。纸条里的 pid 必须还活着、命令行仍是 nasrs docs serve，
// 否则当陈旧文件忽略（比如改了端口后旧文件/旧进程残留）。
quint16 docsRuntimePort()
{
    QFile f(QStringLiteral("/run/nasrs-docs/port"));
    if (!f.open(QIODevice::ReadOnly)) return 0;
    const QString text = QString::fromUtf8(f.readAll());
    int port = 0;
    int pid = 0;
    for (const QString &line : text.split('\n')) {
        const QString t = line.trimmed();
        if (t.startsWith(QLatin1String("port="))) port = t.mid(5).toInt();
        else if (t.startsWith(QLatin1String("pid="))) pid = t.mid(4).toInt();
    }
    if (port < 1 || port > 65535 || pid <= 0) return 0;
    const QString cmd = processCmdline(pid);
    if (!cmd.contains(QLatin1String("nasrs"), Qt::CaseInsensitive)
        || !cmd.contains(QLatin1String("docs serve"), Qt::CaseInsensitive))
        return 0;
    return static_cast<quint16>(port);
}
} // namespace
QVector<Listener> parseProcNet(const QString &text, Proto proto)
{
    QVector<Listener> out;
    const QStringList lines = text.split('\n');
    for (const QString &line : lines) {
        const QStringList f = line.split(' ', Qt::SkipEmptyParts);
        if (f.size() < 10 || !f.first().endsWith(':')) continue;
        bool slOk = false;
        f.first().chopped(1).toInt(&slOk);
        if (!slOk) continue;
        const QString st = f.at(3);
        if (proto == Proto::Tcp && st != "0A") continue;
        if (proto == Proto::Udp && st != "07") continue;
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
        const QStringList fds =
            fdDir.entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot);
        for (const QString &fd : fds) {
            char buf[256] = {0};
            const QByteArray target = fdDir.filePath(fd).toLocal8Bit();
            const ssize_t n = ::readlink(target.constData(), buf, sizeof(buf) - 1);
            if (n <= 0) continue;
            const QString link = QString::fromLatin1(buf, int(n));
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
    QHash<QString, int> index;
    QVector<Listener> out;
    for (Listener l : raw) {
        l.pid = owners.value(l.inode, -1);
        if (l.pid > 0) {
            l.process = processName(l.pid);
            l.cmdline = processCmdline(l.pid);
        }
        const PortRule *r = matchRule(l.process, l.cmdline, l.port, l.proto);
        if (r) {
            l.known = true;
            l.knownName = r->name;
            l.purpose = r->purpose;
            l.web = r->web;
            l.path = r->path;
            l.scheme = r->scheme;
            l.rule = int(r - rules().constData());
        }
        const QString k = l.key();
        const auto it = index.constFind(k);
        if (it == index.constEnd()) {
            index.insert(k, out.size());
            out << l;
            continue;
        }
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
// 进程识别规则库：通用知识（进程名与标准/上游默认口），某台机器上的私有约定不进这里。
namespace {
PortRule rule(const char *name, const char *purpose, const char *processRe,
              const char *cmdlineRe, quint16 pmin, quint16 pmax,
              bool web, const char *path, const char *scheme,
              bool protoAny, Proto proto, bool portOnly)
{
    PortRule r;
    r.name      = QString::fromUtf8(name);
    r.purpose   = QString::fromUtf8(purpose);
    r.processRe = QString::fromUtf8(processRe);
    r.cmdlineRe = QString::fromUtf8(cmdlineRe);
    r.portMin   = pmin;
    r.portMax   = pmax;
    r.web       = web;
    r.path      = QString::fromUtf8(path);
    r.scheme    = QString::fromUtf8(scheme);
    r.protoAny  = protoAny;
    r.proto     = proto;
    r.portOnly  = portOnly;
    return r;
}
// comm 整串匹配，正则缓存起来（每 10 秒扫一次，每条现编译太浪费）。
bool commMatches(const QString &pattern, const QString &comm)
{
    if (pattern.isEmpty()) return true;
    static QHash<QString, QRegularExpression> cache;
    auto it = cache.find(pattern);
    if (it == cache.end())
        it = cache.insert(pattern, QRegularExpression(QStringLiteral("^(?:%1)$").arg(pattern)));
    return it.value().match(comm).hasMatch();
}
bool cmdlineMatches(const QString &needle, const QString &cmdline)
{
    return needle.isEmpty() || cmdline.contains(needle, Qt::CaseInsensitive);
}
bool portMatches(const PortRule &r, quint16 port)
{
    if (r.portMin == 0) return true;
    return port >= r.portMin && port <= (r.portMax ? r.portMax : r.portMin);
}
quint16 portOfRule(const QVector<Listener> &listeners, const QString &ruleName)
{
    for (const Listener &l : listeners)
        if (l.known && l.knownName == ruleName) return l.port;
    return 0;
}
} // namespace
const QVector<PortRule> &rules()
{
    static const QVector<PortRule> kRules = {
        rule("bmc-ctl（门户同源代理）",
             "门户的 IPMI 动作卡片落到这里，再转 ipmitool / racadm；不是给人看的网页。",
             "", "bmc-ctl", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("DSH Web GUI",
             "会话的网页控制台，地址要带 token（门户里那张要解锁的卡片就是它）。",
             "MainThread|python[0-9]*|uvicorn|gunicorn", "dsh", 0, 0,
             true, "/", "http", true, Proto::Tcp, false),
        rule("服务门户（工具箱）",
             "工具箱自己起的网页版：服务卡片 / 资源卡 / 端口速查表。",
             "server-toolbox", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("NAS 网页文档管理（nasrs docs）",
             "工具箱 NAS 页「扩展服务」里的网页版文档管理：登录后浏览 / 上传 / 下载共享目录。"
             "认命令行里的 nasrs docs serve，端口按 NAS 页填的那个（默认 8097）。",
             "nasrs", "docs serve", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("opencode 服务",
             "opencode 的本地 API 与会话端口，不是给人看的网页。",
             "opencode", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("Jellyfin 媒体服务器",
             "影视 / 音乐 / 照片的媒体库与串流端点；浏览器打开就是 Jellyfin 自己的界面。",
             "jellyfin", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("Jellyfin 媒体服务器",
             "影视 / 音乐 / 照片的媒体库与串流端点（dotnet 宿主跑的 Jellyfin）。",
             "dotnet", "jellyfin", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("AriaNg 下载台",
             "aria2 的图形面板：BT / HTTP 任务、限速与连接数。",
             "python[0-9]*|node|nginx", "ariang", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("aria2 RPC（JSON-RPC 端点）",
             "aria2c 自己监听的 RPC 端点（AriaNg 通过它下发任务），不是网页。",
             "aria2c", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("aMule 网页端",
             "eMule / aMule 的 Web 界面：队列、上传下载、服务器列表（需 aMule 登录密码）。",
             "amuled", "", 4711, 4711, true, "/", "http", true, Proto::Tcp, false),
        rule("aMule daemon 客户端口",
             "amuled 的局域网客户端端口（aMule 前端连这里），非 HTTP。",
             "amuled", "", 4712, 4712, false, "", "http", true, Proto::Tcp, false),
        rule("aMule（amuled）",
             "aMule 守护进程：4711 网页端、4712 客户端口、4662 P2P 监听口都在同一个进程里。",
             "amuled", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("VNC 原生（Xvnc 桌面）",
             "给外部 VNC 客户端直连的桌面端口（5900 + 显示号），非 HTTP。",
             "Xvnc", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("noVNC 网页控制台（websockify）",
             "把网页端口转发到 VNC：它的命令行里写着「网页口 → VNC 口」，"
             "门户的虚机卡片靠这一行配「打开控制台」。",
             "websockify", "", 0, 0, true, "/vnc.html?autoconnect=true&resize=scale",
             "http", true, Proto::Tcp, false),
        rule("QEMU 虚机（控制台 / 转发口）",
             "虚机进程：monitor / QMP socket、VNC 口与端口转发都写在它的命令行里；"
             "门户的虚机卡片能直接给它开关机。",
             "qemu-system.*|qemu-kvm", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("SSH",
             "sshd 远程登录。本工具的所有远程动作最后都走它。",
             "sshd", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("rpcbind",
             "RPC 端口映射器（NFS 之类会用到），非 HTTP。",
             "rpcbind", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("Samba 共享（smbd）",
             "SMB / CIFS 文件与打印共享（445 是 SMB2，139 是 NetBIOS 老口子）。",
             "smbd", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("Samba 名称解析（nmbd）",
             "在局域网里广播这台机器的名字，让老设备发现共享。",
             "nmbd", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("Samba AD 域映射（winbindd）",
             "把 AD 域的用户与组映射到本机，非 HTTP。",
             "winbindd", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("WS-Discovery（wsdd）",
             "让 Windows 的「网络」里出现这台机器与它的共享。",
             "wsdd", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("Avahi / mDNS（局域网发现）",
             "把本机名字广播成 <名字>.local，非 HTTP。",
             "avahi-daemon", "", 0, 0, false, "", "http", false, Proto::Udp, false),
        rule("CUPS 打印服务",
             "打印队列（IPP 631）。浏览器打开是 CUPS 自己的管理页。",
             "cupsd", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("nginx",
             "静态站点与反向代理（看命令行判断是哪个站点）；门户的旧版就是它的 pod。",
             "nginx", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("Apache（httpd）",
             "静态站点与反向代理（看命令行判断是哪个站点）。",
             "httpd", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("Docker 引擎",
             "dockerd 的本地 API（docker 客户端连这里），不是网页。",
             "dockerd", "", 0, 0, false, "", "http", true, Proto::Tcp, false),
        rule("Web 应用（gunicorn）",
             "gunicorn 起的 Web 服务（具体是哪个应用看命令行），网页多半能打开。",
             "gunicorn", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("Web 应用（uvicorn）",
             "uvicorn 起的 Web 服务（具体是哪个应用看命令行），网页多半能打开。",
             "uvicorn", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),
        rule("Node 服务",
             "node 起的服务（具体是什么看命令行），网页多半能打开。",
             "node", "", 0, 0, true, "/", "http", true, Proto::Tcp, false),

        // 标准端口那批：归属进程看不见时（非 root 跑）兜底。
        rule("SSH", "sshd 远程登录（标准口 22）。", "", "", 22, 22, false, "", "http", true, Proto::Tcp, true),
        rule("FTP", "FTP 控制与数据（21 控制、20 数据），非 HTTP。", "", "", 20, 21, false, "", "http", true, Proto::Tcp, true),
        rule("telnet", "telnet 明文远程登录，非 HTTP。", "", "", 23, 23, false, "", "http", true, Proto::Tcp, true),
        rule("SMTP", "邮件服务（25 收发、587 提交），非 HTTP。", "", "", 25, 25, false, "", "http", true, Proto::Tcp, true),
        rule("DNS", "域名解析（UDP 为主，TCP 用于大应答），非 HTTP。", "", "", 53, 53, false, "", "http", true, Proto::Tcp, true),
        rule("DHCP", "地址分配（67 服务、68 客户端），非 HTTP。", "", "", 67, 68, false, "", "http", true, Proto::Tcp, true),
        rule("Web 服务（HTTP）", "标准 HTTP 口 80。具体是什么服务看命令行 / 归属进程。",
             "", "", 80, 80, true, "/", "http", true, Proto::Tcp, true),
        rule("rpcbind", "RPC 端口映射器（NFS 之类会用到），非 HTTP。", "", "", 111, 111, false, "", "http", true, Proto::Tcp, true),
        rule("NTP", "时间同步（UDP 123），非 HTTP。", "", "", 123, 123, false, "", "http", false, Proto::Udp, true),
        rule("MSRPC / 域控", "Windows RPC（135）与 Active Directory 常用口，非 HTTP。",
             "", "", 135, 135, false, "", "http", true, Proto::Tcp, true),
        rule("NetBIOS-ssn", "NetBIOS 会话服务（139，Samba 老口子），非 HTTP。",
             "", "", 139, 139, false, "", "http", true, Proto::Tcp, true),
        rule("SNMP", "网络设备监控（UDP 161），非 HTTP。", "", "", 161, 161, false, "", "http", false, Proto::Udp, true),
        rule("LDAP", "目录服务（389 明文、636 TLS），非 HTTP。", "", "", 389, 389, false, "", "http", true, Proto::Tcp, true),
        rule("Web 服务（HTTPS）", "标准 HTTPS 口 443。具体是什么服务看命令行 / 归属进程。",
             "", "", 443, 443, true, "/", "https", true, Proto::Tcp, true),
        rule("SMB / Active Directory", "SMB 文件与打印共享（445），非 HTTP。",
             "", "", 445, 445, false, "", "http", true, Proto::Tcp, true),
        rule("IPP 打印", "打印服务（631）。浏览器打开是 CUPS 的管理页。",
             "", "", 631, 631, true, "/", "http", true, Proto::Tcp, true),
        rule("mDNS / DNS-SD", "局域网服务发现（UDP 5353），非 HTTP。",
             "", "", 5353, 5353, false, "", "http", false, Proto::Udp, true),
        rule("VNC 原生", "VNC 桌面（5900 + 显示号），给外部 VNC 客户端直连，非 HTTP。",
             "", "", 5900, 5999, false, "", "http", true, Proto::Tcp, true),
        rule("RDP 远程桌面", "RDP（3389，xrdp / Windows），走 RDP 客户端连，不是网页。",
             "", "", 3389, 3389, false, "", "http", true, Proto::Tcp, true),
        rule("Web 服务（HTTP 备用口）", "HTTP 备用口 8080。具体是什么服务看命令行 / 归属进程。",
             "", "", 8080, 8080, true, "/", "http", true, Proto::Tcp, true),
        rule("Web 服务（HTTPS 备用口）", "HTTPS 备用口 8443。具体是什么服务看命令行 / 归属进程。",
             "", "", 8443, 8443, true, "/", "https", true, Proto::Tcp, true),
        rule("Jellyfin 媒体服务器", "Jellyfin 的默认口（8096）；媒体库与串流端点。",
             "", "", 8096, 8096, true, "/", "http", true, Proto::Tcp, true),
        // 默认口兜底（旧引擎/旧单元没有 /run/nasrs-docs/port 时用）：服务以 root 跑而扫描器
        // 不是 root 时，读不到归属进程；自定义端口靠上面的运行时小纸条认，这一条只管 8097。
        rule("NAS 网页文档管理（nasrs docs）",
             "工具箱 NAS 页「扩展服务」里的网页版文档管理（默认口 8097）："
             "登录后浏览 / 上传 / 下载共享目录。",
             "", "", 8097, 8097, true, "/", "http", true, Proto::Tcp, true),
        rule("AriaNg 下载台", "aria2 面板的默认口（6800）；上游默认把面板与 RPC 都放这里。",
             "", "", 6800, 6800, true, "/", "http", true, Proto::Tcp, true),
        rule("aria2 RPC（JSON-RPC 端点）", "aria2c 的 RPC 端点（6801 是上游默认口），不是网页。",
             "", "", 6801, 6801, false, "", "http", true, Proto::Tcp, true),
        rule("aMule 网页端", "aMule 内置 Web 界面的默认口（4711），需 aMule 登录密码。",
             "", "", 4711, 4711, true, "/", "http", true, Proto::Tcp, true),
        rule("MySQL / MariaDB", "数据库（3306），非 HTTP。", "", "", 3306, 3306, false, "", "http", true, Proto::Tcp, true),
        rule("PostgreSQL", "数据库（5432），非 HTTP。", "", "", 5432, 5432, false, "", "http", true, Proto::Tcp, true),
        rule("Redis", "内存键值服务（6379），非 HTTP。", "", "", 6379, 6379, false, "", "http", true, Proto::Tcp, true),
        rule("memcached", "缓存服务（11211），非 HTTP。", "", "", 11211, 11211, false, "", "http", true, Proto::Tcp, true),
        rule("MongoDB", "文档数据库（27017），非 HTTP。", "", "", 27017, 27017, false, "", "http", true, Proto::Tcp, true),
        rule("Elasticsearch", "搜索与索引（9200 是 HTTP，浏览器能打开）。",
             "", "", 9200, 9200, true, "/", "http", true, Proto::Tcp, true),
        rule("RabbitMQ 管理台", "RabbitMQ 的管理 API（15672），浏览器打开是管理界面。",
             "", "", 15672, 15672, true, "/", "http", true, Proto::Tcp, true),
        rule("MQTT", "物联网消息总线（1883），非 HTTP。", "", "", 1883, 1883, false, "", "http", true, Proto::Tcp, true),
    };
    return kRules;
}
const PortRule *matchRule(const QString &process, const QString &cmdline,
                          quint16 port, Proto proto)
{
    const QVector<PortRule> &all = rules();
    for (const PortRule &r : all) {
        if (r.portOnly) continue;
        if (!r.protoAny && r.proto != proto) continue;
        if (!portMatches(r, port)) continue;
        if (!cmdlineMatches(r.cmdlineRe, cmdline)) continue;
        if (!commMatches(r.processRe, process)) continue;
        return &r;
    }
    // 扫描器读不到归属进程时（服务以 root 跑），靠 nasrs 写的运行时端口小纸条认自定义端口。
    const quint16 docsPort = docsRuntimePort();
    if (docsPort != 0 && proto == Proto::Tcp && port == docsPort) {
        for (const PortRule &r : all) {
            if (r.portOnly) continue;
            if (r.processRe == QLatin1String("nasrs")
                && r.cmdlineRe == QLatin1String("docs serve"))
                return &r;
        }
    }
    for (const PortRule &r : all) {
        if (!r.portOnly) continue;
        if (!r.protoAny && r.proto != proto) continue;
        if (!portMatches(r, port)) continue;
        return &r;
    }
    return nullptr;
}
quint16 dshPort(const QVector<Listener> &listeners)
{
    return portOfRule(listeners, QString::fromUtf8("DSH Web GUI"));
}
quint16 bmcPort(const QVector<Listener> &listeners)
{
    return portOfRule(listeners, QString::fromUtf8("bmc-ctl（门户同源代理）"));
}
// 扫描结果 → 速查表行：同一规则的多个端口并一行，没命中的按归属进程并行。
QVector<PortNote> tableFromScan(const QVector<Listener> &listeners)
{
    QHash<QString, int> index;
    QVector<PortNote> out;
    auto loopbackOnly = [](const Listener &l) {
        for (const QString &b : l.binds)
            if (b != QLatin1String("127.0.0.1") && b != QLatin1String("::1")) return false;
        return true;
    };
    for (const Listener &l : listeners) {
        if (l.port == 0) continue;
        const QString key = l.rule >= 0          ? QString("r%1/%2").arg(l.rule).arg(int(l.proto))
                          : !l.process.isEmpty() ? QString("p%1/%2").arg(l.process).arg(int(l.proto))
                                                 : QString("u%1/%2").arg(int(l.proto)).arg(l.port);
        const int slot = index.value(key, -1);
        if (slot < 0) {
            PortNote n;
            n.proto = l.proto;
            n.matched = l.known;
            n.process = l.process;
            n.pid = l.pid;
            n.ports << l.port;
            n.name = l.known ? l.knownName
                             : (l.process.isEmpty() ? QString("端口 %1").arg(int(l.port))
                                                    : l.process);
            n.detail = l.known
                           ? l.purpose
                           : (l.cmdline.isEmpty()
                                  ? QString("归属进程看不到（非 root 跑时别人的 socket 读不到）")
                                  : QString("识别规则没命中 · 命令行：%1").arg(l.cmdline));
            n.loopbackOnly = loopbackOnly(l);
            index.insert(key, out.size());
            out << n;
            continue;
        }
        PortNote &ex = out[slot];
        if (!ex.ports.contains(l.port)) ex.ports << l.port;
        if (ex.pid <= 0 && l.pid > 0) { ex.pid = l.pid; ex.process = l.process; }
        if (l.known) ex.matched = true;
        ex.loopbackOnly = ex.loopbackOnly && loopbackOnly(l);
    }
    for (PortNote &n : out) {
        QStringList labels;
        for (const quint16 p : n.ports)
            labels << (n.proto == Proto::Udp ? QString("%1/UDP").arg(int(p))
                                             : QString::number(int(p)));
        n.portLabel = labels.join(QStringLiteral(" / "));
        n.detail += n.loopbackOnly ? QString(" · 只监听回环（只本机能连）")
                                   : QString(" · 对局域网开放");
    }
    std::sort(out.begin(), out.end(), [](const PortNote &a, const PortNote &b) {
        if (a.proto != b.proto) return int(a.proto) < int(b.proto);
        const int ma = a.ports.isEmpty() ? 0 : *std::min_element(a.ports.begin(), a.ports.end());
        const int mb = b.ports.isEmpty() ? 0 : *std::min_element(b.ports.begin(), b.ports.end());
        return ma < mb;
    });
    return out;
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
