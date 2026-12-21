#include "qemudetect.h"
#include "vmconfig.h"
#include "qemuargs.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <csignal>
#include <unistd.h>
// 小工具。
namespace {
// 容器里跑的时候宿主的根在 /host（c00 桌面容器就是这么挂的）： 路径原样不存在、加上 /host 就存在，就用 /host 那份。裸机上跑自然原样存在。
QString mapPath(const QString &p)
{
    if (p.isEmpty()) return p;
    if (QFileInfo::exists(p)) return p;
    const QString inHost = QStringLiteral("/host") + p;
    if (QFileInfo::exists(inHost)) return inHost;
    return p;
}
// shell 单引号转义（手写开机命令拼进 sh -c 用）。
QString shQuote(const QString &s)
{
    QString out(1, QLatin1Char('\''));
    for (const QChar c : s) {
        if (c == QLatin1Char('\'')) out += QLatin1String("'\\''");
        else out += c;
    }
    return out + QLatin1Char('\'');
}
bool isQemuBinary(const QString &arg)
{
    const QString base = QFileInfo(arg).fileName();
    return base.startsWith(QLatin1String("qemu-system-"))
        || base == QLatin1String("qemu-kvm")
        || base.startsWith(QLatin1String("qemu-kvm-"));
}
// 从 "unix:/path,server,nowait" 取出 /path。
QString unixSockOf(const QString &val)
{
    QString v = val;
    if (v.startsWith(QLatin1String("unix:"))) v = v.mid(5);
    return v.section(QLatin1Char(','), 0, 0);
}
// 把 "unix:<path>,server=on,wait=off" 里的路径换成 newPath，参数部分原样保留。
QString rewriteSocketArg(const QString &arg, const QString &newPath)
{
    // 第一个逗号之后才是参数（server=on,wait=off），路径本身不含逗号。
    const int comma = arg.indexOf(QLatin1Char(','));
    const QString params = comma >= 0 ? arg.mid(comma) : QString();
    return QLatin1String("unix:") + newPath + params;
}
// socket 目录创建失败（普通用户建不了 /run/ServerToolbox）时，落到用户运行目录。
QString fallbackSockDir()
{
    const QString dir = QString("/run/user/%1/ServerToolbox").arg(getuid());
    if (QFileInfo::exists(dir)) return dir;
    return QDir().mkpath(dir) ? dir : QString();
}
// "-vnc" 的值：":11" / "0.0.0.0:11" / "0.0.0.0::5911" → 绝对端口。
int vncPortOf(const QString &val)
{
    const QString v = val.section(QLatin1Char(','), 0, 0);
    const int dbl = v.indexOf(QLatin1String("::"));
    if (dbl >= 0) {
        bool ok = false;
        const int p = v.mid(dbl + 2).toInt(&ok);
        return ok ? p : 0;
    }
    const int col = v.lastIndexOf(QLatin1Char(':'));
    if (col < 0) return 0;
    bool ok = false;
    const int disp = v.mid(col + 1).toInt(&ok);
    if (!ok || disp < 0 || disp > 99) return 0;
    return 5900 + disp;
}
// 读一条 /proc/<pid>/cmdline（NUL 分隔）。
QStringList readCmdline(int pid)
{
    QFile f(QStringLiteral("/proc/%1/cmdline").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray raw = f.readAll();
    QStringList out;
    for (const QByteArray &part : raw.split('\0')) {
        if (!part.isEmpty()) out << QString::fromLocal8Bit(part);
    }
    return out;
}
int pidFromFile(const QString &path)
{
    QFile f(mapPath(path));
    if (!f.open(QIODevice::ReadOnly)) return 0;
    bool ok = false;
    const int pid = QString::fromLatin1(f.readAll().trimmed()).toInt(&ok);
    return ok && pid > 0 ? pid : 0;
}
bool procAlive(int pid)
{
    return pid > 0 && QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid));
}
// websockify 命令行（"websockify 0.0.0.0:6090 127.0.0.1:5911 --web=…"） 认出「网页端口 → VNC 端口」。
QHash<int, int> scanNoVNCProxies()
{
    QHash<int, int> map;
    const QStringList dirs = QDir("/proc").entryList(QDir::Dirs, QDir::NoSort);
    for (const QString &d : dirs) {
        bool ok = false;
        const int pid = d.toInt(&ok);
        if (!ok || pid <= 0) continue;
        const QStringList argv = readCmdline(pid);
        if (argv.isEmpty()) continue;
        const QString base = QFileInfo(argv.first()).fileName();
        if (base != QLatin1String("websockify") && !base.startsWith(QLatin1String("websockify")))
            continue;
        QStringList pos;
        for (int i = 1; i < argv.size(); ++i) {
            if (argv.at(i).startsWith(QLatin1Char('-'))) continue;
            pos << argv.at(i);
        }
        if (pos.size() < 2) continue;
        static const QRegularExpression tailPort(":(\\d{2,5})$");
        const int web = tailPort.match(pos.at(pos.size() - 2))
                            .captured(1).toInt();
        const int vnc = tailPort.match(pos.last()).captured(1).toInt();
        if (web > 0 && vnc >= 5900 && vnc <= 5999 && !map.contains(vnc))
            map.insert(vnc, web);
    }
    return map;
}
PortalVM parseQemuProc(int pid, const QStringList &fullArgv)
{
    PortalVM v;
    v.source = QStringLiteral("proc");
    v.running = true;
    v.pid = pid;
    int at = -1;
    for (int i = 0; i < fullArgv.size(); ++i)
        if (isQemuBinary(fullArgv.at(i))) { at = i; break; }
    if (at < 0) return v;
    const QStringList argv = fullArgv.mid(at);
    v.argv = argv;
    for (int i = 1; i < argv.size(); ++i) {
        const QString &a = argv.at(i);
        const QString next = i + 1 < argv.size() ? argv.at(i + 1) : QString();
        if (a == QLatin1String("-name") && !next.isEmpty()) {
            QString n = next.section(QLatin1Char(','), 0, 0);
            if (n.startsWith(QLatin1String("guest="))) n = n.mid(6);
            if (v.name.isEmpty()) v.name = n;
            ++i;
        } else if (a == QLatin1String("-smp") && !next.isEmpty()) {
            v.cpu = next.section(QLatin1Char(','), 0, 0).toInt();
            ++i;
        } else if (a == QLatin1String("-monitor") && !next.isEmpty()) {
            v.monSock = unixSockOf(next);
            ++i;
        } else if (a == QLatin1String("-qmp") && !next.isEmpty()) {
            v.qmpSock = unixSockOf(next);
            ++i;
        } else if (a == QLatin1String("-pidfile") && !next.isEmpty()) {
            v.pidfile = next;
            ++i;
        } else if (a == QLatin1String("-vnc") && !next.isEmpty()) {
            v.vncPort = vncPortOf(next);
            ++i;
        } else if ((a == QLatin1String("-drive") || a == QLatin1String("-cdrom")
                    || a == QLatin1String("-blockdev") || a == QLatin1String("-device"))
                   && v.diskPath.isEmpty()) {
            static const QRegularExpression fileRe("file=([^,]+)");
            const auto m = fileRe.match(a == QLatin1String("-device") ? next : a);
            if (m.hasMatch()) v.diskPath = m.captured(1);
            if (a == QLatin1String("-cdrom")) v.diskPath = next;
        } else if (a == QLatin1String("-netdev")) {
            static const QRegularExpression fwd("hostfwd=\\w+:[^:]*:(\\d{1,5})-");
            auto it = fwd.globalMatch(next);
            while (it.hasNext()) v.fwdPorts << it.next().captured(1).toInt();
            ++i;
        }
    }
    if (v.name.isEmpty())
        v.name = v.diskPath.isEmpty()
                     ? QString("qemu-%1").arg(pid)
                     : QFileInfo(v.diskPath).completeBaseName();
    for (int i = 1; i + 1 < argv.size(); ++i) {
        if (argv.at(i) == QLatin1String("-m")) {
            QString s = argv.at(i + 1);
            const bool g = s.endsWith(QLatin1Char('G'), Qt::CaseInsensitive);
            const bool m = s.endsWith(QLatin1Char('M'), Qt::CaseInsensitive);
            if (g || m) s.chop(1);
            v.memMB = s.toInt() * (g ? 1024 : 1);
            break;
        }
    }
    if (v.pid <= 0 && !v.pidfile.isEmpty()) {
        const int p = pidFromFile(v.pidfile);
        if (procAlive(p)) v.pid = p;
    }
    return v;
}
// 工具箱虚机管理（vms.toml）里的配置 → PortalVM。
QVector<PortalVM> scanVmsConfig(const QString &vmsPath)
{
    QVector<PortalVM> out;
    VMConfigManager mgr(vmsPath);
    if (!mgr.load()) return out;
    for (const VMConfig &c : mgr.vms()) {
        if (c.vmType != QLatin1String("qemu") && !c.vmType.isEmpty()) continue;
        PortalVM v;
        v.source = QStringLiteral("toolbox");
        v.name = c.name;
        v.memMB = c.memory;
        v.cpu = c.cpu;
        v.diskPath = c.systemDiskPath();
        if (c.vnc >= 0) v.vncPort = 5900 + c.vnc;
        v.argv = QStringList{c.qemuBinary}
                 + buildQemuArgs(c, serviceSocketPath(c.name));
        if (c.runAsService)
            v.blockStart = QString("这台虚机在虚机管理里勾了「以服务运行」，"
                                   "请到虚机管理页开关机（门户这边不写 systemd 单元）");
        else if (c.qemuRunRoot)
            v.blockStart = QString("这台虚机要以 root 跑 QEMU（PCI 直通），"
                                   "请到虚机管理页开关机（门户这边不提权）");
        out << v;
    }
    return out;
}
// 启动：二进制包装（容器里要用宿主的 ld.so 跑宿主的 qemu）。
bool wrapBinary(const QString &binIn, QString *program, QStringList *prefix,
                QString *error)
{
    static const QStringList loaders = {
        QStringLiteral("/host/lib64/ld-linux-x86-64.so.2"),
        QStringLiteral("/host/lib/ld-linux-x86-64.so.2"),
        QStringLiteral("/host/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2"),
    };
    const QString loader = [&] {
        for (const QString &l : loaders)
            if (QFileInfo::exists(l)) return l;
        return QString();
    }();
    if (binIn.startsWith(QLatin1String("/host/"))) {
        if (loader.isEmpty()) {
            *error = QString("要跑宿主上的 %1，但找不到宿主的动态加载器（ld.so）")
                         .arg(binIn);
            return false;
        }
        *program = loader;
        *prefix = QStringList{"--library-path",
                              "/host/usr/lib64:/host/lib64:/host/usr/lib:/host/lib",
                              binIn};
        return true;
    }
    const QString local = QFileInfo(binIn).isAbsolute()
                              ? binIn : QStandardPaths::findExecutable(binIn);
    if (!local.isEmpty() && QFileInfo::exists(local)) {
        *program = local;
        return true;
    }
    const QString hostBin = QStringLiteral("/host")
        + (binIn.startsWith(QLatin1Char('/')) ? binIn : QStringLiteral("/") + binIn);
    if (QFileInfo::exists(hostBin)) {
        if (loader.isEmpty()) {
            *error = QString("要跑宿主上的 %1，但找不到宿主的动态加载器（ld.so）")
                         .arg(hostBin);
            return false;
        }
        *program = loader;
        *prefix = QStringList{"--library-path",
                              "/host/usr/lib64:/host/lib64:/host/usr/lib:/host/lib",
                              hostBin};
        return true;
    }
    *error = QString("找不到虚机程序 %1（本机和 /host 里都没有）").arg(binIn);
    return false;
}
// 参数里出现的绝对路径：原样打不开、加 /host 能打开，就换成 /host 那份 （虚机的盘、iso、monitor socket 都在宿主的路径上）。
QStringList remapArgs(const QStringList &argsIn)
{
    if (!QFileInfo::exists(QStringLiteral("/host"))) return argsIn;
    static const QRegularExpression pathRe("(/[A-Za-z0-9][^\\s,]*)");
    QStringList out;
    for (const QString &a : argsIn) {
        QString rewritten;
        int last = 0;
        auto it = pathRe.globalMatch(a);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString cand = m.captured(1);
            rewritten += a.mid(last, m.capturedStart() - last);
            if (!QFileInfo::exists(cand)
                && QFileInfo::exists(QStringLiteral("/host") + cand))
                rewritten += QStringLiteral("/host") + cand;
            else
                rewritten += cand;
            last = m.capturedEnd();
        }
        if (last == 0) out << a;
        else out << rewritten + a.mid(last);
    }
    return out;
}
// 扫一遍 /proc 找这台虚机的进程（启动后确认真起来了 / 拿最新 socket）。
const PortalVM *findRunning(const QVector<PortalVM> &vms, const QString &name)
{
    for (const PortalVM &v : vms)
        if (v.running && v.name == name) return &v;
    return nullptr;
}
QVector<PortalVM> g_cache;
qint64 g_cacheAt = 0;
QString g_cacheKey;
QString g_lastVmsPath;
} // namespace
// PortalVM 的文案。
QString PortalVM::consoleUrl(const QString &host) const
{
    if (webPort > 0)
        return QString("http://%1:%2/vnc.html?autoconnect=true&resize=scale")
            .arg(host).arg(webPort);
    if (vncPort > 0)
        return QString("%1:%2").arg(host).arg(vncPort);
    return QString();
}
QString PortalVM::stateText() const
{
    if (!running) return QString("已停止");
    QString t = pid > 0 ? QString("运行中（pid %1）").arg(pid) : QString("运行中");
    if (vncPort > 0) t += QString(" · VNC %1").arg(vncPort);
    if (webPort > 0) t += QString(" · 网页控制台 %1").arg(webPort);
    return t;
}
QString PortalVM::sourceText() const
{
    return source == QLatin1String("toolbox")
        ? QString("来自工具箱的虚机管理（按配置现拼开机命令）")
        : QString("从 qemu 进程认出来（不是工具箱建的实例）");
}
QString PortalVM::noteText() const
{
    QStringList bits;
    bits << sourceText();
    if (memMB > 0 || cpu > 0) {
        QString spec;
        if (memMB > 0) spec += QString("%1MB 内存").arg(memMB);
        if (cpu > 0)   spec += (spec.isEmpty() ? "" : " · ") + QString("%1 vCPU").arg(cpu);
        bits << spec;
    }
    if (!fwdPorts.isEmpty()) {
        QStringList ps;
        for (int p : fwdPorts) ps << QString::number(p);
        bits << QString("端口转发 %1").arg(ps.join(", "));
    }
    if (!diskPath.isEmpty()) bits << diskPath;
    return bits.join(" · ");
}
QString PortalVM::startReason() const
{
    if (!blockStart.isEmpty()) return blockStart;
    if (running) return QString("这台虚机已经在运行");
    if (argv.size() <= 1)
        return QString("没有可用的开机命令（它退出前没被记录到，删掉卡片重建吧）");
    return QString();
}
QStringList QemuVm::splitArgs(const QString &line)
{
    QStringList out;
    QString cur;
    bool inS = false, inD = false, has = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar c = line.at(i);
        if (c == QLatin1Char('\\') && !inS && i + 1 < line.size()) { cur += line.at(++i); has = true; continue; }
        if (c == QLatin1Char('\'') && !inD) { inS = !inS; has = true; continue; }
        if (c == QLatin1Char('"') && !inS) { inD = !inD; has = true; continue; }
        if ((c == QLatin1Char(' ') || c == QLatin1Char('\t')) && !inS && !inD) {
            if (has) { out << cur; cur.clear(); has = false; }
            continue;
        }
        cur += c;
        has = true;
    }
    if (has) out << cur;
    return out;
}
QString QemuVm::joinArgs(const QStringList &args)
{
    QStringList quoted;
    for (const QString &a : args) quoted << shQuote(a);
    return quoted.join(QLatin1Char(' '));
}
// scan。
void QemuVm::invalidate()
{
    g_cacheAt = 0;
}
QVector<PortalVM> QemuVm::scan(const QString &vmsPath)
{
    const QString key = vmsPath;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (key == g_cacheKey && now - g_cacheAt < 5000 && !g_cache.isEmpty())
        return g_cache;
    if (key != g_cacheKey) g_cache.clear();
    g_cacheKey = key;
    g_lastVmsPath = key;
    g_cacheAt = now;
    QVector<PortalVM> out = scanVmsConfig(vmsPath);
    const QHash<int, int> proxies = scanNoVNCProxies();
    const QStringList dirs = QDir("/proc").entryList(QDir::Dirs, QDir::NoSort);
    QVector<PortalVM> procs;
    for (const QString &d : dirs) {
        bool ok = false;
        const int pid = d.toInt(&ok);
        if (!ok || pid <= 0) continue;
        const QStringList argv = readCmdline(pid);
        if (argv.isEmpty()) continue;
        bool isQemu = false;
        for (const QString &a : argv)
            if (isQemuBinary(a)) { isQemu = true; break; }
        if (!isQemu) continue;
        PortalVM v = parseQemuProc(pid, argv);
        if (v.webPort <= 0 && v.vncPort > 0) v.webPort = proxies.value(v.vncPort, 0);
        procs << v;
    }
    for (const PortalVM &p : procs) {
        bool merged = false;
        for (PortalVM &v : out) {
            const bool byName = v.name == p.name;
            const bool byDisk = !v.diskPath.isEmpty() && p.argv.join(' ').contains(v.diskPath);
            if (!byName && !byDisk) continue;
            v.running = true;
            v.pid = p.pid;
            v.monSock = p.monSock;
            v.qmpSock = p.qmpSock.isEmpty() ? v.qmpSock : p.qmpSock;
            v.pidfile = p.pidfile;
            if (v.vncPort <= 0) v.vncPort = p.vncPort;
            if (v.webPort <= 0) v.webPort = p.webPort;
            merged = true;
            break;
        }
        if (!merged) out << p;
    }
    std::sort(out.begin(), out.end(), [](const PortalVM &a, const PortalVM &b) {
        if (a.running != b.running) return a.running;
        return a.name < b.name;
    });
    g_cache = out;
    return out;
}
// 开机 / 关机 / 强制停止。
bool QemuVm::start(const PortalVM &vm, QString *error)
{
    const QStringList argv = vm.argv;
    if (vm.running) { *error = QString("「%1」已经在运行").arg(vm.name); return false; }
    if (argv.isEmpty()) { *error = QString("「%1」没有开机命令").arg(vm.name); return false; }
    if (!vm.blockStart.isEmpty()) { *error = vm.blockStart; return false; }
    QString program;
    QStringList prefix;
    if (!wrapBinary(argv.first(), &program, &prefix, error)) return false;
    QStringList args = prefix + remapArgs(argv.mid(1));
    for (int i = 0; i < args.size(); ++i) {
        const QString &a = args.at(i);
        if ((a == QLatin1String("-monitor") || a == QLatin1String("-qmp"))
            && i + 1 < args.size()) {
            QString sock = unixSockOf(args.at(i + 1));
            if (sock.isEmpty()) continue;
            const QFileInfo si(sock);
            if (!si.absoluteDir().exists()) QDir().mkpath(si.absolutePath());
            if (!si.absoluteDir().exists()) {
                // 当前用户建不了 socket 目录（服务模式的 /run/ServerToolbox 只有
                // systemd 单元以 root 跑时才会建），退回用户运行目录再拼路径。
                const QString dir = fallbackSockDir();
                if (dir.isEmpty()) {
                    *error = QString("无法创建 socket 目录 %1（无权限，用户运行目录也不可用）")
                                 .arg(sock);
                    return false;
                }
                args[i + 1] = rewriteSocketArg(args.at(i + 1), dir + "/" + si.fileName());
                sock = dir + "/" + si.fileName();
            }
            if (QFileInfo::exists(sock)) QFile::remove(sock);
        } else if (a == QLatin1String("-pidfile") && i + 1 < args.size()) {
            const int oldPid = pidFromFile(args.at(i + 1));
            if (!procAlive(oldPid) && QFileInfo::exists(mapPath(args.at(i + 1))))
                QFile::remove(mapPath(args.at(i + 1)));
        }
    }
    QString logDir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (logDir.isEmpty()) logDir = QDir::tempPath();
    QDir().mkpath(logDir);
    QString safeName = vm.name;
    safeName.replace(QRegularExpression("[^\\w\\-]"), "_");
    const QString log = logDir + QString("/vm-%1.log").arg(safeName);
    QString inner;
    QStringList quoted;
    quoted << shQuote(program);
    for (const QString &a : args) quoted << shQuote(a);
    inner = quoted.join(' ') + QString(" >> %1 2>&1 < /dev/null").arg(shQuote(log));
    const bool haveSetsid = QFileInfo::exists(QStringLiteral("/usr/bin/setsid"))
                         || QFileInfo::exists(QStringLiteral("/bin/setsid"));
    const QString shCmd = haveSetsid
        ? QString("setsid /bin/sh -c %1").arg(shQuote(inner))
        : inner;
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start("/bin/sh", QStringList{"-c", shCmd});
    if (!p.waitForStarted(3000)) {
        *error = QString("起不了虚机：%1").arg(p.errorString());
        return false;
    }
    p.waitForFinished(5000);
    const QString shOut = QString::fromUtf8(p.readAll()).trimmed();
    for (int i = 0; i < 20; ++i) {
        g_cacheAt = 0;
        const QVector<PortalVM> after = scan(g_lastVmsPath);
        bool found = false;
        for (const PortalVM &v : after)
            if (v.running && v.name == vm.name) { found = true; break; }
        if (!found) {
            const QStringList dirs = QDir("/proc").entryList(QDir::Dirs, QDir::NoSort);
            for (const QString &d : dirs) {
                const QStringList argv2 = readCmdline(d.toInt());
                if (argv2.contains("-name") && argv2.indexOf("-name") + 1 < argv2.size()) {
                    QString n = argv2.at(argv2.indexOf("-name") + 1).section(',', 0, 0);
                    if (n.startsWith(QLatin1String("guest="))) n = n.mid(6);
                    if (n == vm.name) { found = true; break; }
                }
            }
        }
        if (found) return true;
        QThread::msleep(300);
    }
    QString tail;
    QFile lf(log);
    if (lf.open(QIODevice::ReadOnly)) {
        const QByteArray all = lf.readAll();
        tail = QString::fromUtf8(all.right(400)).trimmed();
    }
    if (tail.isEmpty() && !shOut.isEmpty()) tail = shOut;
    *error = QString("6 秒内没看到「%1」的进程。日志最后：%2")
                 .arg(vm.name, tail.isEmpty() ? QString("（%1 是空的）").arg(log) : tail);
    return false;
}
bool QemuVm::powerdown(const PortalVM &vm, QString *error)
{
    if (!vm.running) { *error = QString("「%1」没在运行").arg(vm.name); return false; }
    const QString sock = !vm.monSock.isEmpty() ? mapPath(vm.monSock)
                       : !vm.qmpSock.isEmpty() ? mapPath(vm.qmpSock) : QString();
    if (sock.isEmpty() || !QFileInfo::exists(sock)) {
        *error = QString("「%1」没找到 monitor / QMP socket（命令行里没写，或文件已不在），"
                         "只能用「强制停止」").arg(vm.name);
        return false;
    }
    QLocalSocket s;
    s.connectToServer(sock, QIODevice::ReadWrite);
    if (!s.waitForConnected(2000)) {
        *error = QString("连不上 %1：%2").arg(sock, s.errorString());
        return false;
    }
    QByteArray greeting;
    if (s.waitForReadyRead(2000)) greeting = s.readAll();
    auto writeRead = [&](const QByteArray &cmd) -> QByteArray {
        s.write(cmd);
        if (!s.waitForBytesWritten(1500)) return {};
        if (s.waitForReadyRead(2000)) return s.readAll();
        return {};
    };
    if (greeting.contains("\"QMP\"")) {
        writeRead("{\"execute\":\"qmp_capabilities\"}\n");
        const QByteArray resp = writeRead("{\"execute\":\"system_powerdown\"}\n");
        s.disconnectFromServer();
        if (resp.contains("\"error\"")) {
            *error = QString("QMP 拒绝：%1").arg(QString::fromUtf8(resp.left(200)));
            return false;
        }
        return true;
    }
    const QByteArray resp = writeRead("system_powerdown\n");
    s.disconnectFromServer();
    Q_UNUSED(resp);
    return true;
}
bool QemuVm::forceStop(const PortalVM &vm, QString *error)
{
    int pid = vm.pid;
    if (!procAlive(pid) && !vm.pidfile.isEmpty()) {
        const int p = pidFromFile(vm.pidfile);
        if (procAlive(p)) pid = p;
    }
    if (!procAlive(pid)) { *error = QString("「%1」没在运行").arg(vm.name); return false; }
    ::kill(pid, SIGTERM);
    for (int i = 0; i < 17; ++i) {
        if (!procAlive(pid)) break;
        QThread::msleep(300);
    }
    if (procAlive(pid)) {
        ::kill(pid, SIGKILL);
        for (int i = 0; i < 10; ++i) {
            if (!procAlive(pid)) break;
            QThread::msleep(200);
        }
    }
    if (procAlive(pid)) {
        *error = QString("pid %1 收到 SIGTERM / SIGKILL 还在（root 起的？工具箱没权限杀它）")
                     .arg(pid);
        return false;
    }
    if (!vm.pidfile.isEmpty() && QFileInfo::exists(vm.pidfile))
        QFile::remove(vm.pidfile);
    return true;
}
