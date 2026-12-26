#include "nascontroller.h"
#include "nasmodel.h"
#include "logger.h"
#include "portscan.h"
#include <QProcess>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QDir>
#include <QCoreApplication>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <unistd.h>
// 定义在 privPrefix 旁边；probe() 在文件更前面用到它，先声明。
static bool selinuxEnforcingNow();
// 已在本机实证的 LIO 事实（解析 /lib/modules/.../*.ko 的 modinfo 与 Ubuntu 包内容得到。
// 卷名白名单：mdadm 的名字会进 /dev/md-<name> 与命令行， 留空格里路径分隔符就可能造出意外的设备路径。
static bool safeVolumeName(const QString &name)
{
    static const QRegularExpression re("^[A-Za-z0-9][A-Za-z0-9._-]{0,31}$");
    return re.match(name).hasMatch();
}
// 设备路径必须是 /dev/ 下的规范路径，且不含 ".."。
static bool safeDevicePath(const QString &p)
{
    if (!p.startsWith("/dev/")) return false;
    if (p.contains("..")) return false;
    if (p.contains(' ') || p.contains('\n')) return false;
    return true;
}
// 在 PATH 之外再找一遍 sbin。这不只是修 "明明装了 mdadm 却说没装" 的显示问题。
static QString findTool(const QString &name)
{
    QString p = QStandardPaths::findExecutable(name);
    if (!p.isEmpty()) return p;
    static const QStringList extra = {
        "/usr/sbin/", "/sbin/", "/usr/local/sbin/",
        "/usr/bin/", "/usr/local/bin/",
    };
    for (const QString &d : extra) {
        const QString cand = d + name;
        if (QFileInfo::exists(cand) && QFileInfo(cand).isExecutable())
            return cand;
    }
    return QString();
}
// ── Jellyfin 落点与运行状态（全部只读：不起子进程、不提权、不碰 systemd）── 官方 tarball 解出来在。
static quint16 jellyfinPort() { return 8096; }
static QString jellyfinBinaryPath()
{
    static const QStringList cands = {
        QStringLiteral("/usr/lib64/jellyfin/jellyfin"),
        QStringLiteral("/usr/lib/jellyfin/jellyfin"),
        QStringLiteral("/usr/bin/jellyfin"),
    };
    for (const QString &c : cands)
        if (QFileInfo(c).isExecutable()) return c;
    return findTool(QStringLiteral("jellyfin"));
}
// web 客户端在不在：缺了服务起得来、界面是空的。两处都看（tarball 把 web 搬去 /usr/share 并留一个软链，apt/RPM 系随包放在安装目录下）。
static bool jellyfinWebPresent()
{
    static const QStringList cands = {
        QStringLiteral("/usr/share/jellyfin-web/index.html"),
        QStringLiteral("/usr/lib64/jellyfin/jellyfin-web/index.html"),
        QStringLiteral("/usr/lib/jellyfin/jellyfin-web/index.html"),
    };
    for (const QString &c : cands)
        if (QFileInfo(c).isFile()) return true;
    return false;
}
// 单元名。包会带自己的单元，本工具装的写在 /etc/systemd/system。两处都认；空 = 没有单元文件，起不了服务。
static QString jellyfinUnitName()
{
    static const QStringList cands = {
        QStringLiteral("/etc/systemd/system/jellyfin.service"),
        QStringLiteral("/usr/lib/systemd/system/jellyfin.service"),
        QStringLiteral("/usr/lib/systemd/system/jellyfin.service"),
    };
    for (const QString &c : cands)
        if (QFileInfo(c).isFile()) return QStringLiteral("jellyfin");
    return QString();
}
// 进程在不在：翻 /proc/<pid>/comm。
static bool jellyfinProcessRunning()
{
    QDir proc("/proc");
    const QStringList pids = proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &pid : pids) {
        bool ok = false;
        pid.toInt(&ok);
        if (!ok) continue;
        QFile f(QStringLiteral("/proc/") + pid + QStringLiteral("/comm"));
        if (!f.open(QIODevice::ReadOnly)) continue;
        if (QString::fromUtf8(f.readAll()).trimmed() == QLatin1String("jellyfin"))
            return true;
    }
    return false;
}
// 8096 真在监听吗：读内核账本。用 portscan 那份解析，不依赖 ss / netstat / lsof。
static bool jellyfinPortListening()
{
    for (const char *p : { "/proc/net/tcp", "/proc/net/tcp6" }) {
        QFile f(QString::fromLatin1(p));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QVector<Ports::Listener> ls =
            Ports::parseProcNet(QString::fromUtf8(f.readAll()), Ports::Proto::Tcp);
        for (const Ports::Listener &l : ls)
            if (l.port == jellyfinPort()) return true;
    }
    return false;
}
// 本工具装时写下的版本标记（planJellyfinInstall 的最后一步，root 建、644 可读）。
static QString jellyfinVersionMark()
{
    QFile f(QStringLiteral("/etc/server-toolbox-jellyfin.ver"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll()).trimmed();
}
static const QString kJellyfinUser = QStringLiteral("jellyfin");
QString NasController::mediaDirFor(const QString &basePath)
{
    QString p = QDir::cleanPath(basePath);
    if (p.isEmpty() || p == QStringLiteral("/")) return QStringLiteral("/media");
    if (p.endsWith(QLatin1Char('/'))) p.chop(1);
    if (p.endsWith(QStringLiteral("/media"))) return p;
    return p + QStringLiteral("/media");
}
// 媒体目录白名单。
static bool safeMediaPath(const QString &p)
{
    static const QRegularExpression re("^/[A-Za-z0-9 ._/-]{2,127}$");
    if (!re.match(p).hasMatch()) return false;
    if (p.contains(QStringLiteral(".."))) return false;
    return true;
}
NasController::NasController(QObject *parent) : QObject(parent) {}
// 生成命令时把工具名换成绝对路径，避免 QProcess 在非登录 shell 下找不到。
QString NasController::resolvedProgram(const QString &name) const
{
    static const QStringList pathOnly = { "sudo", "tee", "bash", "sh" };
    if (pathOnly.contains(name)) return name;
    const QString p = findTool(name);
    return p.isEmpty() ? name : p;
}
// 引擎认不认 docs：跑一次 `nasrs docs check --config <一个不存在的配置>`。
static bool candidateSupportsDocs(const QString &bin)
{
    QProcess p;
    QString out;
    QObject::connect(&p, &QProcess::readyReadStandardOutput,
                     [&]() { out += QString::fromUtf8(p.readAllStandardOutput()); });
    QObject::connect(&p, &QProcess::readyReadStandardError,
                     [&]() { out += QString::fromUtf8(p.readAllStandardError()); });
    p.start(bin, { "docs", "check", "--config", "/tmp/opus-nonexistent-for-probe.conf" });
    if (!p.waitForFinished(4000)) return false;
    out += QString::fromUtf8(p.readAllStandardOutput());
    out += QString::fromUtf8(p.readAllStandardError());
    return Nas::engineSupportsDocs(out);
}
// 候选里第一个真认 docs 的引擎（顺序与 nasrsBinaryPath 一致）。找不到返回空串。
static QString docsEngineCandidate()
{
    QStringList cands = NasController::nasrsCandidates();
    const QString onPath = QStandardPaths::findExecutable("nasrs");
    if (!onPath.isEmpty()) cands << onPath;
    for (const QString &c : cands) {
        if (!QFileInfo::exists(c) || !QFileInfo(c).isExecutable()) continue;
        if (candidateSupportsDocs(c)) return c;
    }
    return QString();
}
QString NasController::nasrsBinaryPath()
{
    for (const QString &c : nasrsCandidates())
        if (QFileInfo::exists(c) && QFileInfo(c).isExecutable()) return c;
    const QString onPath = QStandardPaths::findExecutable("nasrs");
    return onPath;
}
QStringList NasController::nasrsCandidates()
{
    const QString exeDir = QCoreApplication::applicationDirPath();
    return {
        exeDir + "/nasrs",
        exeDir + "/../lib/nasrs",
        "/usr/local/bin/nasrs",
        "/usr/bin/nasrs",
    };
}
QString NasController::mergerfsBinaryPath()
{
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QStringList cands = {
        exeDir + "/mergerfs",
        exeDir + "/../lib/mergerfs",
        "/usr/local/bin/mergerfs",
        "/usr/bin/mergerfs",
    };
    for (const QString &c : cands)
        if (QFileInfo::exists(c) && QFileInfo(c).isExecutable()) return c;
    return QStandardPaths::findExecutable("mergerfs");
}
// systemd 的单元目录，多列几家不是图省事：多数发行版这几家是同一份（symlink）。
static QStringList smbUnitDirs()
{
    return { "/etc/systemd/system", "/usr/lib/systemd/system", "/lib/systemd/system",
             "/usr/lib64/systemd/system", "/lib64/systemd/system" };
}
// 本机的 Samba 单元名（smbd / smb / 空）。候选与理由见 Nas::smbUnitName。
static QString smbUnit()
{
    return Nas::smbUnitName(smbUnitDirs());
}
// SMB 的三份路径。
static QString smbMainConf()    { return "/etc/samba/smb.conf"; }
static QString smbFragmentDir() { return "/etc/samba/smb.d"; }
static QString smbIndexPath()   { return "/etc/samba/server-toolbox.conf"; }
// 主配置全文。读不到返回空串（界面把"读不到"当成没有主配置，不猜内容）。
static QString readSmbMainConf()
{
    QFile f(smbMainConf());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}
// 片段目录里现有的 .conf（不含索引）。目录不存在时是空表。以普通用户读：目录是 install -m 0755 建的，世界可读，不需要提权。
static QStringList smbExistingFragments()
{
    QDir dir(smbFragmentDir());
    if (!dir.exists()) return {};
    const QStringList all = dir.entryList({"*.conf"}, QDir::Files, QDir::Name);
    QStringList out;
    for (const QString &f : all) out << dir.absoluteFilePath(f);
    return out;
}
QStringList NasController::smbFragmentNames() const
{
    QDir dir(smbFragmentDir());
    if (!dir.exists()) return {};
    return dir.entryList({"*.conf"}, QDir::Files, QDir::Name);
}
QString NasController::mainConfText() const
{
    return readSmbMainConf();
}
bool NasController::needsPriv(const QVector<Step> &steps)
{
    for (const Step &s : steps)
        if (s.program == QLatin1String("sudo")) return true;
    return false;
}
QString NasController::privLabel(const QVector<Step> &steps)
{
    QStringList lines;
    for (const Step &s : steps) {
        if (s.subs.isEmpty()) { lines << s.describe; continue; }
        QStringList subs;
        for (const Step::Sub &sb : s.subs) subs << sb.describe;
        lines << QString::fromUtf8("%1（里面 %2 条：%3）")
                      .arg(s.describe).arg(s.subs.size()).arg(subs.join(QStringLiteral(" | ")));
    }
    return lines.join(QStringLiteral(" ; "));
}
NasController::Env NasController::probe() const
{
    Env e;
    e.mdadm       = !findTool("mdadm").isEmpty();
    e.targetCli   = !findTool("targetcli").isEmpty();
    e.losetup     = !findTool("losetup").isEmpty();
    e.nasrsBinary = !nasrsBinaryPath().isEmpty();
    e.mergerfsBinary = !mergerfsBinaryPath().isEmpty();
    e.selinuxEnforcing = selinuxEnforcingNow();
    QString osrText;
    {
        QFile osr("/etc/os-release");
        if (osr.open(QIODevice::ReadOnly | QIODevice::Text))
            osrText = QString::fromUtf8(osr.readAll());
    }
    e.aptFamily = Nas::aptInstallable(osrText);
    e.aptAvailable = !findTool("apt-get").isEmpty();
    {
        const bool haveDnf    = !findTool("dnf").isEmpty();
        const bool havePacman = !findTool("pacman").isEmpty();
        e.pkg = Nas::detectPkgManager(osrText, e.aptAvailable, haveDnf, havePacman);
    }
    for (const Nas::DepSpec &s : Nas::nasDepSpecs())
        if (findTool(s.binary).isEmpty())
            e.missingDeps << s.binary;
    e.missingDepLabels = Nas::dependencyLabels(e.missingDeps);
    e.fuseDevice = QFileInfo::exists("/dev/fuse");
    e.fuseMount  = !findTool("fusermount3").isEmpty() || !findTool("fusermount").isEmpty();
e.smbd     = !findTool("smbd").isEmpty();
e.testparm = !findTool("testparm").isEmpty();
e.smbUnit    = smbUnit();
e.smbService = !e.smbUnit.isEmpty();
    const QString smbConfText = readSmbMainConf();
    e.smbConfPresent = QFileInfo(smbMainConf()).isReadable();
    e.smbIncludeOk = Nas::smbIncludePresent(smbConfText, smbIndexPath());
    e.jellyfinBinary = jellyfinBinaryPath();
    e.jellyfinWeb    = jellyfinWebPresent();
    e.jellyfinUnit   = jellyfinUnitName();
    e.jellyfinActive = jellyfinProcessRunning();
    e.jellyfinPort   = jellyfinPortListening();
    e.ffmpeg         = !findTool(QStringLiteral("ffmpeg")).isEmpty();
    e.jellyfinVer    = jellyfinVersionMark();
    // configfs 是否挂载：LIO 的一切都建立在它上面。
    QFile mounts("/proc/mounts");
    if (mounts.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QString t = QString::fromUtf8(mounts.readAll());
        e.configfsMounted = t.contains(" configfs ");
    }
    const QString kern = QSysInfo::kernelVersion();
    const QStringList modDirs = {
        QString("/lib/modules/%1/kernel/drivers/target").arg(kern),
    };
    for (const QString &d : modDirs) {
        QDir dir(d);
        if (!dir.exists()) continue;
        const QStringList all = dir.entryList({"target_core_mod.ko*"}, QDir::Files);
        if (!all.isEmpty()) { e.kernelModules = true; break; }
    }
    if (!e.mdadm)         e.missing << "mdadm（内核 RAID 工具）";
    if (!e.targetCli)     e.missing << "targetcli / targetcli-fb（LIO 配置工具）";
    if (!e.configfsMounted) e.missing << "configfs 未挂载（mount -t configfs configfs /sys/kernel/config）";
    if (!e.kernelModules) e.missing << "target_core_mod 内核模块";
    return e;
}
QVector<Nas::ExistingArray>
NasController::existingArrays(const QStringList &localMountPoints) const
{
    QVector<Nas::ExistingArray> out;
    {
        QFile f("/proc/mdstat");
        if (f.open(QIODevice::ReadOnly | QIODevice::Text))
            out += Nas::parseMdstat(QString::fromUtf8(f.readAll()));
    }
    {
        QFile f("/proc/mounts");
        QString mountsText;
        if (f.open(QIODevice::ReadOnly | QIODevice::Text))
            mountsText = QString::fromUtf8(f.readAll());
        for (const QString &mp : Nas::mergerfsMountPoints(mountsText)) {
            QString pol;
            const QStringList srcs = Nas::mergerfsXattrSources(mp, &pol);
            Nas::ExistingArray a;
            a.engine = Nas::Engine::MergerFs;
            a.name = mp;
            a.members = srcs;
            a.policyOption = pol;
            a.mounted = true;
            a.note = QString::fromUtf8("mergerfs · %1").arg(mp);
            const QString lab = Nas::mergerPolicyLabelForOption(pol);
            if (!lab.isEmpty()) a.note += QString::fromUtf8("，策略 %1").arg(lab);
            out << a;
        }
    }
    {
        QDir proc("/proc");
        const QStringList pids = proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        QStringList seen;
        for (const QString &pid : pids) {
            bool ok = false;
            pid.toInt(&ok);
            if (!ok) continue;
            QFile f("/proc/" + pid + "/cmdline");
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QByteArray raw = f.readAll();
            if (raw.isEmpty()) continue;
            QStringList argv;
            for (const QByteArray &a : raw.split('\0'))
                if (!a.isEmpty()) argv << QString::fromUtf8(a);
            QStringList sources;
            QString mountPoint;
            if (!Nas::mergerfsCmdlineSources(argv, &sources, &mountPoint)) continue;
            if (mountPoint.isEmpty()) continue;
            const QString mp = QDir::cleanPath(mountPoint);
            for (QString &s : sources) s = QDir::cleanPath(s);
            int hit = -1;
            for (int i = 0; i < out.size(); ++i)
                if (out[i].engine == Nas::Engine::MergerFs && out[i].name == mp) {
                    hit = i;
                    break;
                }
            if (hit >= 0) {
                if (out[hit].members.isEmpty()) out[hit].members = sources;
                continue;
            }
            if (seen.contains(mp)) continue;
            seen << mp;
            Nas::ExistingArray a;
            a.engine = Nas::Engine::MergerFs;
            a.name = mp;
            a.members = sources;
            a.mounted = true;
            a.note = QString::fromUtf8("mergerfs · %1").arg(mp);
            out << a;
        }
    }
    {
        QFile f("/etc/fstab");
        QString text;
        if (f.open(QIODevice::ReadOnly | QIODevice::Text))
            text = QString::fromUtf8(f.readAll());
        for (const Nas::ExistingArray &a : Nas::parseFstabMerger(text)) {
            int hit = -1;
            for (int i = 0; i < out.size(); ++i)
                if (out[i].engine == Nas::Engine::MergerFs && out[i].name == a.name) {
                    hit = i;
                    break;
                }
            if (hit >= 0) {
                if (out[hit].members.isEmpty()) out[hit].members = a.members;
                continue;
            }
            out << a;
        }
    }
    {
        const QString fn = Nas::mergerMetaFileName();
        QSet<QString> known;
        for (const Nas::ExistingArray &a : out)
            if (a.engine == Nas::Engine::MergerFs) known << a.name;
        for (const QString &root : localMountPoints) {
            if (root.isEmpty()) continue;
            QFile mf(QDir(root).filePath(fn));
            if (!mf.open(QIODevice::ReadOnly)) continue;
            QStringList srcs;
            QString mp, pol;
            if (!Nas::parseMergerMeta(mf.readAll(), &srcs, &mp, &pol)) continue;
            if (mp.isEmpty() || known.contains(mp)) continue;
            known << mp;
            Nas::ExistingArray a;
            a.engine = Nas::Engine::MergerFs;
            a.name = mp;
            a.members = srcs;
            a.policyOption = pol;
            a.mounted = false;
            a.note = QString::fromUtf8("mergerfs · %1（未挂载）").arg(mp);
            const QString lab = Nas::mergerPolicyLabelForOption(pol);
            if (!lab.isEmpty()) a.note += QString::fromUtf8("，策略 %1").arg(lab);
            out << a;
        }
    }
    {
        QMap<QString, Nas::ExistingArray> byVol;
        QStringList scanRoots = localMountPoints;
        for (const Nas::ExistingArray &a : out)
            if (a.engine == Nas::Engine::MergerFs && !a.name.isEmpty())
                scanRoots << a.name;
        for (const QString &root : scanRoots) {
            if (root.isEmpty()) continue;
            const QStringList metas = QDir(root).entryList(
                QStringList() << "*.nas-mirror.meta.json", QDir::Files);
            for (const QString &f : metas) {
                QFile mf(root + "/" + f);
                if (!mf.open(QIODevice::ReadOnly)) continue;
                QString vol, pm, sm; bool de = false, au = false;
                if (!Nas::parseMirrorMeta(mf.readAll(), &vol, &pm, &sm, &de, &au)) continue;
                if (vol.isEmpty()) continue;
                Nas::ExistingArray a;
                a.engine = Nas::Engine::MirrorRs;
                a.name = vol;
                a.primaryMount = pm;
                a.secondaryMount = sm;
                a.deleteExtras = de;
                a.autoSync = au;
                a.members = QStringList() << pm << sm;
                a.note = QString::fromUtf8("自研镜像「%1」（主 %2 / 副 %3）").arg(vol, pm, sm);
                byVol.insert(vol, a);
            }
            const QStringList dirs =
                QDir(root).entryList(QStringList() << "*.nas-mirror",
                                     QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QString &dir : dirs) {
                const QString vol = dir.left(dir.size() - int(qstrlen(".nas-mirror")));
                if (vol.isEmpty()) continue;
                Nas::ExistingArray &a = byVol[vol];
                if (a.engine != Nas::Engine::MirrorRs) {
                    a.engine = Nas::Engine::MirrorRs;
                    a.name = vol;
                    a.note = QString::fromUtf8("自研镜像「%1」").arg(vol);
                }
                if (!a.members.contains(root)) a.members << root;
            }
        }
        for (auto &a : byVol) out << a;
    }
    // 顺序固定下来，界面上的颜色才不会每次刷新都换一遍： 先 mdadm、再 mergerfs、最后镜像，同类按名字排。
    std::sort(out.begin(), out.end(),
              [](const Nas::ExistingArray &a, const Nas::ExistingArray &b) {
                  if (a.engine != b.engine) return int(a.engine) < int(b.engine);
                  return a.name < b.name;
              });
    return out;
}
// 注意 --assume-clean：不写全同步能省时间，但**前提是磁盘上确实是空的**。
static QStringList privPrefix()
{
    return (geteuid() == 0) ? QStringList{}
        : QStringList{ QStringLiteral("-S"), QStringLiteral("-p"), QString() };
}
// 提权步的 program 与 args，一次成型。约定：program 永远是"要 spawn 的那个程序"，args 是 argv[1..]。
static QString privProgram(const QStringList &priv, const QString &target)
{
    return priv.isEmpty() ? target : QStringLiteral("sudo");
}
static QStringList privArgs(const QStringList &priv, const QString &target,
                            const QStringList &targetArgs)
{
    QStringList a = priv;
    if (!priv.isEmpty()) a << target;
    a += targetArgs;
    return a;
}
QVector<NasController::Step>
NasController::planMdadmCreate(const Nas::Plan &plan, const QString &arrayName) const
{
    QVector<Step> steps;
    if (!safeVolumeName(arrayName)) return steps;
    QStringList devs;
    for (const Nas::Member &m : plan.members) {
        if (!safeDevicePath(m.device)) return steps;
        devs << m.device;
    }
    if (devs.size() < 2) return steps;
    const QString dev = "/dev/md-" + arrayName;
    const QStringList priv = privPrefix();
    Step s;
    s.program = privProgram(priv, "mdadm");
    s.args = privArgs(priv, "mdadm", { "--create", dev,
               "--level=raid0",
               "--raid-devices=" + QString::number(devs.size()),
               "--chunk=" + QString::number(plan.stripeChunkKiB) + "K",
               "--run" });
    s.args += devs;
    s.describe = QString("创建 RAID0 %1（%2 个成员，条带 %3 KiB）"
                         "—— 会抹掉这些分区上的数据")
                   .arg(dev).arg(devs.size()).arg(plan.stripeChunkKiB);
    s.destructive = true;
    steps.append(s);
    return steps;
}
// SELinux 现在是不是 Enforcing：/sys/fs/selinux/enforce 里 "1" 是，"0" 是 Permissive，文件不存在 = 没开。
static bool selinuxEnforcingNow()
{
    QFile f("/sys/fs/selinux/enforce");
    if (!f.open(QIODevice::ReadOnly)) return false;
    return f.readAll().trimmed() == "1";
}
// 这个路径是不是一个已经在用的 mergerfs 挂载点。
static bool isMergerfsMountPoint(const QString &path)
{
    QFile f("/proc/mounts");
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QString clean = QDir::cleanPath(path);
    for (const QByteArray &line : f.readAll().split('\n')) {
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() < 3) continue;
        if (parts.at(2) != "fuse.mergerfs") continue;
        QString mp = QString::fromUtf8(parts.at(1));
        mp.replace("\\040", " ");
        if (QDir::cleanPath(mp) == clean) return true;
    }
    return false;
}
// 挂载那一条命令（建目录 + 挂载 + 写元数据，一次授权）。
static QVector<NasController::Step>
mergerfsMountSteps(const QStringList &sources, const QString &mountPoint,
                   const QString &policyOption);
// 自研 RAID0 已经整条撤掉（nasrs 里的 serve/raid.rs/nbd.rs 一起删），原因写在 README 里：导出层从来没有实现。
QVector<NasController::Step>
NasController::planMergerfsCreate(const Nas::Plan &plan, const QString &mountPoint) const
{
    QVector<Step> steps;
    if (plan.engine != Nas::Engine::MergerFs) return steps;
    if (!safeVolumeName(plan.volumeName)) return steps;
    if (plan.members.size() < Nas::kMergerMinMembers) return steps;
    if (!Nas::validateMountPoint(mountPoint).isEmpty()) return steps;
    QStringList srcs;
    for (const Nas::Member &m : plan.members) {
        if (!Nas::validateMergerSource(m.filePath).isEmpty()) return steps;
        srcs << m.filePath;
    }
    if (!Nas::mergerSourcesConflict(srcs).isEmpty()) return steps;
    const QStringList priv = privPrefix();
    Step mkd;
    mkd.program = privProgram(priv, "install");
    mkd.args = privArgs(priv, "install", { "-d", "-m", "0755", mountPoint });
    mkd.describe = QString("创建挂载目录 %1（mergerfs 的挂载点）").arg(mountPoint);
    mkd.destructive = false;
    steps.append(mkd);
    return steps;
}
QVector<NasController::Step>
NasController::planMergerfsMount(const Nas::Plan &plan, const QString &mountPoint) const
{
    QVector<Step> steps;
    const auto pre = planMergerfsCreate(plan, mountPoint);
    if (pre.isEmpty()) return steps;
    QStringList srcs;
    for (const Nas::Member &m : plan.members) srcs << m.filePath;
    const auto mount = mergerfsMountSteps(srcs, mountPoint,
                                          Nas::mergerPolicyOption(plan.mergerPolicy));
    if (mount.isEmpty()) return steps;
    return pre + mount;
}
// mergerfs 挂载那一条命令：**建目录 + 挂载 + 把卷的定义写进各 source** 合成一条 提权脚本（经一次 sudo）。
static QVector<NasController::Step>
mergerfsMountSteps(const QStringList &sources, const QString &mountPoint,
                   const QString &policyOption)
{
    const QString bin = NasController::mergerfsBinaryPath();
    if (bin.isEmpty()) return {};
    const QStringList priv = privPrefix();
    auto shq = [](const QString &t) {
        QString q = t;
        q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        return QLatin1Char('\'') + q + QLatin1Char('\'');
    };
    QStringList merged;
    for (const QString &a : Nas::mergerfsArgsForOption(sources, mountPoint, policyOption))
        merged << shq(a);
    const QString meta = Nas::mergerMetaText(sources, mountPoint, policyOption);
    QString metaWrites;
    for (const QString &s : sources)
        metaWrites += QStringLiteral(" && printf %s %1 > %2")
                          .arg(shq(meta),
                                shq(QDir(s).filePath(Nas::mergerMetaFileName())));
    const QString scriptSafe = QStringLiteral("install -d -m 0755 %1 && %2 %3%4")
                                   .arg(shq(mountPoint), shq(bin),
                                        merged.join(QStringLiteral(" ")), metaWrites);
    NasController::Step mt;
    mt.program = privProgram(priv, "bash");
    mt.args = privArgs(priv, "bash", { QStringLiteral("-c"), scriptSafe });
    mt.describe = QString("mergerfs：把 %1 个分区并成 %2（策略 %3，可用 = 各分区空闲之和），"
                          "并把卷的定义写进各分区的 %4")
                      .arg(int(sources.size())).arg(mountPoint)
                      .arg(Nas::mergerPolicyLabelForOption(policyOption),
                             Nas::mergerMetaFileName());
    mt.destructive = false;
    return { mt };
}
// 重挂：照记录挂 —— 挂载点、成员、策略三样全取自记录，界面那三样（①那一格填的 目录、②选的那条策略、面板上此刻选中的分区）一律不参与。
QVector<NasController::Step>
NasController::planMergerfsRemount(const Nas::ExistingArray &rec) const
{
    QVector<Step> steps;
    if (rec.engine != Nas::Engine::MergerFs) return steps;
    if (rec.mounted) return steps;
    const QString mp = QDir::cleanPath(rec.name);
    if (!Nas::validateRecordedMountPoint(mp).isEmpty()) return steps;
    QStringList srcs;
    for (const QString &s : rec.members) {
        const QString p = QDir::cleanPath(s);
        if (!Nas::validateMergerSource(p).isEmpty()) return steps;
        srcs << p;
    }
    if (srcs.size() < Nas::kMergerMinMembers) return steps;
    if (!Nas::mergerSourcesConflict(srcs).isEmpty()) return steps;
    for (const QString &s : srcs)
        if (mp == s || mp.startsWith(s + "/")) return steps;
    const QString pol = Nas::safeMergerPolicyOption(rec.policyOption);
    if (pol.isEmpty()) return steps;
    return mergerfsMountSteps(srcs, mp, pol);
}
// 用 targetcli 而不是手写 configfs：configfs 的目录名和属性名写错会留下 删不掉的残核，targetcli 失败则是可撤销的。参数未查证前不猜。
QVector<NasController::Step>
NasController::planIscsiExport(const QString &backingPath, const QString &iqn,
                               const QString &portalIp, bool allowAnon) const
{
    QVector<Step> steps;
    if (!safeDevicePath(backingPath)) return steps;
    // IQN 必须全小写且形如 iqn.YYYY-MM.domain:suffix —— configfs 对 大小写和非法字符直接回 EINVAL。
    static const QRegularExpression iqnRe(
        "^iqn\\.[0-9]{4}-[0-9]{2}\\.[a-z0-9._-]+(:[a-z0-9._-]+)?$");
    if (!iqnRe.match(iqn).hasMatch()) return steps;
    QString baName = backingPath;
    baName.remove("/dev/");
    baName.replace('/', '-');
    baName.replace(QRegularExpression("[^A-Za-z0-9-]"), "-");
    baName = "nas_" + baName.left(28);
    const char *mods[] = { "target_core_mod", "target_core_iblock", "iscsi_target_mod" };
    const char *whys[] = { "LIO 核心",
                           "IBLOCK 插件（/backstores/block，导出块设备用）",
                           "iSCSI 目标插件" };
    const QStringList priv = privPrefix();
    for (int i = 0; i < 3; ++i) {
        Step m;
        m.program = privProgram(priv, "modprobe");
        m.args = privArgs(priv, "modprobe", { mods[i] });
        m.describe = QString("加载 %1 —— %2").arg(mods[i], whys[i]);
        m.destructive = false;
        steps.append(m);
    }
    Step modconf;
    modconf.program = privProgram(priv, "tee");
    modconf.args = privArgs(priv, "tee",
                            { "/etc/modules-load.d/server-toolbox-iscsi.conf" });
    modconf.stdinLines = { "target_core_mod", "target_core_iblock", "iscsi_target_mod" };
    modconf.describe = "写入 /etc/modules-load.d/server-toolbox-iscsi.conf"
                       "（内容：target_core_mod / target_core_iblock / iscsi_target_mod）";
    modconf.destructive = false;
    steps.append(modconf);
    QStringList cmds;
    cmds << QString("backstores/block create name=%1 dev=%2").arg(baName, backingPath);
    cmds << QString("iscsi/ create %1").arg(iqn);
    cmds << QString("cd /iscsi/%1/tpg1").arg(iqn);
    cmds << QString("luns/ create /backstores/block/%1").arg(baName);
    if (!portalIp.isEmpty())
        cmds << QString("portals/ create %1").arg(portalIp);
    if (allowAnon) {
        cmds << "set attribute generate_node_acls=1";
        cmds << "set attribute cache_dynamic_acls=1";
        cmds << "set attribute demo_mode_write_protect=0";
        cmds << "set parameter AuthMethod=None";
    } else {
        cmds << "set attribute generate_node_acls=0";
        cmds << "set attribute demo_mode_write_protect=1";
    }
    Step tc;
    tc.program = privProgram(priv, "targetcli");
    tc.args = privArgs(priv, "targetcli", { "auto_save_on_exit=false", "-" });
    tc.describe = QString("用 targetcli 导出 %1 为 %2%3")
                      .arg(backingPath, iqn,
                           portalIp.isEmpty() ? "（监听 0.0.0.0，全网可连）"
                                              : QString("，监听 %1").arg(portalIp));
    tc.destructive = false;
    tc.stdinLines = cmds;
    steps.append(tc);
    return bundlePrivRuns(steps, QString("导出 iSCSI %1").arg(iqn));
}
QVector<NasController::Step>
NasController::planIscsiTeardown(const QString &iqn, const QString &backingPath) const
{
    QVector<Step> steps;
    static const QRegularExpression iqnRe(
        "^iqn\\.[0-9]{4}-[0-9]{2}\\.[a-z0-9._-]+(:[a-z0-9._-]+)?$");
    if (!iqnRe.match(iqn).hasMatch()) return steps;
    QString baName = backingPath;
    baName.remove("/dev/");
    baName.replace('/', '-');
    baName.replace(QRegularExpression("[^A-Za-z0-9-]"), "-");
    baName = "nas_" + baName.left(28);
    QStringList cmds;
    cmds << QString("/iscsi delete %1").arg(iqn);
    cmds << QString("/backstores/block delete %1").arg(baName);
    const QStringList priv = privPrefix();
    Step tc;
    tc.program = privProgram(priv, "targetcli");
    tc.args = privArgs(priv, "targetcli", { "auto_save_on_exit=false", "-" });
    tc.describe = QString("撤销 %1 的导出（先删 target 再删 backstore）").arg(iqn);
    tc.destructive = false;
    tc.stdinLines = cmds;
    steps.append(tc);
    if (backingPath.startsWith("/dev/loop")) {
        Step l;
        l.program = privProgram(priv, "losetup");
        l.args = privArgs(priv, "losetup", { "-d", backingPath });
        l.describe = QString("释放回环设备 %1").arg(backingPath);
        l.destructive = false;
        steps.append(l);
    }
    return bundlePrivRuns(steps, QString("撤销 iSCSI 导出 %1").arg(iqn));
}
// SMB 片段文件：/etc/samba/smb.d/<name>.conf 片段靠索引文件被 Samba 读到。
static QString smbConfPath(const QString &shareName)
{
    QString n = shareName;
    n.replace(QRegularExpression("[^A-Za-z0-9._-]"), "_");
    if (n.isEmpty()) n = "share";
    return smbFragmentDir() + "/" + n + ".conf";
}
// POSIX 单引号转义（同 planMergerfsMount 里的写法）：把要进脚本的 token 原样包起来。
static QString shq(const QString &t)
{
    QString q = t;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}
// 把一批 root 命令合成**一次**提权脚本。起因是真机上的现象：点② 之后密码框一个接一个，输对了也继续问。
QVector<NasController::Step>
NasController::bundlePrivSteps(const QVector<Step> &steps, const QString &describe) const
{
    if (steps.isEmpty()) return {};
    static const QString kDelim = QStringLiteral("SERVER-TOOLBOX-EOF");
    const QStringList priv = privPrefix();
    QString script = QStringLiteral("set -e\n");
    QVector<Step::Sub> subs;
    for (const Step &s : steps) {
        const QString progName = (s.program == QLatin1String("sudo"))
                                     ? s.args.value(priv.size()) : s.program;
        const QStringList rest = (s.program == QLatin1String("sudo"))
                                     ? s.args.mid(priv.size() + 1) : s.args;
        if (progName.isEmpty()) return {};
        const QString progPath = resolvedProgram(progName);
        QStringList toks;
        for (const QString &a : rest) toks << shq(a);
        QString line = shq(progPath);
        if (!rest.isEmpty()) line += QStringLiteral(" ") + toks.join(QStringLiteral(" "));
        if (!s.stdinLines.isEmpty()) {
            const QString body = s.stdinLines.join(QLatin1Char('\n'));
            if (body.contains(kDelim)) return {};
            if (QFileInfo(progPath).baseName() == QLatin1String("tee"))
                line += QStringLiteral(" > /dev/null");
            line += QStringLiteral(" <<'") + kDelim + QLatin1Char('\'');
            if (s.optional) line += QStringLiteral(" || true");
            script += line + QLatin1Char('\n') + body + QLatin1Char('\n') + kDelim + QLatin1Char('\n');
        } else {
            if (s.optional) line += QStringLiteral(" || true");
            script += line + QLatin1Char('\n');
        }
        Step::Sub sub;
        sub.describe = s.describe;
        sub.command = progName + QStringLiteral(" ") + rest.join(QStringLiteral(" "));
        if (!s.stdinLines.isEmpty())
            sub.command += QString("  ←正文由程序写入");
        subs.append(sub);
    }
    Step out;
    out.program = privProgram(priv, "bash");
    out.args = privArgs(priv, "bash", { QStringLiteral("-c"), script });
    out.describe = describe;
    out.subs = subs;
    for (const Step &s : steps)
        if (s.destructive) out.destructive = true;
    return { out };
}
// 整条计划：连续的需要 root 的步并成**一次**提权，其余步原样留在序列里。
QVector<NasController::Step>
NasController::bundlePrivRuns(const QVector<Step> &steps, const QString &title) const
{
    QVector<Step> out;
    QVector<Step> run;
    auto flush = [&]() {
        if (run.isEmpty()) return;
        const auto b = bundlePrivSteps(run, QString("%1（%2 条命令，一次提权）")
                                          .arg(title).arg(run.size()));
        if (b.isEmpty()) { out.clear(); return; }
        out += b;
        run.clear();
    };
    for (const Step &s : steps) {
        if (s.program == QLatin1String("sudo") || s.needsRoot) {
            run.append(s);
        } else {
            flush();
            out.append(s);
        }
    }
    flush();
    return out;
}
// SELinux Enforcing 时让 smbd 读得到这个路径。
QString NasController::selinuxSmbScript(const QString &path) const
{
    auto shq = [](const QString &t) {
        QString q = t;
        q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        return QLatin1Char('\'') + q + QLatin1Char('\'');
    };
    const QString statB = resolvedProgram("stat");
    const QString grepB = resolvedProgram("grep");
    const QString setse = resolvedProgram("setsebool");
    const QString seman = resolvedProgram("semanage");
    const QString restc = resolvedProgram("restorecon");
    return QStringLiteral("p=%1\n"
        "if %2 -f -c %T \"$p\" 2>/dev/null | %3 -q fuse; then\n"
        "  %4 -P samba_share_fusefs on >/dev/null 2>&1 || true\n"
        "elif [ -x %5 ] && [ -x %6 ]; then\n"
        "  %5 fcontext -a -t samba_share_t \"$p(/.*)?\" >/dev/null 2>&1 \\\n"
        "    || %5 fcontext -m -t samba_share_t \"$p(/.*)?\" >/dev/null 2>&1 || true\n"
        "  %6 -RF \"$p\" >/dev/null 2>&1 || true\n"
        "else\n"
        "  %4 -P samba_export_all_rw on >/dev/null 2>&1 || true\n"
        "fi\n")
        .arg(shq(path), shq(statB), shq(grepB), shq(setse), shq(seman), shq(restc));
}
QVector<NasController::Step>
NasController::planMainConfRewrite(const QString &newText, const QString &describe) const
{
    QVector<Step> steps;
    if (newText.isEmpty()) return steps;
    if (!newText.contains("[global]", Qt::CaseInsensitive)) return steps;
    if (findTool("testparm").isEmpty()) return steps;
    const QString main = smbMainConf();
    if (main.isEmpty() || !QFileInfo::exists(main)) return steps;
    const QStringList priv = privPrefix();
    Step bak;
    bak.program = privProgram(priv, "cp");
    bak.args = privArgs(priv, "cp", { "-a", main, main + ".server-toolbox.bak" });
    bak.describe = QString("备份主配置到 %1.server-toolbox.bak").arg(main);
    bak.destructive = false;
    steps.append(bak);
    Step out;
    out.program = privProgram(priv, "tee");
    out.args = privArgs(priv, "tee", { main });
    out.describe = describe;
    out.stdinLines = { newText.trimmed() };
    out.destructive = true;
    steps.append(out);
    Step check;
    check.program = privProgram(priv, "testparm");
    check.args = privArgs(priv, "testparm", { "-s", main });
    check.describe = "testparm 校验 smb.conf（语法错误在这里暴露，set -e 保证不 reload）";
    check.destructive = false;
    steps.append(check);
    const QString unit = smbUnit();
    if (unit.isEmpty()) return bundlePrivRuns(steps, QString("改写主 smb.conf：%1").arg(describe));
    Step reload;
    reload.program = "systemctl";
    reload.args = { "reload-or-restart", unit };
    reload.describe = QString("重载 %1.service 使改动生效").arg(unit);
    reload.destructive = false;
    reload.needsRoot = true;
    steps.append(reload);
    return bundlePrivRuns(steps, QString("改写主 smb.conf：%1").arg(describe));
}
QVector<NasController::Step>
NasController::planSmbShareAccess(const QString &path, const QString &user,
                                  bool chownToUser, bool selinuxLabel) const
{
    QVector<Step> steps;
    if (!Nas::validateSharePath(path).isEmpty()) return steps;
    const QStringList priv = privPrefix();
    if (chownToUser) {
        if (!Nas::validateSmbUser(user).isEmpty()) return steps;
        Step ch;
        ch.program = privProgram(priv, "chown");
        ch.args = privArgs(priv, "chown", { "-R", user, path });
        ch.describe = QString("把 %1 整棵树的属主改成 %2（smbd 以 force user=%2 落文件，"
                              "属主不对时写入报 EACCES，日志里看不出根因在目录属主上）")
                        .arg(path).arg(user);
        ch.destructive = true;
        steps.append(ch);
    }
    if (selinuxLabel && selinuxEnforcingNow()) {
        Step sel;
        sel.program = "sh";
        sel.args = QStringList{ QStringLiteral("-c"), selinuxSmbScript(path) };
        sel.describe = QString("让 Samba 能读 %1（SELinux 默认只放行带 samba_share_t 标签的路径）")
                           .arg(path);
        sel.needsRoot = true;
        sel.optional = true;
        steps.append(sel);
    }
    if (steps.isEmpty()) return steps;
    return bundlePrivRuns(steps, QString("调整 %1 的目录赋权").arg(path));
}
QVector<NasController::Step>
NasController::planSmbExport(const QString &shareName,
                             const QString &shareSection) const
{
    QVector<Step> steps;
    if (!Nas::validateShareName(shareName).isEmpty()) return steps;
    if (shareSection.trimmed().isEmpty()) return steps;
    QString sharePath;
    {
        for (const QString &line : shareSection.split('\n')) {
            const QString t = line.trimmed();
            if (t.startsWith("path =")) { sharePath = t.section('=', 1).trimmed(); break; }
        }
        if (sharePath.isEmpty()) return steps;
        if (!Nas::validateSharePath(sharePath).isEmpty()) return steps;
    }
    const QString confPath = smbConfPath(shareName);
    Step mkdir;
    mkdir.program = privProgram(privPrefix(), "install");
    mkdir.args = privArgs(privPrefix(), "install", { "-d", "-m", "0755", smbFragmentDir() });
    mkdir.describe = QString("创建 SMB 片段目录 %1").arg(smbFragmentDir());
    mkdir.destructive = false;
    steps.append(mkdir);
    Step write;
    write.program = privProgram(privPrefix(), "tee");
    write.args = privArgs(privPrefix(), "tee", { confPath });
    write.describe = QString("写入共享配置 %1（共享名 %2）").arg(confPath, shareName);
    write.stdinLines = { shareSection.trimmed() };
    write.destructive = false;
    steps.append(write);
    QStringList frags = smbExistingFragments();
    if (!frags.contains(confPath)) frags << confPath;
    frags.sort();
    bool idxOk = true;
    const QString index = Nas::smbIndexContent(frags, &idxOk);
    if (!idxOk) return {};
    Step widx;
    widx.program = privProgram(privPrefix(), "tee");
    widx.args = privArgs(privPrefix(), "tee", { smbIndexPath() });
    widx.describe = QString("重写片段索引 %1（%2 条 include，含本次的 %3）")
                        .arg(smbIndexPath()).arg(frags.size()).arg(confPath);
    widx.stdinLines = { index.trimmed() };
    widx.destructive = false;
    steps.append(widx);
    const QString mainText = readSmbMainConf();
    if (!Nas::smbIncludePresent(mainText, smbIndexPath())) {
        if (mainText.isEmpty()) return {};
        Step bak;
        bak.program = privProgram(privPrefix(), "cp");
        bak.args = privArgs(privPrefix(), "cp", { "-a", smbMainConf(), smbMainConf() + ".server-toolbox.bak" });
        bak.describe = QString("备份主配置到 %1.server-toolbox.bak").arg(smbMainConf());
        bak.destructive = false;
        steps.append(bak);
        Step mod;
        mod.program = privProgram(privPrefix(), "tee");
        mod.args = privArgs(privPrefix(), "tee", { smbMainConf() });
        mod.describe = QString("把 include = %1 加进主 smb.conf 的 [global] 段"
                               "（其余内容照原样重写）").arg(smbIndexPath());
        mod.stdinLines = { Nas::insertSmbInclude(mainText, smbIndexPath()).trimmed() };
        mod.destructive = true;
        steps.append(mod);
    }
    Step check;
    check.program = privProgram(privPrefix(), "testparm");
    check.args = privArgs(privPrefix(), "testparm", { "-s", smbMainConf() });
    check.describe = "testparm 校验 smb.conf（片段有语法错误会在这里暴露）";
    check.destructive = false;
    steps.append(check);
    if (selinuxEnforcingNow()) {
        Step sel;
        sel.program = "sh";
        sel.args = QStringList{ QStringLiteral("-c"), selinuxSmbScript(sharePath) };
        sel.describe = QString("让 Samba 能读 %1（SELinux 默认只放行带 samba_share_t 标签的路径）")
                           .arg(sharePath);
        sel.needsRoot = true;
        sel.optional = true;
        steps.append(sel);
    }
    const QString unit = smbUnit();
    const QString bundleTitle = QString("导出 SMB 共享 %1").arg(shareName);
    if (unit.isEmpty()) return bundlePrivRuns(steps, bundleTitle);
    Step reload;
    reload.program = "systemctl";
    reload.args = { "reload-or-restart", unit };
    reload.describe = QString("重载 %1.service 使新共享生效").arg(unit);
    reload.destructive = false;
    reload.needsRoot = true;
    steps.append(reload);
    {
        QString shareUser;
        for (const QString &line : shareSection.split('\n')) {
            const QString t = line.trimmed();
            if (t.startsWith("valid users =")) { shareUser = t.section('=', 1).trimmed(); break; }
        }
        if (Nas::validateSmbUser(shareUser).isEmpty()) {
            Step who;
            who.program = privProgram(privPrefix(), "pdbedit");
            who.args = privArgs(privPrefix(), "pdbedit", { "-L" });
            who.describe = QString("查映射用户 %1 在 Samba 本地密码库里有没有账号（只读，不影响导出）")
                               .arg(shareUser);
            who.optional = true;
            steps.append(who);
        }
    }
    return bundlePrivRuns(steps, bundleTitle);
}
QVector<NasController::Step>
NasController::planSmbRemove(const QString &shareName) const
{
    QVector<Step> steps;
    if (!Nas::validateShareName(shareName).isEmpty()) return steps;
    const QString confPath = smbConfPath(shareName);
    Step del;
    del.program = privProgram(privPrefix(), "rm");
    del.args = privArgs(privPrefix(), "rm", { "-f", confPath });
    del.describe = QString("删除共享配置片段 %1（撤销共享 %2）").arg(confPath, shareName);
    del.destructive = true;
    steps.append(del);
    QStringList frags = smbExistingFragments();
    frags.removeAll(confPath);
    frags.sort();
    bool idxOk = true;
    const QString index = Nas::smbIndexContent(frags, &idxOk);
    if (!idxOk) return {};
    Step widx;
    widx.program = privProgram(privPrefix(), "tee");
    widx.args = privArgs(privPrefix(), "tee", { smbIndexPath() });
    widx.describe = frags.isEmpty()
        ? QString("清空片段索引 %1（目录里已无共享）").arg(smbIndexPath())
        : QString("重写片段索引 %1（%2 条 include）").arg(smbIndexPath()).arg(frags.size());
    widx.stdinLines = { index.trimmed() };
    widx.destructive = false;
    steps.append(widx);
    const QString unit = smbUnit();
    const QString bundleTitle = QString("撤销 SMB 共享 %1").arg(shareName);
    if (unit.isEmpty()) return bundlePrivRuns(steps, bundleTitle);
    Step reload;
    reload.program = "systemctl";
    reload.args = { "reload-or-restart", unit };
    reload.describe = QString("重载 %1.service 移除共享").arg(unit);
    reload.destructive = false;
    reload.needsRoot = true;
    steps.append(reload);
    return bundlePrivRuns(steps, bundleTitle);
}
QVector<NasController::Step>
NasController::planSambaPassword(const QString &user, const QString &password) const
{
    // 用户名会进 argv（root 脚本里的参数）→ 只放行 Linux 用户名的字符集。
    static const QRegularExpression userRe("^[A-Za-z_][A-Za-z0-9_.-]{0,31}$");
    if (!userRe.match(user).hasMatch()) return {};
    if (password.isEmpty()) return {};
    if (password.contains(QLatin1Char('\n')) || password.contains(QLatin1Char('\r')))
        return {};
    Step s;
    s.program = privProgram(privPrefix(), "smbpasswd");
    s.args = privArgs(privPrefix(), "smbpasswd", { "-s", "-a", user });
    s.describe = QString("给 %1 设 Samba 密码（局域网连接共享时输入它）").arg(user);
    s.destructive = false;
    s.stdinLines = { password, password };
    QVector<Step> steps{ s };
    const QString smbclient = resolvedProgram("smbclient");
    if (smbclient.isEmpty()) return steps;
    const QString script = QStringLiteral(
        "umask 077\n"
        "f=$(mktemp /tmp/stbox-smb-auth.XXXXXX) || exit 1\n"
        "cat > \"$f\" || { rm -f \"$f\"; exit 1; }\n"
        "\"%1\" -L 127.0.0.1 -A \"$f\" -m SMB3\n"
        "rc=$?\n"
        "rm -f \"$f\"\n"
        "exit $rc\n").arg(smbclient);
    Step v;
    v.program = "sh";
    v.args = { "-c", script };
    v.describe = QString("用刚设的密码在本机登录一次，确认 Samba 接受它");
    v.destructive = false;
    v.stdinLines = { QStringLiteral("username = %1\npassword = %2").arg(user, password) };
    steps.append(v);
    return steps;
}
QVector<NasController::Step> NasController::planStop(const QString &deviceOrVolume) const
{
    QVector<Step> steps;
    if (!safeDevicePath(deviceOrVolume)) return steps;
    Step s;
    s.program = privProgram(privPrefix(), "mdadm");
    s.args = privArgs(privPrefix(), "mdadm", { "--stop", deviceOrVolume });
    s.describe = QString("停止阵列 %1（未卸载的文件系统会先失败，这是对的）")
                    .arg(deviceOrVolume);
    s.destructive = false;
    steps.append(s);
    return steps;
}
void NasController::run(const QVector<Step> &steps)
{
    if (m_queueRunning) return;
    m_queue = steps;
    m_queueIndex = 0;
    m_cancelRequested = false;
    m_queueRunning = true;
    QStringList cmds;
    for (const Step &s : steps)
        cmds << (s.program + " " + s.args.join(" "));
    Logger::log("NAS", QString("开始执行 %1 条命令：%2")
                   .arg(steps.size()).arg(cmds.join(" ; ")));
    pumpQueue();
}
void NasController::cancel()
{
    m_cancelRequested = true;
    if (m_process && m_process->state() != QProcess::NotRunning)
        m_process->terminate();
}
void NasController::pumpQueue()
{
    if (m_cancelRequested || m_queueIndex >= m_queue.size()) {
        const bool ok = !m_cancelRequested && m_queueIndex >= m_queue.size();
        m_queueRunning = false;
        emit allFinished(ok);
        return;
    }
    const Step s = m_queue.at(m_queueIndex);
    emit stepStarted(m_queueIndex, s.describe);
    if (m_process) { m_process->deleteLater(); m_process = nullptr; }
    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::finished, this, [this, s](int code) {
        const QString out = QString::fromUtf8(m_process->readAll());
        const bool ok = (code == 0);
        Logger::log("NAS", QString("%1 步骤 %2/%3 %4：%5")
                       .arg(ok ? "✅" : "❌")
                       .arg(m_queueIndex + 1).arg(m_queue.size())
                       .arg(s.program, s.args.join(" ")));
        if (!ok) {
            Logger::log("NAS", QString("❌ 步骤失败：%1（输出：%2）")
                           .arg(s.describe, out.isEmpty() ? QString("退出码 %1").arg(code) : out));
            emit stepFinished(m_queueIndex, ok, out);
            emit stepFailed(m_queueIndex, s.program,
                            out.isEmpty() ? QString("退出码 %1").arg(code) : out);
            m_queueRunning = false;
            m_queue.clear();
            emit allFinished(false);
            return;
        }
        emit stepFinished(m_queueIndex, ok, out);
        ++m_queueIndex;
        pumpQueue();
    });
    connect(m_process, &QProcess::errorOccurred, this,
            [this, s](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart) return;
        Logger::log("NAS", QString("❌ 无法启动 %1 %2：进程未起").arg(s.program, s.args.join(" ")));
        emit stepFailed(m_queueIndex, s.program, "无法启动进程");
        m_queueRunning = false;
        m_queue.clear();
        emit allFinished(false);
    });
    // 用绝对路径启动：桌面会话的 PATH 常缺 /usr/sbin。
    m_process->start(resolvedProgram(s.program), s.args);
    QByteArray in;
    if (s.program == QLatin1String("sudo") && !m_sudoPassword.isEmpty())
        in += m_sudoPassword.toUtf8() + '\n';
    for (const QString &line : s.stdinLines) {
        in += line.toUtf8();
        in += '\n';
    }
    if (!in.isEmpty()) {
        m_process->write(in);
        m_process->closeWriteChannel();
    }
}
QVector<NasController::Step>
NasController::planRaidfsUnmount(const QString &mountPoint) const
{
    QVector<Step> steps;
    if (!Nas::validateMountPoint(mountPoint).isEmpty()) return steps;
    const QStringList priv = privPrefix();
    Step um;
    um.program = privProgram(priv, "umount");
    um.args = privArgs(priv, "umount", { mountPoint });
    um.describe = QString("卸载 %1").arg(mountPoint);
    um.destructive = true;
    steps.append(um);
    return steps;
}
// 这条路线是"能真跑通"的那一条：普通用户权限、无内核模块、无 targetcli。
QVector<NasController::Step>
NasController::planMirrorCreate(const Nas::Plan &plan, bool autoSync) const
{
    QVector<Step> steps;
    if (!safeVolumeName(plan.volumeName)) return steps;
    if (plan.engine != Nas::Engine::MirrorRs) return steps;
    if (plan.members.size() != Nas::kMirrorMembers) return steps;
    const QString leafWant = plan.volumeName + ".nas-mirror";
    QStringList dirs;
    bool wholeMerge = false;
    for (int i = 0; i < plan.members.size(); ++i) {
        const QString p = plan.members.at(i).filePath;
        if (Nas::validateMirrorDir(p).isEmpty() == false) return steps;
        const bool isMergeRoot = (i == 0) && isMergerfsMountPoint(p);
        if (!isMergeRoot && p.section('/', -1) != leafWant) return steps;
        if (isMergeRoot) wholeMerge = true;
        dirs << p;
    }
    if (dirs.at(0) == dirs.at(1)) return steps;
    const QString uid = QString::number(::getuid());
    const QString gid = QString::number(::getgid());
    for (int i = 0; i < dirs.size(); ++i) {
        if (wholeMerge && i == 0) continue;
        Step s;
        s.program = privProgram(privPrefix(), "install");
        s.args = privArgs(privPrefix(), "install",
                          { "-d", "-m", "0775", "-o", uid, "-g", gid, dirs.at(i) });
        s.describe = QString::fromUtf8("%1 建副本目录 %2（属主给当前用户，后续同步不再要 root）")
                        .arg(i == 0 ? "主网" : "副本", dirs.at(i));
        s.destructive = false;
        steps.append(s);
    }
    const auto svc = planMirrorService(plan);
    steps += svc;
    const QString bin = nasrsBinaryPath();
    if (!bin.isEmpty()) {
        Step w;
        w.program = bin;
        w.args = { "mirror", "--primary", dirs.at(0), "--secondary", dirs.at(1),
                   "--write-meta", "--volume", plan.volumeName };
        if (autoSync) w.args << "--auto-sync";
        w.describe = QString::fromUtf8("登记镜像元数据（主 %1 / 副 %2），界面重开据此自动回填与画彩线")
                        .arg(dirs.at(0), dirs.at(1));
        w.destructive = false;
        steps.append(w);
    }
    return bundlePrivRuns(steps, QString("创建镜像卷 %1").arg(plan.volumeName));
}
// 常驻服务要执行引擎，但 SELinux 的 init_t 不允许执行用户家目录里的 user_home_t 二进制。
static QString mirrorServiceBinary()
{
    return QStringLiteral("/usr/local/bin/nasrs");
}
QVector<NasController::Step>
NasController::planMirrorService(const Nas::Plan &plan) const
{
    QVector<Step> steps;
    const QString src = nasrsBinaryPath();
    const QString bin = mirrorServiceBinary();
    if (src.isEmpty()) return steps;
    if (plan.members.size() != Nas::kMirrorMembers) return steps;
    const QString primaryDir = plan.members.at(0).filePath;
    const QString secondaryDir = plan.members.at(1).filePath;
    const QString unit = Nas::mirrorUnitName(plan.volumeName);
    const QString unitPath = Nas::mirrorUnitPath(plan.volumeName);
    const QString text = Nas::mirrorUnitText(plan.volumeName, primaryDir, secondaryDir, bin, 300);
    if (unit.isEmpty() || unitPath.isEmpty() || text.isEmpty()) return steps;
    if (src != bin) {
        Step cp;
        cp.program = privProgram(privPrefix(), "install");
        cp.args = privArgs(privPrefix(), "install", { "-m", "0755", "-o", "root", "-g", "root", src, bin });
        cp.describe = QString::fromUtf8(
                             "把 nasrs 引擎装到 %1（常驻服务要用稳定、可被 systemd 执行的路径）")
                             .arg(bin);
        cp.destructive = false;
        steps.append(cp);
    }
    Step wr;
    wr.program = privProgram(privPrefix(), "tee");
    wr.args = privArgs(privPrefix(), "tee", { unitPath });
    wr.stdinLines = QStringList{ text.trimmed() };
    wr.describe = QString::fromUtf8("写常驻同步服务 %1（nasrs --watch，root 跑，--preserve 保留属主）")
                      .arg(unitPath);
    wr.destructive = false;
    steps.append(wr);
    Step reload;
    reload.program = "systemctl";
    reload.args = { "daemon-reload" };
    reload.needsRoot = true;
    reload.describe = "systemctl daemon-reload（让新单元生效）";
    reload.destructive = false;
    steps.append(reload);
    Step en;
    en.program = "systemctl";
    en.args = { "enable", "--now", unit };
    en.needsRoot = true;
    en.describe = QString::fromUtf8("启用并启动 %1（开机自启，崩了自动拉起）").arg(unit);
    en.destructive = false;
    steps.append(en);
    Step chk;
    chk.program = "systemctl";
    chk.args = { "is-active", unit };
    chk.needsRoot = true;
    chk.describe = QString::fromUtf8("确认 %1 真的起来了（没起来就报错，别显示“创建成功”）").arg(unit);
    chk.destructive = false;
    steps.append(chk);
    return steps;
}
QVector<NasController::Step>
NasController::planMirrorSync(const QString &primaryDir, const QString &secondaryDir,
                              bool deleteExtras, bool autoSync,
                              const QString &volumeName) const
{
    Q_UNUSED(autoSync);
    QVector<Step> steps;
    if (!Nas::validateMirrorDir(primaryDir).isEmpty()) return steps;
    if (!Nas::validateMirrorDir(secondaryDir).isEmpty()) return steps;
    if (primaryDir == secondaryDir) return steps;
    const QString bin = nasrsBinaryPath();
    if (bin.isEmpty()) return steps;
    const QString unit = Nas::mirrorUnitName(volumeName);
    if (unit.isEmpty()) return steps;
    if (!deleteExtras) {
        Step st;
        st.program = "systemctl";
        st.args = { "start", unit };
        st.needsRoot = true;
        st.describe = QString::fromUtf8("确保常驻同步服务 %1 在跑").arg(unit);
        st.destructive = false;
        steps.append(st);
        Step wake;
        wake.program = "systemctl";
        wake.args = { "kill", "-s", "SIGUSR1", unit };
        wake.needsRoot = true;
        wake.describe = QString::fromUtf8("唤醒 %1，立刻同步一轮（不等下一个间隔）").arg(unit);
        wake.destructive = false;
        steps.append(wake);
        return bundlePrivRuns(steps, QString("同步镜像卷 %1").arg(volumeName));
    }
    Step stop;
    stop.program = "systemctl";
    stop.args = { "stop", unit };
    stop.needsRoot = true;
    stop.describe = QString::fromUtf8("先停常驻服务 %1（下面这一轮要删文件，不能两个写入方）").arg(unit);
    stop.destructive = false;
    steps.append(stop);
    Step one;
    one.program = bin;
    one.args = { "mirror", "--primary", primaryDir,
                 "--secondary", secondaryDir, "--once", "--delete-extras" };
    if (!volumeName.isEmpty() && safeVolumeName(volumeName))
        one.args << "--volume" << volumeName;
    one.describe = QString::fromUtf8("同步到副本 %1，并删除副本上主网没有的文件").arg(secondaryDir);
    one.destructive = true;
    steps.append(one);
    Step again;
    again.program = "systemctl";
    again.args = { "start", unit };
    again.needsRoot = true;
    again.describe = QString::fromUtf8("恢复常驻服务 %1").arg(unit);
    again.destructive = false;
    steps.append(again);
    return bundlePrivRuns(steps, QString("同步镜像卷 %1（含删除）").arg(volumeName));
}
QVector<NasController::Step>
NasController::planMirrorServiceRemove(const QString &volumeName) const
{
    QVector<Step> steps;
    const QString unit = Nas::mirrorUnitName(volumeName);
    const QString unitPath = Nas::mirrorUnitPath(volumeName);
    if (unit.isEmpty() || unitPath.isEmpty()) return steps;
    Step dis;
    dis.program = "systemctl";
    dis.args = { "disable", "--now", unit };
    dis.needsRoot = true;
    dis.optional = true;
    dis.describe = QString::fromUtf8("停用并停止常驻服务 %1").arg(unit);
    dis.destructive = false;
    steps.append(dis);
    Step rm;
    rm.program = "rm";
    rm.args = { "-f", unitPath };
    rm.needsRoot = true;
    rm.describe = QString::fromUtf8("删掉单元文件 %1").arg(unitPath);
    rm.destructive = false;
    steps.append(rm);
    Step reload;
    reload.program = "systemctl";
    reload.args = { "daemon-reload" };
    reload.needsRoot = true;
    reload.describe = "systemctl daemon-reload";
    reload.destructive = false;
    steps.append(reload);
    return bundlePrivRuns(steps, QString("拆除镜像服务 %1").arg(volumeName));
}
// 防火墙步骤（公共组件）。
static QString shellCmd(const QPair<QString, QStringList> &c)
{
    QStringList q;
    for (const QString &a : c.second) q << shq(a);
    return c.first + QLatin1Char(' ') + q.join(QLatin1Char(' '));
}
static QVector<NasController::Step> firewallPlanSteps(int port, const Nas::FirewallEnv &env,
                                                       bool open)
{
    QVector<NasController::Step> steps;
    const Nas::FirewallOp op = open ? Nas::firewallOpenRule(env.kind, port, env.persistPath)
                                    : Nas::firewallCloseRule(env.kind, port, env.persistPath);
    if (op.run.isEmpty()) return steps;
    QString script = QStringLiteral("set -e\n");
    const QString guard = shellCmd(op.guard);
    bool guarded = !op.guard.first.isEmpty();
    if (guarded) script += QStringLiteral("if ! ") + guard + QStringLiteral(" ; then\n");
    for (const auto &c : op.run) script += shellCmd(c) + QLatin1Char('\n');
    if (guarded) script += QStringLiteral("fi\n");
    NasController::Step s;
    s.program   = privProgram(privPrefix(), "bash");
    s.args      = privArgs(privPrefix(), "bash", { QStringLiteral("-c"), script });
    s.needsRoot = true;
    s.destructive = false;
    s.describe  = open ? Nas::firewallOpenLabel(env.kind, port)
                       : Nas::firewallCloseLabel(env.kind, port);
    steps.append(s);
    return steps;
}
// 单独放开一个端口（Jellyfin 那一格用）。端口数字先进范围判据，越界不生成步骤。
QVector<NasController::Step> NasController::planFirewallOpen(int port,
                                                              const Nas::FirewallEnv &env) const
{
    if (!Nas::validateDocsPort(port).isEmpty()) return QVector<Step>();
    return firewallPlanSteps(port, env, true);
}
// 网页文档服务：共享根与端口先过 Nas:: 那两条判据（判据在页面里也被用一次， 这里再挡一次 —— 页面被改、被绕过时，计划本身不该生成一条会写坏配置的链）。
QVector<NasController::Step>
NasController::planDocsInstall(const QString &root, int port, const QString &auth,
                               const QVector<QPair<QString, QString>> &users,
                               int systemdVersion, const Nas::FirewallEnv &fw) const
{
    QVector<Step> steps;
    if (!Nas::validateDocsRoot(root).isEmpty()) return steps;
    if (!Nas::validateDocsPort(port).isEmpty()) return steps;
    const QString src = docsEngineCandidate();
    if (src.isEmpty()) return steps;
    const QString bin = mirrorServiceBinary();
    const QString unitText = Nas::docsUnitText(bin, root, systemdVersion);
    if (unitText.isEmpty()) return steps;
    if (src != bin) {
        Step cp;
        cp.program = privProgram(privPrefix(), "install");
        cp.args = privArgs(privPrefix(), "install",
                           { "-m", "0755", "-o", "root", "-g", "root", src, bin });
        cp.describe = QString::fromUtf8("把 nasrs 引擎装到 %1（systemd 要一个稳定、"
                                        "可被执行的路径；家目录里的二进制被 SELinux 挡过）").arg(bin);
        cp.destructive = false;
        steps.append(cp);
    }
    Step cfg;
    cfg.program = privProgram(privPrefix(), "tee");
    cfg.args = privArgs(privPrefix(), "tee", { QString::fromUtf8(Nas::kDocsConfigPath) });
    cfg.stdinLines = QStringList{ Nas::docsConfigText(root, port, auth, "builtin:blue", users).trimmed() };
    cfg.describe = QString::fromUtf8("写配置 %1（共享根 %2，端口 %3，认证 %4，账号 %5 个）")
                       .arg(QString::fromUtf8(Nas::kDocsConfigPath), root)
                       .arg(port).arg(auth).arg(users.size());
    cfg.destructive = false;
    steps.append(cfg);
    Step mod;
    mod.program = privProgram(privPrefix(), "chmod");
    mod.args = privArgs(privPrefix(), "chmod", { "0640", QString::fromUtf8(Nas::kDocsConfigPath) });
    mod.describe = QString::fromUtf8("配置设成 0640（这一格将来会存口令哈希，不该人人可读）");
    mod.destructive = false;
    steps.append(mod);
    Step wr;
    wr.program = privProgram(privPrefix(), "tee");
    wr.args = privArgs(privPrefix(), "tee", { QString::fromUtf8(Nas::kDocsUnitPath) });
    wr.stdinLines = QStringList{ unitText.trimmed() };
    wr.describe = QString::fromUtf8("写 systemd 单元 %1（root 跑；systemd 版本 %2，"
                                    "%3）")
                       .arg(QString::fromUtf8(Nas::kDocsUnitPath))
                       .arg(systemdVersion)
                       .arg(systemdVersion >= 240
                            ? QString::fromUtf8("沙盒：系统只读 + 只放开共享目录")
                            : QString::fromUtf8("沙盒退成 ProtectSystem=yes（"
                                                "ReadWritePaths 要 240+，这一版没有）"));
    wr.destructive = false;
    steps.append(wr);
    Step reload;
    reload.program = "systemctl";
    reload.args = { "daemon-reload" };
    reload.needsRoot = true;
    reload.describe = "systemctl daemon-reload（让新单元生效）";
    reload.destructive = false;
    steps.append(reload);
    Step en;
    en.program = "systemctl";
    en.args = { "enable", "--now", QString::fromUtf8(Nas::kDocsUnitName) };
    en.needsRoot = true;
    en.describe = QString::fromUtf8("启用并启动 %1（开机自启，崩了自动拉起）")
                       .arg(QString::fromUtf8(Nas::kDocsUnitName));
    en.destructive = false;
    steps.append(en);
    Step rs;
    rs.program = "systemctl";
    rs.args = { "restart", QString::fromUtf8(Nas::kDocsUnitName) };
    rs.needsRoot = true;
    rs.describe = QString::fromUtf8("重启 %1（刚写进去的配置与拷过去的引擎要重启才生效；"
                                    "enable --now 对已在跑的服务不重启）")
                      .arg(QString::fromUtf8(Nas::kDocsUnitName));
    rs.destructive = false;
    steps.append(rs);
    steps.append(firewallPlanSteps(port, fw, true));
    Step chk;
    chk.program = "systemctl";
    chk.args = { "is-active", QString::fromUtf8(Nas::kDocsUnitName) };
    chk.needsRoot = true;
    chk.describe = QString::fromUtf8("确认 %1 真的起来了（没起来就报错，不显示\"安装成功\"）")
                       .arg(QString::fromUtf8(Nas::kDocsUnitName));
    chk.destructive = false;
    steps.append(chk);
    return bundlePrivRuns(steps, QString::fromUtf8("安装并启动网页文档服务"));
}
// 只停服务：单元与配置留着（重开网页不用重装，端口与目录都还在）。这条不 disable —— "停一下"与"以后开机别自己起"是两件事，页面分开给按钮。
QVector<NasController::Step> NasController::planDocsStop() const
{
    QVector<Step> steps;
    Step st;
    st.program = "systemctl";
    st.args = { "stop", QString::fromUtf8(Nas::kDocsUnitName) };
    st.needsRoot = true;
    st.describe = QString::fromUtf8("停止 %1（单元与配置留着，重开不用重装）")
                      .arg(QString::fromUtf8(Nas::kDocsUnitName));
    st.destructive = false;
    steps.append(st);
    return bundlePrivRuns(steps, QString::fromUtf8("停止网页文档服务"));
}
// 拆除：禁用并停止 + 删单元 + 删配置 + daemon-reload。
QVector<NasController::Step> NasController::planDocsUninstall(
    int port, const Nas::FirewallEnv &fw) const
{
    QVector<Step> steps;
    Step dis;
    dis.program = "systemctl";
    dis.args = { "disable", "--now", QString::fromUtf8(Nas::kDocsUnitName) };
    dis.needsRoot = true;
    dis.optional = true;
    dis.describe = QString::fromUtf8("停用并停止 %1").arg(QString::fromUtf8(Nas::kDocsUnitName));
    dis.destructive = false;
    steps.append(dis);
    Step rm1;
    rm1.program = "rm";
    rm1.args = { "-f", QString::fromUtf8(Nas::kDocsUnitPath) };
    rm1.needsRoot = true;
    rm1.describe = QString::fromUtf8("删掉单元文件 %1").arg(QString::fromUtf8(Nas::kDocsUnitPath));
    rm1.destructive = false;
    steps.append(rm1);
    Step rm2;
    rm2.program = "rm";
    rm2.args = { "-f", QString::fromUtf8(Nas::kDocsConfigPath) };
    rm2.needsRoot = true;
    rm2.describe = QString::fromUtf8("删掉配置 %1（这一格记的是共享根与端口，不留残留）")
                       .arg(QString::fromUtf8(Nas::kDocsConfigPath));
    rm2.destructive = false;
    steps.append(rm2);
    Step reload;
    reload.program = "systemctl";
    reload.args = { "daemon-reload" };
    reload.needsRoot = true;
    reload.describe = "systemctl daemon-reload";
    reload.destructive = false;
    steps.append(reload);
    steps.append(firewallPlanSteps(port, fw, false));
    return bundlePrivRuns(steps, QString::fromUtf8("拆除网页文档服务"));
}
NasController::MirrorStatus
NasController::parseMirrorStatus(const QByteArray &json)
{
    MirrorStatus st;
    const QJsonDocument doc = QJsonDocument::fromJson(json, nullptr);
    if (!doc.isObject()) return st;
    const QJsonObject o = doc.object();
    st.parsed = true;
    st.ok           = o.value("ok").toBool(false);
    st.srcFiles     = quint64(o.value("src_files").toDouble());
    st.dstFiles     = quint64(o.value("dst_files").toDouble());
    st.lagFiles     = quint64(o.value("lag_files").toDouble());
    st.lagBytes     = quint64(o.value("lag_bytes").toDouble());
    st.extraFiles   = quint64(o.value("extra_files").toDouble());
    st.extraBytes   = quint64(o.value("extra_bytes").toDouble());
    st.copiedFiles  = quint64(o.value("copied_files").toDouble());
    st.copiedBytes  = quint64(o.value("copied_bytes").toDouble());
    st.deleted      = quint64(o.value("deleted").toDouble());
    st.failed       = quint64(o.value("failed").toDouble());
    st.torn         = quint64(o.value("torn").toDouble());
    st.remainingFiles = quint64(o.value("remaining_files").toDouble());
    st.remainingBytes = quint64(o.value("remaining_bytes").toDouble());
    for (const QJsonValue &v : o.value("errors").toArray())
        st.messages << v.toString();
    return st;
}
QString NasController::MirrorStatus::summaryLine() const
{
    if (!parsed)
        return error.isEmpty() ? QString::fromUtf8("读不到同步状态") : error;
    QStringList parts;
    parts << (lagFiles == 0
                ? QString::fromUtf8("副本与主网一致（%1 个文件）").arg(srcFiles)
                : QString::fromUtf8("副本落后 %1 个文件 / %2")
                      .arg(lagFiles).arg(Nas::humanSize(qint64(lagBytes))));
    if (extraFiles > 0)
        // 说清"没删"是默认行为，否则这句看起来像漏了功能。
        parts << QString::fromUtf8("副本上多 %1 个文件（默认不删）").arg(extraFiles);
    if (failed > 0)
        parts << QString::fromUtf8("%1 个文件同步失败").arg(failed);
    if (torn > 0)
        parts << QString::fromUtf8("%1 个文件当时还在被写，下轮重拷").arg(torn);
    return parts.join("；");
}
NasController::MirrorStatus
NasController::queryMirrorStatus(const QString &primaryDir, const QString &secondaryDir,
                                 int timeoutMs) const
{
    MirrorStatus st;
    const QString bin = nasrsBinaryPath();
    if (bin.isEmpty()) {
        st.error = QString::fromUtf8("nasrs 引擎不在程序旁边，查不了同步状态");
        return st;
    }
    if (!Nas::validateMirrorDir(primaryDir).isEmpty()
        || !Nas::validateMirrorDir(secondaryDir).isEmpty()) {
        st.error = QString::fromUtf8("副本目录不合法");
        return st;
    }
    QProcess p;
    p.start(bin, { "mirror", "--primary", primaryDir,
                   "--secondary", secondaryDir, "--report", "--json" });
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(1000);
        st.error = QString::fromUtf8("扫描副本超过 %1 秒，已中止（文件太多或磁盘正忙）")
                       .arg(timeoutMs / 1000);
        return st;
    }
    st = parseMirrorStatus(p.readAllStandardOutput());
    if (!st.parsed) {
        const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        st.error = err.isEmpty()
            ? QString::fromUtf8("引擎退出码 %1，没有给出结果").arg(p.exitCode())
            : err.split('\n').first();
    }
    return st;
}
// 一键装 fuse3。条件已由调用方（Env::canInstallFuse）把过：apt 系 + apt 在 + fusermount3 缺。
QVector<NasController::Step> NasController::planInstallFuse() const
{
    QVector<Step> steps;
    Step s;
    s.program    = privProgram(privPrefix(), "apt-get");
    s.args       = privArgs(privPrefix(), "apt-get", { "install", "-y", "fuse3" });
    s.describe   = QString::fromUtf8("安装 fuse3（提供 fusermount3，挂载 FUSE 文件系统需要）");
    s.destructive = true;
    steps << s;
    return steps;
}
// 与 planInstallFuse 的分工：那条只处理「fuse 缺了」这一个点，走 pkexec； 这条管整页缺的依赖，走 sudo + 密码框。
NasController::InstallPlan NasController::planInstallDeps(const Env &env) const
{
    InstallPlan p;
    p.pmName  = Nas::pkgManagerName(env.pkg);
    p.blocked = Nas::packagesUnavailable(env.pkg, env.missingDeps);
    p.packages = Nas::packagesToInstall(env.pkg, env.missingDeps);
    const bool buildMerger = Nas::mergerfsSourceInstallable(env.pkg, env.missingDeps);
    if (buildMerger) {
        const QString lbl = Nas::dependencyLabels({ QStringLiteral("mergerfs") })
                                .value(0, QStringLiteral("mergerfs"));
        p.blocked.removeAll(lbl);
    }
    for (const QString &pkg : p.packages) {
        if (!Nas::isSafePackageName(pkg)) {
            p.packages.clear();
            p.commands.clear();
            p.script.clear();
            return p;
        }
    }
    if (p.packages.isEmpty() && !buildMerger) return p;
    for (const QString &bin : env.missingDeps) {
        const QStringList pkgs = Nas::packagesToInstall(env.pkg, { bin });
        const QString label = Nas::dependencyLabels({ bin }).value(0, bin);
        if (bin == QLatin1String("mergerfs") && buildMerger && pkgs.isEmpty())
            p.rows << QString("%1 → 从源码编译（自带 libfuse，不需要 fuse3 开发头）")
                          .arg(label);
        else
            p.rows << (pkgs.isEmpty()
                           ? QString("%1 → 无包可装").arg(label)
                           : QString("%1 → %2").arg(label, pkgs.join(" ")));
    }
    QStringList lines;
    lines << QStringLiteral("set -e");
    if (!p.packages.isEmpty()) {
        const QString joined = p.packages.join(QLatin1Char(' '));
        switch (env.pkg) {
        case Nas::Pkg::Apt:
            lines << QStringLiteral("export DEBIAN_FRONTEND=noninteractive");
            lines << QStringLiteral("apt-get update");
            p.commands << QStringLiteral("apt-get update");
            lines << QStringLiteral("apt-get install -y ") + joined;
            p.commands << QStringLiteral("apt-get install -y ") + joined;
            break;
        case Nas::Pkg::Dnf:
            lines << QStringLiteral("dnf install -y ") + joined;
            p.commands << QStringLiteral("dnf install -y ") + joined;
            break;
        case Nas::Pkg::Pacman:
            lines << QStringLiteral("pacman -S --noconfirm --needed ") + joined;
            p.commands << QStringLiteral("pacman -S --noconfirm --needed ") + joined;
            break;
        case Nas::Pkg::None:
            return p;
        }
    }
    if (buildMerger) {
        lines << QStringLiteral("set -o pipefail");
        lines << QStringLiteral("command -v curl >/dev/null || { echo '需要 curl（下载源码包）'; exit 1; }");
        lines << QStringLiteral("command -v make >/dev/null || { echo '需要 make'; exit 1; }");
        lines << QStringLiteral("command -v g++  >/dev/null || { echo '需要 g++（C++17）；dnf 系可以装 gcc-c++'; exit 1; }");
        lines << QStringLiteral("POOL=http://deb.debian.org/debian/pool/main/m/mergerfs/");
        lines << QStringLiteral("TMP=$(mktemp -d)");
        lines << QStringLiteral("trap 'rm -rf \"$TMP\"' EXIT");
        lines << QStringLiteral("curl -fsSL \"$POOL\" -o \"$TMP/index.html\"");
        lines << QStringLiteral("TARBALL=$(grep -o 'mergerfs_[0-9.]*\\.orig\\.tar\\.gz' \"$TMP/index.html\" | sort -V | tail -1)");
        lines << QStringLiteral("test -n \"$TARBALL\" || { echo '认不出源码包名（Debian pool 结构变了？）'; exit 1; }");
        lines << QStringLiteral("echo \"源码包：$TARBALL\"");
        lines << QStringLiteral("curl -fsSL \"$POOL$TARBALL\" -o \"$TMP/src.tar.gz\"");
        lines << QStringLiteral("tar xzf \"$TMP/src.tar.gz\" -C \"$TMP\"");
        lines << QStringLiteral("V=${TARBALL#mergerfs_}");
        lines << QStringLiteral("V=${V%.orig.tar.gz}");
        lines << QStringLiteral("cd \"$TMP/mergerfs-$V\"");
        lines << QStringLiteral("./buildtools/update-version >/dev/null 2>&1 || true");
        lines << QStringLiteral("make -j\"$(nproc)\" CXXFLAGS='-O2 -pipe -fstack-protector-strong -std=c++17 -MMD -MP'");
        lines << QStringLiteral("strip build/mergerfs");
        lines << QStringLiteral("install -m 0755 build/mergerfs /usr/local/bin/mergerfs");
        lines << QStringLiteral("/usr/local/bin/mergerfs --version");
        p.commands << QStringLiteral("从源码编译 mergerfs（curl Debian pool → make → strip → /usr/local/bin/mergerfs）");
    }
    p.script = lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    return p;
}
// 为什么是官方 tarball 而不是包管理器 —— 这条是实测出来的，不是偏好： · openEuler 26.09 的源里没有 jellyfin。
NasController::InstallPlan NasController::planJellyfinInstall(const Env &env,
                                                              const QString &mediaDir) const
{
    InstallPlan p;
    p.pmName = QString::fromUtf8("Jellyfin 官方 tarball（版本钉死，自带 .NET 运行时）");
    static const QString kVersion = QStringLiteral("12.4");
    static const QString kUrl = QStringLiteral(
        "https://repo.jellyfin.org/files/server/linux/stable/v12.4/amd64/jellyfin_12.4-amd64.tar.xz");
    static const QString kTmp = QStringLiteral("/var/tmp/server-toolbox-jellyfin");
    QStringList lines;
    lines << QStringLiteral("set -e");
    // 这条链自己的前提。缺了就在装之前停下，并说清"页顶那个按钮能装" —— 不要跑到 curl 那一步才报一个读者看不懂的退出码。
    lines << QStringLiteral("command -v curl >/dev/null || { echo '缺 curl：用页顶的「一键安装依赖」装上，再点这个按钮'; exit 1; }");
    lines << QStringLiteral("command -v xz   >/dev/null || { echo '缺 xz：同上（tarball 完整性校验要用）'; exit 1; }");
    const QStringList ffmpegPkgs = env.ffmpeg ? QStringList{}
                             : Nas::packagesToInstall(env.pkg, { QStringLiteral("ffmpeg") });
    if (env.ffmpeg)
        p.rows << QString::fromUtf8("ffmpeg 已装（转码 / 缩略图 / 媒体探测），这一轮不动它");
    else if (!ffmpegPkgs.isEmpty()) {
        p.rows << QString("%1 → %2").arg(QString::fromUtf8("ffmpeg（转码 / 缩略图 / 媒体探测）"),
                                          ffmpegPkgs.join(" "));
        p.commands << (Nas::pkgManagerName(env.pkg) + " install -y " + ffmpegPkgs.join(" "));
    } else {
        p.blocked << QString::fromUtf8("ffmpeg（认不出包管理器，页顶按钮也帮不上，要自己装）");
    }
    p.rows << QString::fromUtf8("Jellyfin 服务器 %1（官方 tarball，自带 .NET 运行时）→ /usr/lib64/jellyfin").arg(kVersion);
    p.rows << QString::fromUtf8("Jellyfin 网页客户端 → /usr/share/jellyfin-web（安装目录里留一个软链）");
    p.rows << QString::fromUtf8("系统用户 jellyfin + 四个数据目录（/var/lib /var/cache /var/log /etc/jellyfin）");
    p.rows << QString::fromUtf8("systemd 单元 jellyfin.service（enable = 开机自启）");
    if (env.selinuxEnforcing)
        p.rows << QString::fromUtf8("SELinux：三个可写目录打 init_var_lib_t、可执行目录打 bin_t，再 restorecon"
                                    "（本机实测：不做这步服务起不来，直接 ABRT）");
    // 1) 下载 + 完整性校验 + 解包。解出来的东西必须真在，后面才敢 mv —— tarball 结构变了就在这一步停，不会写出半套安装。
    lines << QStringLiteral("mkdir -p ") + kTmp;
    lines << QStringLiteral("cd ") + kTmp;
    lines << QStringLiteral("curl -fsSL -o jellyfin.tar.xz ") + kUrl;
    lines << QStringLiteral("xz -t jellyfin.tar.xz");
    lines << QStringLiteral("tar -xf jellyfin.tar.xz");
    lines << QStringLiteral("test -x jellyfin/jellyfin || { echo 'tarball 里没有可执行文件 jellyfin/jellyfin（结构变了？）'; exit 1; }");
    lines << QStringLiteral("test -d jellyfin/jellyfin-web || { echo 'tarball 里没有 jellyfin-web'; exit 1; }");
    // 2) 落位。旧目录**改名留着**，不是删掉：这一条是"装"，不是"覆盖"，出问题时 得有一处能回退的东西（本机重装前也是这么处理的）。
    lines << QStringLiteral("if [ -d /usr/lib64/jellyfin ]; then mv /usr/lib64/jellyfin \"/usr/lib64/jellyfin.bak.$(date +%Y%m%d)\"; fi");
    lines << QStringLiteral("mv jellyfin /usr/lib64/jellyfin");
    lines << QStringLiteral("if [ -d /usr/share/jellyfin-web ]; then mv /usr/share/jellyfin-web \"/usr/share/jellyfin-web.bak.$(date +%Y%m%d)\"; fi");
    lines << QStringLiteral("mv /usr/lib64/jellyfin/jellyfin-web /usr/share/jellyfin-web");
    lines << QStringLiteral("ln -sfn /usr/share/jellyfin-web /usr/lib64/jellyfin/jellyfin-web");
    lines << QStringLiteral("chown -R root:root /usr/lib64/jellyfin /usr/share/jellyfin-web");
    lines << QStringLiteral("chmod -R a+rX /usr/lib64/jellyfin /usr/share/jellyfin-web");
    lines << QStringLiteral("chmod 755 /usr/lib64/jellyfin/jellyfin");
    // 3) 用户与目录。-r 是系统用户（没有登录能力），可写目录 750：媒体数据是 用户的东西，不该让整机读得到。
    lines << QStringLiteral("id -u jellyfin >/dev/null 2>&1 || useradd -r -s /sbin/nologin -d /var/lib/jellyfin -c 'Jellyfin Media Server' jellyfin");
    lines << QStringLiteral("mkdir -p /var/lib/jellyfin /var/cache/jellyfin /var/log/jellyfin /etc/jellyfin");
    lines << QStringLiteral("chown -R jellyfin:jellyfin /var/lib/jellyfin /var/cache/jellyfin /var/log/jellyfin /etc/jellyfin");
    lines << QStringLiteral("chmod 750 /var/lib/jellyfin /etc/jellyfin");
    const QString media = QDir::cleanPath(mediaDir);
    if (safeMediaPath(media)) {
        p.rows << QString::fromUtf8("媒体库目录 %1：建出来，属组 jellyfin（750）。"
                                    "已存在的目录只建不删，不动它里面任何东西。").arg(media);
        p.commands << QString::fromUtf8("建 %1（属组 jellyfin）").arg(media);
        lines << QStringLiteral("mkdir -p ") + media;
        lines << QStringLiteral("chown jellyfin:jellyfin ") + media + QStringLiteral(" && chmod 750 ") + media;
    } else {
        p.blocked << QString::fromUtf8("媒体库路径「%1」不在白名单（只收程序算出来的挂载点下的路径），"
                                       "这一条没有生成").arg(mediaDir);
    }
    if (env.selinuxEnforcing) {
        lines << QStringLiteral("if command -v semanage >/dev/null; then");
        lines << QStringLiteral("  for d in /etc/jellyfin /var/cache/jellyfin /var/log/jellyfin; do semanage fcontext -a -t init_var_lib_t \"$d(/.*)?\" || true; done");
        lines << QStringLiteral("  semanage fcontext -a -t bin_t '/usr/lib64/jellyfin(/.*)?' || true");
        lines << QStringLiteral("else echo '注意：没有 semanage（policycoreutils），SELinux 标签没改，服务可能起不来'; fi");
        lines << QStringLiteral("restorecon -R /usr/lib64/jellyfin /usr/share/jellyfin-web /etc/jellyfin /var/cache/jellyfin /var/log/jellyfin || true");
        if (safeMediaPath(media))
            lines << QStringLiteral("restorecon -R ") + media + QStringLiteral(" || true");
    }
    // 5) 单元。
    lines << QStringLiteral("cat > /etc/systemd/system/jellyfin.service <<'SERVER-TOOLBOX-EOF'");
    lines << QStringLiteral("[Unit]");
    lines << QStringLiteral("Description=Jellyfin Media Server");
    lines << QStringLiteral("After=network.target");
    lines << QStringLiteral("Documentation=https://jellyfin.org/docs/");
    lines << QStringLiteral("[Service]");
    lines << QStringLiteral("Type=simple");
    lines << QStringLiteral("User=jellyfin");
    lines << QStringLiteral("Group=jellyfin");
    lines << QStringLiteral("ExecStart=/usr/lib64/jellyfin/jellyfin --cachedir /var/cache/jellyfin --configdir /etc/jellyfin --datadir /var/lib/jellyfin --logdir /var/log/jellyfin --webdir /usr/share/jellyfin-web");
    lines << QStringLiteral("Environment=DOTNET_EnableDiagnostics=0");
    lines << QStringLiteral("Restart=on-failure");
    lines << QStringLiteral("RestartSec=5");
    lines << QStringLiteral("LimitNOFILE=65536");
    lines << QStringLiteral("[Install]");
    lines << QStringLiteral("WantedBy=multi-user.target");
    lines << QStringLiteral("SERVER-TOOLBOX-EOF");
    p.commands << QString::fromUtf8("写 /etc/systemd/system/jellyfin.service（正文由程序生成，含 DOTNET_EnableDiagnostics=0）");
    if (!ffmpegPkgs.isEmpty())
        lines << (Nas::pkgManagerName(env.pkg) + QStringLiteral(" install -y ") + ffmpegPkgs.join(" "));
    lines << QStringLiteral("systemctl daemon-reload");
    lines << QStringLiteral("systemctl enable jellyfin.service");
    lines << QStringLiteral("systemctl start jellyfin.service");
    lines << QStringLiteral("sleep 8");
    lines << QStringLiteral("systemctl is-active --quiet jellyfin.service || { echo '服务起不来。看 journalctl -u jellyfin；SELinux Enforcing 时先看标签'; exit 1; }");
    lines << QStringLiteral("curl -fsS -o /dev/null http://127.0.0.1:8096/ || { echo '8096 连不上（端口被占？防火墙挡了？）'; exit 1; }");
    lines << QStringLiteral("echo \"12.4 $(date +%F)\" > /etc/server-toolbox-jellyfin.ver");
    p.commands << QString::fromUtf8("daemon-reload → enable → start → is-active → curl 127.0.0.1:8096 验");
    p.script = lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    return p;
}
// 起停。verb 白名单：这条会进 root 脚本，verb 是脚本里唯一可变的那一位。
QVector<NasController::Step>
NasController::planJellyfinService(const QString &verb, const Env &env) const
{
    QVector<Step> steps;
    if (verb != QLatin1String("start") && verb != QLatin1String("stop")) return steps;
    if (env.jellyfinUnit.isEmpty()) return steps;
    Step s;
    s.program    = QStringLiteral("systemctl");
    s.args       = { verb, env.jellyfinUnit + QStringLiteral(".service") };
    s.needsRoot  = true;
    s.destructive = false;
    s.describe   = verb == QLatin1String("start")
                 ? QString::fromUtf8("启动 Jellyfin（systemctl start jellyfin.service）")
                 : QString::fromUtf8("停止 Jellyfin（systemctl stop jellyfin.service）");
    steps << s;
    return bundlePrivSteps(steps, verb == QLatin1String("start")
                             ? QString::fromUtf8("启动 Jellyfin")
                             : QString::fromUtf8("停止 Jellyfin"));
}
// jellyfin 用户能不能读到某个媒体目录。为什么非要"以 jellyfin 的身份问内核"：本机上卷 3 的媒体文件是 660 cody cody。
QVector<NasController::Step>
NasController::planJellyfinReadCheck(const QString &path, const Env &env) const
{
    QVector<Step> steps;
    if (!safeMediaPath(path)) return steps;
    if (env.jellyfinBinary.isEmpty()) return steps;
    const QString script = QStringLiteral("set -e\n")
        + QStringLiteral("if [ ! -d ") + path + QStringLiteral(" ]; then echo MISSING; exit 0; fi\n")
        + QStringLiteral("ls -ld ") + path + QStringLiteral("\n")
        + QStringLiteral("su -s /bin/sh jellyfin -c \"test -r ") + path
        + QStringLiteral(" && echo CANREAD || echo CANNOTREAD\"\n");
    Step s;
    s.program    = privProgram(privPrefix(), "bash");
    s.args       = privArgs(privPrefix(), "bash",
                            { QStringLiteral("-c"), script });
    s.needsRoot  = true;
    s.destructive = false;
    s.describe   = QString::fromUtf8("以 jellyfin 自己的身份检查它能不能读 %1（只读，不改任何东西）").arg(path);
    steps << s;
    return bundlePrivSteps(steps,
                           QString::fromUtf8("检查 jellyfin 能不能读 %1").arg(path));
}
QString NasController::jellyfinLocalUrl()
{
    return QString("http://127.0.0.1:%1").arg(int(jellyfinPort()));
}
