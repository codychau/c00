#include "nascontroller.h"
#include "nasmodel.h"
#include "logger.h"
#include "portscan.h"   // Jellyfin 的 8096 在不在监听：用同一份 /proc 解析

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
#include <algorithm>     // std::sort：探测结果排序，界面颜色才稳定
#include <unistd.h>      // getuid/getgid：建副本目录时要按当前用户的属主建

// 定义在 privPrefix 旁边；probe() 在文件更前面用到它，先声明。
static bool selinuxEnforcingNow();

// ─────────────────────────────────────────────────────────────
//  已在本机实证的 LIO 事实（解析 /lib/modules/.../*.ko 的 modinfo 与
//  Ubuntu 包内容得到，不是文档记忆）：
//
//   target_core_iblock = IBLOCK = /backstores/block   （导出块设备）
//   target_core_file   = FILEIO  = /backstores/fileio （导出普通文件）
//   target_core_user   = USER，depends = target_core_mod,uio
//
//   saveconfig 默认路径：/etc/rtslib-fb-target/saveconfig.json
//     （**不是**老文档里的 /etc/target/saveconfig.json —— 当前
//      Ubuntu 的 rtslib_fb/root.py:37 已改）
//   开机恢复单元 target.service 由 **python3-rtslib-fb** 提供，
//     不是 targetcli-fb（后者只给 targetclid.service/socket）
//   本机 loop 是 built-in（无 loop.ko），losetup 可直接用
//
//  仍未实证的（本机非 root，加载不了模块）：targetcli 各子命令的确切
//  拼写与顺序。所以下面 planIscsiExport 只生成模块加载，导出步骤留 TODO。
//
//  命令生成本质上是"给 root 准备的脚本"。所以：
//   - 参数一律走 QStringList → argv，绝不拼 shell 字符串
//   - 一切来自用户的字符串（卷名、IQN）先过白名单，不合规就拒生成
//   - 破坏性步骤显式标 destructive，页面据此要二次确认
// ─────────────────────────────────────────────────────────────

// 卷名白名单：mdadm 的名字会进 /dev/md-<name> 与命令行，
// 留空格里路径分隔符就可能造出意外的设备路径。
static bool safeVolumeName(const QString &name)
{
    static const QRegularExpression re("^[A-Za-z0-9][A-Za-z0-9._-]{0,31}$");
    return re.match(name).hasMatch();
}

// 设备路径必须是 /dev/ 下的规范路径，且不含 ".."
static bool safeDevicePath(const QString &p)
{
    if (!p.startsWith("/dev/")) return false;
    if (p.contains("..")) return false;
    if (p.contains(' ') || p.contains('\n')) return false;
    return true;
}

// 在 PATH 之外再找一遍 sbin。
//
// 这不只是修 "明明装了 mdadm 却说没装" 的显示问题。桌面会话（systemd --user、
// 从图标启动、AppImage）的 PATH 通常**不含 /usr/sbin**，于是
// QStandardPaths::findExecutable("mdadm") 会返回空 —— 而 mdadm/losetup/modprobe
// 恰恰都在 /usr/sbin。两个后果：
//   1) 环境自检误报缺工具，功能看起来不可用
//   2) 更要命：QProcess 按同一个 PATH 去启动，"创建阵列" 会 FailedToStart
// 所以这里找到绝对路径，执行时也用绝对路径（见 resolvedProgram）。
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

// ── Jellyfin 落点与运行状态（全部只读：不起子进程、不提权、不碰 systemd）──
//
// 官方 tarball 解出来在 /usr/lib64/jellyfin/jellyfin，那**不在 PATH 里**（本机
// 2026-12-05 实测）。所以只按 PATH 找会把一个正在跑的服务器报成"没装"，界面
// 就会喊"未安装"而它其实正在 8096 上服务。这里按已知落点逐个看，最后退回 PATH。
static quint16 jellyfinPort() { return 8096; }

static QString jellyfinBinaryPath()
{
    static const QStringList cands = {
        QStringLiteral("/usr/lib64/jellyfin/jellyfin"),  // 官方 tarball（本机实测落点）
        QStringLiteral("/usr/lib/jellyfin/jellyfin"),    // RPMFusion 系
        QStringLiteral("/usr/bin/jellyfin"),             // apt 系（加官方源后）
    };
    for (const QString &c : cands)
        if (QFileInfo(c).isExecutable()) return c;
    return findTool(QStringLiteral("jellyfin"));
}

// web 客户端在不在：缺了服务起得来、界面是空的。两处都看（tarball 把 web 搬去
// /usr/share 并留一个软链，apt/RPM 系随包放在安装目录下）。判据用 index.html，
// 目录空壳不算"在"。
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

// 单元名。包会带自己的单元，本工具装的写在 /etc/systemd/system（见
// planJellyfinInstall）。两处都认；空 = 没有单元文件，起不了服务。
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

// 进程在不在：翻 /proc/<pid>/comm。与 mergerfs 那条同一手法（见 existingArrays
// 的注释）—— 不起子进程，也不问 systemd：非 root 问 systemd 状态会撞 polkit，
// 本文件里实测过 "Interactive authentication required"。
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

// 8096 真在监听吗：读内核账本。用 portscan 那份解析，不依赖 ss / netstat / lsof
// （那三个在部分镜像里全没有，见 portscan.h 顶部的说明）。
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
// 读不到就如实说"版本未记录"：不跑 `jellyfin --version` 去占住界面 —— probe()
// 必须纯读（见 queryMirrorStatus 那条评论：本类里唯一的阻塞调用是刻意点名的）。
static QString jellyfinVersionMark()
{
    QFile f(QStringLiteral("/etc/server-toolbox-jellyfin.ver"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll()).trimmed();
}

// jellyfin 系统用户的名字。安装脚本与只读检查共用，写一份。
static const QString kJellyfinUser = QStringLiteral("jellyfin");

QString NasController::mediaDirFor(const QString &basePath)
{
    QString p = QDir::cleanPath(basePath);
    if (p.isEmpty() || p == QStringLiteral("/")) return QStringLiteral("/media");
    if (p.endsWith(QLatin1Char('/'))) p.chop(1);
    // 挂载点往下走一层（见头文件）。已经往下走过的路径不再叠加。
    if (p.endsWith(QStringLiteral("/media"))) return p;
    return p + QStringLiteral("/media");
}

// 媒体目录白名单。这条命令会进 root 脚本，所以只收"程序算出来的挂载点"这一类
// 绝对路径：字母/数字/空格与 . / _ -，不许引号、$、反引号、反斜杠、;、括号、
// 重定向、换行。含 ".." 也拒。非 ASCII 的挂载点（中文目录名）会被拒 ——
// 页面必须把"这一条检查没生成"说出来，不能点了没反应。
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
    // sudo / tee 这类通常在 /usr/bin，交给 PATH；其余按 sbin 兜底找
    static const QStringList pathOnly = { "sudo", "tee", "bash", "sh" };
    if (pathOnly.contains(name)) return name;
    const QString p = findTool(name);
    return p.isEmpty() ? name : p;
}




// 引擎认不认 docs：跑一次 `nasrs docs check --config <一个不存在的配置>`。
// 判据是输出里有没有那句旧版 usage（退出码不参与：新引擎在"读不到配置"上也退非零）。
static bool candidateSupportsDocs(const QString &bin)
{
    QProcess p;
    // 输出必须**在运行中**收：waitForFinished 之后再读 stdout，Qt 已经把设备关掉，
    // 读回来是空串。空串交进 engineSupportsDocs 会恒真 —— 旧引擎被当成"认 docs"，
    // 于是这一条检查形同不存在（单元指向一个起不来的二进制，界面显示安装成功）。
    // 我第一版就是这么写的，探针（真跑两个引擎）把它抓出来了。
    QString out;
    QObject::connect(&p, &QProcess::readyReadStandardOutput,
                     [&]() { out += QString::fromUtf8(p.readAllStandardOutput()); });
    QObject::connect(&p, &QProcess::readyReadStandardError,
                     [&]() { out += QString::fromUtf8(p.readAllStandardError()); });
    p.start(bin, { "docs", "check", "--config", "/tmp/opus-nonexistent-for-probe.conf" });
    if (!p.waitForFinished(4000)) return false;   // 卡住/起不来：不算支持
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

    // 最后交给 PATH
    const QString onPath = QStandardPaths::findExecutable("nasrs");
    return onPath;
}

QStringList NasController::nasrsCandidates()
{
    // 三种布局依次找：AppImage 的 usr/bin → 可执行文件同目录 → PATH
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
    // 与 nasrs 同一套找法，但**不共用函数**：mergerfs 由包管理器装进系统目录，
    // 而 AppImage 的包内路径（exeDir/usr/bin）里放的是 nasrs。共用一份发现逻辑
    // 迟早要在"mergerfs 该不该随包走"这件事上打架，而两家的答案本来就不同。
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

// systemd 的单元目录，多列几家不是图省事：多数发行版这几家是同一份（symlink），
// 而 64 位的 Fedora/openEuler 把单元装在 /usr/lib64/systemd/system。本机
// （openEuler 26.09）实测 smb.service 在 /usr/lib/systemd/system 与
// /lib/systemd/system 两处都有，smbd.service 一处都没有。少列一家就是
// "Samba 装了、程序说没装"。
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

// SMB 的三份路径。索引文件放在主配置同一个目录里、但**不在片段目录内**：
// 片段名由共享名推导（smbConfPath 只把非法字符换成下划线），共享名 "index"
// 就会生成和索引同名的片段，两边互相覆盖。放在 smb.d 外面这层冲突不存在。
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

// 片段目录里现有的 .conf（不含索引）。目录不存在时是空表。
// 以普通用户读：目录是 install -m 0755 建的，世界可读，不需要提权。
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

    // FUSE：raidfs 挂目录靠它，与 iSCSI 的依赖完全是两套。
    //   · /dev/fuse 是字符设备，不在就一律挂不了；
    //   · fusermount3 是 setuid 的挂载助手，非 root 挂 FUSE 必须经它。
    //     只查 mount.fuse 不够：那是 mount(8) 的 helper，手动 mount -t fuse
    //     才用得到；程序里直接调 fuse 库时真正需要的是 fusermount。
    // 发行版判定：读 /etc/os-release 交给纯函数解析（可单测）。读不到就当
    // 认不出家族，宁可少给一个按钮，也不给一个会失败的安装按钮。
    // 同一份文本喂两个判定：aptFamily 是旧的「只认 apt」口径（fuse 那一格
    // 还在用它把门），pkg 是新的「dnf / apt-get / pacman 三选一」口径。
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
    // 缺哪些依赖：按可执行名逐个找（findTool 已经覆盖 /usr/sbin 那批）。
    // 只收表里登记过的项，所以"缺 nasrs 引擎"不会混进来 —— 那个没有包可装，
    // 混进来只会让一键安装多一次注定失败的 root 调用。
    for (const Nas::DepSpec &s : Nas::nasDepSpecs())
        if (findTool(s.binary).isEmpty())
            e.missingDeps << s.binary;
    e.missingDepLabels = Nas::dependencyLabels(e.missingDeps);

    e.fuseDevice = QFileInfo::exists("/dev/fuse");
    e.fuseMount  = !findTool("fusermount3").isEmpty() || !findTool("fusermount").isEmpty();

// SMB：smbd 多在 /usr/sbin，findTool 已覆盖该路径
e.smbd     = !findTool("smbd").isEmpty();
e.testparm = !findTool("testparm").isEmpty();
// 单元名随发行版变（本机 openEuler 是 smb.service，Debian/Ubuntu/Arch 是
// smbd.service）。写死一个名字的后果实测过：Samba 装好了，界面报"服务单元缺"，
// 导出被挡，reload 还会对着不存在的单元跑。
e.smbUnit    = smbUnit();
e.smbService = !e.smbUnit.isEmpty();
    // 主配置是 world-readable（本机实测 644 root），读不到就当没有：读不到
    // 就导不出 —— 程序不会去猜主配置长什么样，也不会往一个不存在的文件上
    // 追加 include 行（那样"导出成功"是假的）。
    const QString smbConfText = readSmbMainConf();
    e.smbConfPresent = QFileInfo(smbMainConf()).isReadable();
    // 只认"include 指向本程序的索引文件"这一种写法。界面原先认
    // include = /etc/samba/smb.d/*.conf，实测那样 Samba 读不出片段 —— 认了
    // 就是让用户看见"环境就绪"然后共享根本不存在。见 Nas::smbIncludePresent。
    e.smbIncludeOk = Nas::smbIncludePresent(smbConfText, smbIndexPath());

    // Jellyfin（影视那格）。三样分开探，因为三样缺的**表现**完全不同：缺二进制
    // 是连不上，缺 web 是连得上但界面空白，缺 ffmpeg 是库能建、扫库即报错。
    // 合成一个"就绪/未就绪"就会把三种病说成同一句，用户照着那句去查会走错路。
    e.jellyfinBinary = jellyfinBinaryPath();
    e.jellyfinWeb    = jellyfinWebPresent();
    e.jellyfinUnit   = jellyfinUnitName();
    e.jellyfinActive = jellyfinProcessRunning();
    e.jellyfinPort   = jellyfinPortListening();
    e.ffmpeg         = !findTool(QStringLiteral("ffmpeg")).isEmpty();
    e.jellyfinVer    = jellyfinVersionMark();

    // configfs 是否挂载：LIO 的一切都建立在它上面
    QFile mounts("/proc/mounts");
    if (mounts.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QString t = QString::fromUtf8(mounts.readAll());
        e.configfsMounted = t.contains(" configfs ");
    }

    // 内核模块存在性（不加载，只看文件在不在）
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
    // losetup 不再进 missing：它是自研 RAID0 那条的依赖（backing 文件 → loop →
    // LIO），那条路线已经换成 mergerfs，全程不碰 loop。留着这句会让用 mergerfs
    // 的人看到一句他根本用不上的"环境未就绪"。
    // 注意：fuseDevice/fuseMount 也**不进** missing，理由与 Samba 相同 ——
    // mergerfs 是可选出口，没 FUSE 的人做 iSCSI / 内核 RAID 不该看到"环境未
    // 就绪"。mergerfs 那一格自己判断 readyForMerger。
    // mergerfs **二进制**进 missing：它靠包管理器装（apt 有，dnf/pacman 没有），
    // 这条已经在 nasDepSpecs 表里，上面那个循环会顺带收掉，不在这里重复。
    //
    // 注意：smbd/testparm/smb.service 缺失**不进** missing。SMB 是可选功能，
    // 没装 Samba 的人用 RAID 不该看到环境未就绪。SMB 页自己判断 readyForSmb。

    return e;
}

QVector<Nas::ExistingArray>
NasController::existingArrays(const QStringList &localMountPoints) const
{
    QVector<Nas::ExistingArray> out;

    // ① mdadm：内核对 /dev/mdN 与它的成员有完整记账，这是最可靠的一手来源。
    {
        QFile f("/proc/mdstat");
        if (f.open(QIODevice::ReadOnly | QIODevice::Text))
            out += Nas::parseMdstat(QString::fromUtf8(f.readAll()));
    }

    // ② mergerfs：三段，全用 mergerfs 自己的特征，不猜挂载点。
    //
    // 旧代码只有"翻 /proc/<pid>/cmdline"这一段，真机上必然空：mergerfs 经 sudo
    // 挂载（见 planMergerfsMount 的 privPrefix），换过 uid 的进程被内核标成
    // non-dumpable，/proc/<pid> 变 `root 500`、cmdline 变 `root 400`，普通用户
    // open() 就失败，整段静默返回空。自研镜像的彩线照常有（判据在文件系统里，
    // 与进程权限无关），mergerfs 的彩线、图例、整套选中、挂载点回填全没有。
    //
    // 也不做"把挂载表里的相对形状还原成挂载点"：mergerfs 的 fsname 是"各 source
    // 拼起来去掉最长公共前缀"，挂载表里的字段是 `vol1:vol2` / `mnt/vol2` 这种
    // 相对形状，还原只能靠"哪块挂载点的尾巴跟它对上"。挂载点形状每台机器都不同
    // （/vol1、/data/disk1、/mnt/sdb1 都合法），同名/嵌套时猜出来的彩线画在错的
    // 盘位上，画错比不画更糟。挂载表只用来认"哪个挂载点是 mergerfs"（类型字段
    // 是它的签名），成员一律问 mergerfs 本人。
    //
    //  ⑪ 挂载活着：读挂载点里的 `.mergerfs` 伪文件的 xattr（mergerfs(1) 的
    //     Runtime Interface）。这一手读的是文件系统里的伪文件，不是 root 进程，
    //     普通用户读得到，给出的又是完整路径。
    //  ⑪ argv 那一段照跑：读得到时它是原样路径，用来补 xattr 读不出来的空。
    //  ⑪ fuse 没起来（进程没了、挂载表里也没这行）：只剩 /etc/fstab 里的声明。
    //     这类卷照实报"未挂载"——彩线画得出来（source 就是分区挂载点），说明必须
    //     说清没挂着，不能让界面看起来像"挂好了"。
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
            a.mounted = true;   // 挂载表里有这一行，且挂载点里的伪文件读到了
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
            if (!f.open(QIODevice::ReadOnly)) continue;   // root 起的进程读不到
            const QByteArray raw = f.readAll();
            if (raw.isEmpty()) continue;
            QStringList argv;
            for (const QByteArray &a : raw.split('\0'))
                if (!a.isEmpty()) argv << QString::fromUtf8(a);
            QStringList sources;
            QString mountPoint;
            if (!Nas::mergerfsCmdlineSources(argv, &sources, &mountPoint)) continue;
            if (mountPoint.isEmpty()) continue;
            const QString mp = QDir::cleanPath(mountPoint);   // 挂载时写 "/mnt/vault/" 也要认
            for (QString &s : sources) s = QDir::cleanPath(s);

            int hit = -1;
            for (int i = 0; i < out.size(); ++i)
                if (out[i].engine == Nas::Engine::MergerFs && out[i].name == mp) {
                    hit = i;
                    break;
                }
            if (hit >= 0) {
                // xattr 那一段读不到（老 mergerfs 没这个键、挂载点权限挡）时补上。
                if (out[hit].members.isEmpty()) out[hit].members = sources;
                continue;
            }
            if (seen.contains(mp)) continue;
            seen << mp;
            Nas::ExistingArray a;
            a.engine = Nas::Engine::MergerFs;
            a.name = mp;
            a.members = sources;
            a.mounted = true;   // 进程 argv 读得到 = 进程活着，挂载也在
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
                // 挂载着、成员两样都读不出来：fstab 的 fs 字段是完整路径，补上。
                // 挂载态优先，note 里不写"未挂载"。
                if (out[hit].members.isEmpty()) out[hit].members = a.members;
                continue;
            }
            out << a;
        }
    }

    // ④ 本程序挂载过的卷：各 source 目录里的 sidecar（Nas::mergerMetaFileName）。
    //
    // 这一段是给"fuse 没起来"兜底的：程序挂载走 sudo，不写 fstab，所以重启后
    // 挂载表里没有那一行、挂载点里的 .mergerfs 伪文件读不到、fstab 里也没声明 ——
    // 上面三段全部无从读，而用户的盘位上明明是那两块盘。sidecar 是挂载成功那一刻
    // 写进各分区的，卸载与重启都还在，读的是文件系统里的普通文件，与进程权限无关。
    // 挂载态优先（同一个挂载点已经在 ② 认出来，这里不重复报）。
    {
        const QString fn = Nas::mergerMetaFileName();
        QSet<QString> known;
        for (const Nas::ExistingArray &a : out)
            if (a.engine == Nas::Engine::MergerFs) known << a.name;

        for (const QString &root : localMountPoints) {
            if (root.isEmpty()) continue;
            QFile mf(QDir(root).filePath(fn));
            if (!mf.open(QIODevice::ReadOnly)) continue;   // 没写过、或读不到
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
            a.mounted = false;  // sidecar：建过、此刻没挂着
            a.note = QString::fromUtf8("mergerfs · %1（未挂载）").arg(mp);
            const QString lab = Nas::mergerPolicyLabelForOption(pol);
            if (!lab.isEmpty()) a.note += QString::fromUtf8("，策略 %1").arg(lab);
            out << a;
        }
    }

    // ③ 自研镜像：证据是 <挂载点>/<卷名>.nas-mirror 这个目录本身。nasrs --once
    // 成功后会在主网目录旁写 <卷名>.nas-mirror.meta.json，把主/副顺序、删不删多余、
    // 定不定时都记下来。先读元数据（认得出主/副，界面才能自动选分区、回读设置）；
    // 读不到的卷退回"按目录名归组"（只认得出哪些挂载点上有镜像）。
    {
        QMap<QString, Nas::ExistingArray> byVol;      // 卷名 → 已认出的镜像
        // 主副本可能整个就是合并卷的挂载点（/mnt/vault-6585），它的 sidecar
        // 在那个目录里；而它不是分区挂载点，不在 localMountPoints 里。
        // 合并卷已经在上面的 ② 段认出来了，把它们的挂载点一并纳入扫描。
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
                if (a.engine != Nas::Engine::MirrorRs) {   // 只有目录、没有元数据
                    a.engine = Nas::Engine::MirrorRs;
                    a.name = vol;
                    a.note = QString::fromUtf8("自研镜像「%1」").arg(vol);
                }
                if (!a.members.contains(root)) a.members << root;
            }
        }
        for (auto &a : byVol) out << a;
    }

    // 顺序固定下来，界面上的颜色才不会每次刷新都换一遍：
    // 先 mdadm、再 mergerfs、最后镜像，同类按名字排。
    std::sort(out.begin(), out.end(),
              [](const Nas::ExistingArray &a, const Nas::ExistingArray &b) {
                  if (a.engine != b.engine) return int(a.engine) < int(b.engine);
                  return a.name < b.name;
              });
    return out;
}

// ── mdadm 路线 ───────────────────────────────────────────────
// 注意 --assume-clean：不写全同步能省时间，但**前提是磁盘上确实是空的**。
// 若某分区原先有旧 md superblock 而没擦干净，用它建出来的阵列内容可能是错的。
// 这里选择不用它（宁可慢），避免"看起来建成了其实数据不对"。
// 提权前缀：已经是 root 就不套提权命令（那一层只会多一个密码框）。
//
// **用 sudo，不用 pkexec**（这一条是改过的）。pkexec 找授权 agent 有两条路：
//   ① 会话里的 polkit D-Bus agent —— 弹 GUI 框，不需要终端；
//   ② 它自己起一个文本 agent —— 那条要打开调用者的控制终端 /dev/tty。
// 本程序实际的起法（ssh 里的会话、VNC 桌面、容器、start.sh 拉起来的进程）没有
// 会话总线、没有 polkit agent，两条都不成立。pkexec 的原话（本机复现）是：
//   Error creating textual authentication agent: Error opening current controlling
//   terminal for the process (`/dev/tty'): No such device or address
// —— 既弹不了框，也直接失败，界面只能报"提权授权连不上"。sudo -S 从 stdin 读密码：
// 不需要终端、不需要 agent，密码框由程序自己画（见 NasPage::runPriv）。免密的机器
// （sudo -n 直接过）就不问密码。
// 代价要说清：这一条要求**这个账号在 sudoers 里**，而且密码是它自己的密码 ——
// 不在 sudoers 的人，这一条必挂，界面会说"sudo 说这个账号没有权限"。
// 部署的 start.sh 以 root 跑本程序：前缀为空，那条脚本直接跑，不碰任何授权。
static QStringList privPrefix()
{
    // -S 从 stdin 读密码；-p "" 让 sudo 别打印提示语 —— 那句"请输入密码"会混进
    // 这一步的输出，日志里读到的第一行就不是命令的输出（这一页的「一键安装」
    // 也是这么写的，见 naspage.cpp 里那条注释）。
    return (geteuid() == 0) ? QStringList{}
        : QStringList{ QStringLiteral("-S"), QStringLiteral("-p"), QString() };
}

// 提权步的 program 与 args，一次成型（九处提权步共用，见 privArgs 的注释）。
// 约定：program 永远是"要 spawn 的那个程序"，args 是 argv[1..]。
//   root     ：program = 目标，args = 目标自己的参数
//   非 root  ：program = sudo，args = sudo 自己的参数 + 目标 + 目标的参数
// 写成两条函数，是为了不让九处各自把前缀塞进 args —— 早先 pkexec 那几处就是这么写的：
// args 里带着 "pkexec"，而 QProcess 把 program 也算 argv[0]，跑出来是
// `pkexec pkexec install -d`，把 install 自己的子命令位置占了，创建挂载目录直接失败
// （planMergerfsCreate 里那条修复说的就是它）。
static QString privProgram(const QStringList &priv, const QString &target)
{
    return priv.isEmpty() ? target : QStringLiteral("sudo");
}

static QStringList privArgs(const QStringList &priv, const QString &target,
                            const QStringList &targetArgs)
{
    QStringList a = priv;
    if (!priv.isEmpty()) a << target;   // sudo 的目标程序要再当一次参数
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
        if (!safeDevicePath(m.device)) return steps;   // 有脏输入：整批拒绝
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

    // 故意**不**在这里写 /etc/mdadm/mdadm.conf。
    // 早先的版本放了 `mdadm --detail --scan --verbose` 并声称"追加到
    // mdadm.conf"，那是错的：--detail --scan 只把配置**打印到 stdout**，
    // 不落盘；要落盘得重定向追加，而 QProcess 没有 shell 就没法重定向。
    // 宁可少做一步，也不留一条"声称会做、实际什么都不做"的命令 ——
    // 那种命令最坏：用户以为已持久化，重启后阵列没自动组装。
    //
    // RAID0 重启后不自动组装反而是安全的：阵列不会带着半套成员悄悄上线。
    return steps;
}

// SELinux 现在是不是 Enforcing：/sys/fs/selinux/enforce 里 "1" 是，"0" 是
// Permissive，文件不存在 = 没开。只认 Enforcing —— Permissive 下拦截只记
// 日志、不挡路，没必要去改系统策略。
static bool selinuxEnforcingNow()
{
    QFile f("/sys/fs/selinux/enforce");
    if (!f.open(QIODevice::ReadOnly)) return false;
    return f.readAll().trimmed() == "1";
}

// 这个路径是不是一个已经在用的 mergerfs 挂载点。
// 镜像允许"整个合并目录"当主副本（用户要的是 A+B 的合并内容同步到 C），
// 而那种路径不会是 <卷名>.nas-mirror 形状。只认 /proc/mounts 里真挂着的那一行，
// 不凭"目录看起来像" —— 这条判据放在这里还负责挡"把随便一个目录当主副本"。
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
        mp.replace("\\040", " ");   // /proc/mounts 把空格转义成 \040
        if (QDir::cleanPath(mp) == clean) return true;
    }
    return false;
}

// 挂载那一条命令（建目录 + 挂载 + 写元数据，一次授权）。③ 挂载与「重新挂载」共用，
// 定义在下面（紧挨着 planMergerfsMount）；这里先声明，两条入口都能看见同一份拼装。
static QVector<NasController::Step>
mergerfsMountSteps(const QStringList &sources, const QString &mountPoint,
                   const QString &policyOption);

// ── mergerfs 路线（RAID0 那格现在用它）────────────────────────
//
// 自研 RAID0 已经整条撤掉（nasrs 里的 serve/raid.rs/nbd.rs 一起删），原因写在
// README 里：导出层从来没有实现，`serve` 算完布局就退出码 3。mergerfs 是第三方
// 现成的东西，全程普通用户权限，不建大文件、不碰分区、不抹数据。
//
// 它**不是 RAID0**，这里不写一条"RAID0 挂载"的命令来骗人：一个文件整个落在一个
// 分区上，没有条带，也没有冗余。所以文案写 mergerfs，容量账是各分区空闲之和。


QVector<NasController::Step>
NasController::planMergerfsCreate(const Nas::Plan &plan, const QString &mountPoint) const
{
    QVector<Step> steps;
    if (plan.engine != Nas::Engine::MergerFs) return steps;
    if (!safeVolumeName(plan.volumeName)) return steps;
    if (plan.members.size() < Nas::kMergerMinMembers) return steps;
    // 挂载点会进 argv，也会进 systemd 单元名 —— 这里放宽一个字符就是开注入口
    if (!Nas::validateMountPoint(mountPoint).isEmpty()) return steps;

    QStringList srcs;
    for (const Nas::Member &m : plan.members) {
        if (!Nas::validateMergerSource(m.filePath).isEmpty()) return steps;
        srcs << m.filePath;
    }
    if (!Nas::mergerSourcesConflict(srcs).isEmpty()) return steps;

    // ① 只建目录，不挂任何东西：可撤销，也不遮任何内容。mergerfs 的这条路是
    // 「创建并挂载」（③）一条命令做完两件事、只弹一次授权，所以这一条不是界面
    // 上的一个动作，而是③ 复用的校验 + 建目录那一步 —— 单独成一条是为了让 ③
    // 不必把挂载点/ source 那套规则再写一遍（重挂走的是另一套挂载点校验，见
    // planMergerfsRemount）。
    // 用 install -d 而不是 mkdir：一并把权限定下来，且目录已存在时不报错
    // （重复创建是正常操作）。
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
    // 建目录那一步的全部校验（挂载点合法、source 合法、成员数够）都在
    // planMergerfsCreate 里，这里复用同一份，不各写一遍。
    const auto pre = planMergerfsCreate(plan, mountPoint);
    if (pre.isEmpty()) return steps;

    QStringList srcs;
    for (const Nas::Member &m : plan.members) srcs << m.filePath;

    // 挂载那一条（建目录 + 挂载 + 写元数据，合成一次授权）与「重新挂载」共用
    // mergerfsMountSteps，两条只差参数从哪儿来。
    const auto mount = mergerfsMountSteps(srcs, mountPoint,
                                          Nas::mergerPolicyOption(plan.mergerPolicy));
    if (mount.isEmpty()) return steps;
    return pre + mount;
}

// mergerfs 挂载那一条命令：**建目录 + 挂载 + 把卷的定义写进各 source** 合成一条
// 提权脚本（经一次 sudo）。③「创建并挂载」与「重新挂载」共用它 —— 两条唯一的
// 差别是参数从哪儿来（界面那三样 / 记录里那三样），命令形状、转义、写元数据必须
// 一模一样，不然同一台机器上两条路写出来的 sidecar 就不是同一份东西。
//
// 合成**一条**的理由：提权按**调用**算，分两条就是两次密码框（sudo 的时间戳缓存
// 按调用与终端算，程序喂密码这条路每次都是一次新调用，缓存不上）。合成一条把两次
// 授权压成一次，界面也只问一次密码（密码由 NasPage::askSudoPassword 问，整批共用，
// 见 NasController::setSudoPassword）。
//
// sources / mountPoint / policyOption 由调用方校验过再传进来：③ 走
// validateMountPoint + validateMergerSource（①那一格只收 /mnt 直接子目录），重挂走
// validateRecordedMountPoint + validateMergerSource（记录里的挂载点是别人挂的形状时
// 装不进①那一格）。校验不写在这一层，是为了不让两条路共用一套挂载点规则 —— ①那一格
// 那条套在重挂上，正好把"挂回原处"这条唯一的路挡死（见 nasmodel.cpp 那两条注释）。
static QVector<NasController::Step>
mergerfsMountSteps(const QStringList &sources, const QString &mountPoint,
                   const QString &policyOption)
{
    const QString bin = NasController::mergerfsBinaryPath();
    if (bin.isEmpty()) return {};

    const QStringList priv = privPrefix();

    // POSIX 单引号转义：'…' 里的 ' 换成 '\''，其余照原样。挂载点与 source 都过了
    // validateMountPoint / validateMergerSource，这里只为把 token 原封不动喂给 shell。
    auto shq = [](const QString &t) {
        QString q = t;
        q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        return QLatin1Char('\'') + q + QLatin1Char('\'');
    };

    // 参数由 mergerfsArgsForOption 逐条生成，join 前先把每个 token 单引号包起来。
    QStringList merged;
    for (const QString &a : Nas::mergerfsArgsForOption(sources, mountPoint, policyOption))
        merged << shq(a);

    // 挂载成功后把卷的定义写进**每个 source 目录**（sidecar）。程序挂载走 sudo，
    // 不写 fstab：重启后 fuse 没起来，挂载表、xattr、fstab 三样判据全无从读，卷的
    // 定义在那一刻不存在于任何地方。写在这里的这份卸载、重启都还在，普通用户读得到
    // （见 Nas::mergerMetaFileName 的注释）。写到 source 目录而不是挂载点根：挂载
    // 期间写进 pool 根的内容会按创建策略落到某一支 source，位置不固定；直接写 source
    // 目录是确定的，卸载后也看得见。重挂这一条照旧要写：重挂用的就是这份记录，挂完
    // 把成员与策略照实刷新，下一轮重启认出来的就是此刻这套真实的状态。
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
    // 不标 destructive：挂载可撤销（卸载即恢复），目录原有内容只是暂时被盖住。
    // 破坏性标记会触发「手输卷名二次核对」这道闸，对 mergerfs 这种可撤销操作
    // 是把人问懵的多余一步，所以这里只留「看命令 + Yes/No」这一道确认。
    mt.destructive = false;
    return { mt };
}

// 重挂：照记录挂 —— 挂载点、成员、策略三样全取自记录，界面那三样（①那一格填的
// 目录、②选的那条策略、面板上此刻选中的分区）一律不参与。①那一格只收 /mnt 的
// 直接子目录，记录里的挂载点是别人挂的形状（/data/merged）时装不进来，这一条是
// 那种形状唯一能挂回原处的路。策略照记录的理由见 Nas::mergerfsArgsForOption。
QVector<NasController::Step>
NasController::planMergerfsRemount(const Nas::ExistingArray &rec) const
{
    QVector<Step> steps;
    if (rec.engine != Nas::Engine::MergerFs) return steps;
    // 挂着的卷没有"重挂"这回事：mergerfs 技术上能把同一批 source 再挂一处，那等于
    // 同一份数据两个入口。界面上这一条也禁着（NasPage::remountBlock），这里再守
    // 一道 —— 与 onMountFsClicked 里那一条同一立场：探针或别的入口直接调它，说
    // 同一句话。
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

    // 挂载点落在任何 source 里面（含正好等于一支 source）不能挂：mergerfs 会把刚
    // 挂出来的那一支读进 srcmounts，union 自己套自己，读一次目录就递归爆开。
    for (const QString &s : srcs)
        if (mp == s || mp.startsWith(s + "/")) return steps;

    // 策略照记录。记录里没写策略时给 mergerfs 的默认（mfs）；形状不对（别人手写的
    // 怪值）不挂也不猜：把一条 ep 的重挂改成 mfs，等于改掉"当初新文件落哪"，用户
    // 看到的现象是"重挂完写入行为变了"。
    const QString pol = Nas::safeMergerPolicyOption(rec.policyOption);
    if (pol.isEmpty()) return steps;

    return mergerfsMountSteps(srcs, mp, pol);
}

// ── iSCSI 导出（两条路线共用）───────────────────────────────
// 用 targetcli 而不是手写 configfs：configfs 的目录名和属性名写错会留下
// 删不掉的残核，targetcli 失败则是可撤销的。参数未查证前不猜。
// ── iSCSI 导出（两条路线共用）───────────────────────────────
//
// 为什么用 targetcli 而不是直接写 configfs（虽然直接写更快、错误码更精确）：
//   直接操作 configfs 的**创建顺序错了会留下难以清除的内核残留**，
//   而 targetcli 失败是可撤销的。本机无法实机验证（非 root，加载不了模块），
//   在没有端到端验证之前选可撤销的那条路。
//
// 已在本机从 Ubuntu 的 rtslib_fb 源码核对的事实：
//   · 整个 rtslib_fb 只有一处 os.mkdir，auth/ 只作为 feature 字符串出现，
//     从不被创建 → tpgt_N 的子目录由内核自动生成，
//     因此**拆除时不要单独 rmdir auth**（会失败）。
//   · LUN 是符号链接：os.symlink(tpg_lun.path, "<目录>/<alias>")
//   · BlockStorageObject 写的是 udev_path=<dev> 与 readonly=<0|1>
//   · FileIO 的 size 只在"不是块设备"时才必需
QVector<NasController::Step>
NasController::planIscsiExport(const QString &backingPath, const QString &iqn,
                               const QString &portalIp, bool allowAnon) const
{
    QVector<Step> steps;
    if (!safeDevicePath(backingPath)) return steps;
    // IQN 必须全小写且形如 iqn.YYYY-MM.domain:suffix —— configfs 对
    // 大小写和非法字符直接回 EINVAL，最难查的就是这种"没反应"的错误。
    static const QRegularExpression iqnRe(
        "^iqn\\.[0-9]{4}-[0-9]{2}\\.[a-z0-9._-]+(:[a-z0-9._-]+)?$");
    if (!iqnRe.match(iqn).hasMatch()) return steps;

    // backstore 名从设备名推导，不用哈希：哈希名（形如 sb_3f2a1c）在
    // /backstores/block/ 下根本看不出对应哪块盘，清理时极易删错或漏删。
    // 只留字母数字，"/" 转 "-"，最长 32 字符（configfs 名字长度有限）。
    QString baName = backingPath;
    baName.remove("/dev/");
    baName.replace('/', '-');
    baName.replace(QRegularExpression("[^A-Za-z0-9-]"), "-");
    baName = "nas_" + baName.left(28);

    // 1) 模块：导出块设备要 IBLOCK，不是名字更像的 target_core_file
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

    // 2) 持久化模块加载：否则重启后 targetctl restore 会因为
    //    插件不在而失败，而失败发生在开机早期，界面上看不到。
    Step modconf;
    modconf.program = privProgram(priv, "tee");
    modconf.args = privArgs(priv, "tee",
                            { "/etc/modules-load.d/server-toolbox-iscsi.conf" });
    // 内容通过 describe 说明，实际由调用方以 heredoc 方式提供；
    // 这里不用 shell 重定向（拼字符串 = 注入口），改由 tee 读 stdin。
    // 早先这里**没有** stdinLines：`sudo tee <path>` 读的是程序自己的 stdin，
    // 而 QProcess 只在 stdinLines 非空时才关闭写端 —— tee 就一直等输入，
    // 界面卡在这一步。现在把内容写明白（三行模块名），heredoc 交付后关闭。
    modconf.stdinLines = { "target_core_mod", "target_core_iblock", "iscsi_target_mod" };
    modconf.describe = "写入 /etc/modules-load.d/server-toolbox-iscsi.conf"
                       "（内容：target_core_mod / target_core_iblock / iscsi_target_mod）";
    modconf.destructive = false;
    steps.append(modconf);

    // 3) targetcli 一次性建好。auto_save_on_exit 显式关掉：
    //    它默认 true，退出时隐式 saveconfig —— 会把配置（含 CHAP 明文）
    //    落盘到 /etc/rtslib-fb-target/saveconfig.json，而我们没要求保存。
    QStringList cmds;
    cmds << QString("backstores/block create name=%1 dev=%2").arg(baName, backingPath);
    cmds << QString("iscsi/ create %1").arg(iqn);
    cmds << QString("cd /iscsi/%1/tpg1").arg(iqn);
    cmds << QString("luns/ create /backstores/block/%1").arg(baName);
    // portal：不写就是 0.0.0.0:3260
    if (!portalIp.isEmpty())
        cmds << QString("portals/ create %1").arg(portalIp);

    if (allowAnon) {
        // LIO 的 "Demo Mode"：ACL 关闭，任意 initiator 可读写。
        // 这三个属性必须一起设，只设 generate_node_acls 是不够的。
        cmds << "set attribute generate_node_acls=1";
        cmds << "set attribute cache_dynamic_acls=1";
        cmds << "set attribute demo_mode_write_protect=0";
        cmds << "set parameter AuthMethod=None";
    } else {
        // 不放行匿名，但也不在这里凭空造 ACL —— 没有 ACL 的 target
        // 谁也连不上，这是**正确**的状态，页面上要提示用户先登记 IQN。
        cmds << "set attribute generate_node_acls=0";
        cmds << "set attribute demo_mode_write_protect=1";
    }
    // 不 saveconfig：见上。重启后由 target.service 恢复的前提是
    // 用户显式保存过，页面另有"保存配置"入口。
    Step tc;
    tc.program = privProgram(priv, "targetcli");
    // 命令经 stdin 传入而非拼进 shell：见 run() 里对 stdin 的处理
    tc.args = privArgs(priv, "targetcli", { "auto_save_on_exit=false", "-" });
    tc.describe = QString("用 targetcli 导出 %1 为 %2%3")
                      .arg(backingPath, iqn,
                           portalIp.isEmpty() ? "（监听 0.0.0.0，全网可连）"
                                              : QString("，监听 %1").arg(portalIp));
    tc.destructive = false;
    tc.stdinLines = cmds;      // 见 Step 的新字段
    steps.append(tc);

    // 5 条命令一次授权（见 bundlePrivSteps 的实测说明：逐条 pkexec = 逐次密码框）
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

    // 撤销比创建更危险：顺序错就留下 orphan backstore —— targetcli 的
    // ls 里看不见、内核里还在占着设备。targetcli 的 delete 自己处理顺序，
    // 所以这里同样交给它，而不是自己 rmdir。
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

    // 若 backing 是 loop 设备，必须在 backstore 删掉**之后**才能 detach，
    // 否则 EBUSY。顺序由 steps 保证。
    if (backingPath.startsWith("/dev/loop")) {
        Step l;
        l.program = privProgram(priv, "losetup");
        l.args = privArgs(priv, "losetup", { "-d", backingPath });
        l.describe = QString("释放回环设备 %1").arg(backingPath);
        l.destructive = false;
        steps.append(l);
    }
    // 一次授权。set -e 保证 targetcli 失败时不会跑到 losetup（EBUSY 那条路径
    // 原本靠 steps 的顺序挡，现在靠脚本内的顺序挡，语义一样）。
    return bundlePrivRuns(steps, QString("撤销 iSCSI 导出 %1").arg(iqn));
}

// SMB 片段文件：/etc/samba/smb.d/<name>.conf
// 片段靠索引文件被 Samba 读到（见 Nas::smbIncludePresent 上方的实测结论：
// include 不认通配符、也不认目录）。撤销只删这一个文件，主配置的 include
// 行指向的是索引，不是它，所以片段之间互不干扰。
static QString smbConfPath(const QString &shareName)
{
    QString n = shareName;
    n.replace(QRegularExpression("[^A-Za-z0-9._-]"), "_");
    if (n.isEmpty()) n = "share";
    // 索引不在片段目录里，这里的名字不会撞上它（见 smbIndexPath 的注释）。
    return smbFragmentDir() + "/" + n + ".conf";
}

// POSIX 单引号转义（同 planMergerfsMount 里的写法）：把要进脚本的 token 原样包起来。
static QString shq(const QString &t)
{
    QString q = t;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

// 把一批 root 命令合成**一次**提权脚本。
//
// 起因是真机上的现象：点② 之后密码框一个接一个，输对了也继续问。polkit 的授权是
// 按 **每次 pkexec 调用** 要一次，本机
// /usr/share/polkit-1/actions/org.freedesktop.policykit.policy 里
// org.freedesktop.policykit.exec 是 auth_admin，全文件 auth_admin_keep 计数为 0
// （实测 grep），也就是说没有"授权时间戳"可复用 —— 7 条 pkexec 就是 7 个密码框。
// 本机的授权 agent 是 polkit 系最小的那一类，不复用时间戳（mergerfs 挂载那条链
// 早就为此把建目录+挂载合成了一条，见 planMergerfsMount 的注释）。
//
// 合成一条 `pkexec bash -c <脚本>`，脚本里 set -e：任一条失败就停，不会把半套
// 配置 reload 上线。子命令逐条留在 Step::subs 里给确认框摊开，用户看到的条数与
// 真执行的条数一致。
QVector<NasController::Step>
NasController::bundlePrivSteps(const QVector<Step> &steps, const QString &describe) const
{
    if (steps.isEmpty()) return {};

    // heredoc 的分隔符。配置内容由程序生成，真要在正文里出现这个串，heredoc
    // 就在那一行被截断 —— 宁可整条链不生成，也不要写出一份被腰斩的 smb.conf。
    static const QString kDelim = QStringLiteral("SERVER-TOOLBOX-EOF");

    const QStringList priv = privPrefix();
    QString script = QStringLiteral("set -e\n");
    QVector<Step::Sub> subs;
    for (const Step &s : steps) {
        // 脚本已经以 root 跑（外层那一次 sudo 提权），sudo 自己的参数在这里要去掉
        // —— 脚本内每条命令不再各自提权，这一条就是"一次授权"的全部机制。
        const QString progName = (s.program == QLatin1String("sudo"))
                                     ? s.args.value(priv.size()) : s.program;
        const QStringList rest = (s.program == QLatin1String("sudo"))
                                     ? s.args.mid(priv.size() + 1) : s.args;
        if (progName.isEmpty()) return {};   // sudo 后面没有命令：不生成半条脚本
        const QString progPath = resolvedProgram(progName);

        QStringList toks;
        for (const QString &a : rest) toks << shq(a);
        QString line = shq(progPath);
        if (!rest.isEmpty()) line += QStringLiteral(" ") + toks.join(QStringLiteral(" "));

        if (!s.stdinLines.isEmpty()) {
            const QString body = s.stdinLines.join(QLatin1Char('\n'));
            if (body.contains(kDelim)) return {};
            // 引号包住的 delimiter 不做变量展开：正文里的 $ 与 ` 原样进文件。
            // tee 把 stdin 回显到 stdout，丢掉 —— 整条脚本的输出要留在日志里能读。
            // 非 tee 的（targetcli 一类）保留 stdout：它回显"建了什么"，那是
            // 出问题时唯一能看到的东西，丢了就只剩退出码。
            if (QFileInfo(progPath).baseName() == QLatin1String("tee"))
                line += QStringLiteral(" > /dev/null");
            line += QStringLiteral(" <<'") + kDelim + QLatin1Char('\'');
            // 只读类命令（optional）：失败不许中断整条链。`|| true` 写在命令行的
            // 末尾、heredoc 正文之前，bash 认这里是同一条命令的结尾。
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
    // 子命令里有任何一条破坏性，整条链就按破坏性走强确认（闸在页面那边，
    // 手输核对的名字由调用方提前摆进 m_pendingConfirmName）
    for (const Step &s : steps)
        if (s.destructive) out.destructive = true;
    return { out };
}

// 整条计划：连续的需要 root 的步并成**一次**提权，其余步原样留在序列里。
// "连续"这条要紧：镜像创建是 2 条 install（要 root）+ 1 条 nasrs（普通用户跑，
// 目录才归当前用户）。把 nasrs 塞进 root 脚本，它建出来的 sidecar 全变 root
// 所有，后续同步就写不进去 —— 那正是 install 里带 -o/-g 的原因。
QVector<NasController::Step>
NasController::bundlePrivRuns(const QVector<Step> &steps, const QString &title) const
{
    QVector<Step> out;
    QVector<Step> run;
    auto flush = [&]() {
        if (run.isEmpty()) return;
        const auto b = bundlePrivSteps(run, QString("%1（%2 条命令，一次提权）")
                                          .arg(title).arg(run.size()));
        if (b.isEmpty()) { out.clear(); return; }   // 生成失败：整批作废，不留半条链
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

// SELinux Enforcing 时让 smbd 读得到这个路径。两条路按路径性质分：
//   · FUSE（mergerfs）挂载点打不了 samba_share_t 标签 —— SELinux 专设了
//     samba_share_fusefs 布尔值，打开它；
//   · 普通分区给这条路径登记 fcontext 再 restorecon：标签持久、只放行这一条
//     路径，比"全局允许 Samba 导出任意文件"（samba_export_all_rw）窄得多。
// 工具缺失时退回全局布尔值。整步是 optional：修不了也不许把主操作拖垮。
// 这一份被两处共用（导出、以及文件挂载页的「赋权」）—— 同一台机器上两条路
// 写出来的 SELinux 状态必须一样。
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
    // 新内容里必须还有 [global]：段定位算错时会写出一份没有全局参数的配置，
    // 那台机器上所有共享一起变（workgroup、security、passdb backend 全丢）。
    if (!newText.contains("[global]", Qt::CaseInsensitive)) return steps;
    if (findTool("testparm").isEmpty()) return steps;   // 校验不在就别生成一条注定失败的链
    const QString main = smbMainConf();
    if (main.isEmpty() || !QFileInfo::exists(main)) return steps;

    const QStringList priv = privPrefix();
    Step bak;
    bak.program = privProgram(priv, "cp");
    bak.args = privArgs(priv, "cp", { "-a", main, main + ".server-toolbox.bak" });
    bak.describe = QString("备份主配置到 %1.server-toolbox.bak").arg(main);
    bak.destructive = false;   // 只写一个备份文件，原文件在写之前不动
    steps.append(bak);

    Step out;
    out.program = privProgram(priv, "tee");
    out.args = privArgs(priv, "tee", { main });
    out.describe = describe;
    out.stdinLines = { newText.trimmed() };   // 内容经 stdin 交付，不进 argv（拼字符串 = 注入口）
    out.destructive = true;   // 整份重写：改的是整机共享的唯一入口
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
    reload.needsRoot = true;   // 非 root 的 systemctl 会回"Interactive authentication required"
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
        // 与 planSmbExport 里查密码库那一条用同一份用户名校验（那里是"只读检查"，
        // 这里是"把整棵树的属主交出去"，判据不能各写一遍）
        if (!Nas::validateSmbUser(user).isEmpty()) return steps;   // 不猜属主该是谁
        Step ch;
        ch.program = privProgram(priv, "chown");
        ch.args = privArgs(priv, "chown", { "-R", user, path });
        ch.describe = QString("把 %1 整棵树的属主改成 %2（smbd 以 force user=%2 落文件，"
                              "属主不对时写入报 EACCES，日志里看不出根因在目录属主上）")
                        .arg(path).arg(user);
        ch.destructive = true;   // -R 动整棵树
        steps.append(ch);
    }
    if (selinuxLabel && selinuxEnforcingNow()) {
        Step sel;
        sel.program = "sh";
        sel.args = QStringList{ QStringLiteral("-c"), selinuxSmbScript(path) };
        sel.describe = QString("让 Samba 能读 %1（SELinux 默认只放行带 samba_share_t 标签的路径）")
                           .arg(path);
        sel.needsRoot = true;
        sel.optional = true;   // 修不了也不许把整条链拖垮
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
    // 共享名与配置内容都必须先过模型层校验，这里再兜一道底
    if (!Nas::validateShareName(shareName).isEmpty()) return steps;
    if (shareSection.trimmed().isEmpty()) return steps;
    // 内容必须真含一个 path= 行，且该路径本身合法。这里从 [name] 段里
    // 抠出 path 值再交给模型层校验，防止调用方绕过 makeShareSection 拼串。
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

    // 1) 建目录（drop-in 目录可能不存在）。非破坏。
    Step mkdir;
    mkdir.program = privProgram(privPrefix(), "install");
    mkdir.args = privArgs(privPrefix(), "install", { "-d", "-m", "0755", smbFragmentDir() });
    mkdir.describe = QString("创建 SMB 片段目录 %1").arg(smbFragmentDir());
    mkdir.destructive = false;
    steps.append(mkdir);

    // 2) 写片段：用 tee 覆盖该 <name>.conf。只覆盖同名片段，不动主配置。
    //    对同名共享是"覆盖"——这就是重复导出的语义，UI 会提示。
    Step write;
    write.program = privProgram(privPrefix(), "tee");
    write.args = privArgs(privPrefix(), "tee", { confPath });
    write.describe = QString("写入共享配置 %1（共享名 %2）").arg(confPath, shareName);
    write.stdinLines = { shareSection.trimmed() };   // 经 stdin 传入，不进 argv
    write.destructive = false;   // 覆盖的是我们自己的片段文件，非用户数据
    steps.append(write);

    // 3) 重写索引。Samba 的 include 不认通配符（实测），所以"目录里有什么"
    //    必须由索引逐条列出来。索引是程序全权拥有的文件：整份重写，不追加。
    //    新片段还没落盘，列表里没有它，得手动排进去（sort 后位置固定，
    //    确认框里看到的条数与真写下去的条数一致）。
    QStringList frags = smbExistingFragments();
    if (!frags.contains(confPath)) frags << confPath;
    frags.sort();
    bool idxOk = true;
    const QString index = Nas::smbIndexContent(frags, &idxOk);
    if (!idxOk) return {};   // 有片段名不合规矩：不生成半条链
    Step widx;
    widx.program = privProgram(privPrefix(), "tee");
    widx.args = privArgs(privPrefix(), "tee", { smbIndexPath() });
    widx.describe = QString("重写片段索引 %1（%2 条 include，含本次的 %3）")
                        .arg(smbIndexPath()).arg(frags.size()).arg(confPath);
    widx.stdinLines = { index.trimmed() };   // 经 stdin 传入，不进 argv
    widx.destructive = false;   // 覆盖的是程序自己的索引
    steps.append(widx);

    // 4) 主配置缺 include 时补上。这一行缺着，上面三步等于写了一堆没人读的文件。
    //    计划里带备份：主配置是整机共享的唯一入口，改坏了是全部共享一起停。
    //    整份重写（读到的原文 + 一行 include），不是 sed 就地改：sed 改 ini
    //    要看上下文，程序不猜；重写的输入是刚读到的那一份，逐条确认摊开。
    const QString mainText = readSmbMainConf();
    if (!Nas::smbIncludePresent(mainText, smbIndexPath())) {
        if (mainText.isEmpty()) return {};   // 读不到主配置：不猜内容，不追加
        Step bak;
        bak.program = privProgram(privPrefix(), "cp");
        bak.args = privArgs(privPrefix(), "cp", { "-a", smbMainConf(), smbMainConf() + ".server-toolbox.bak" });
        bak.describe = QString("备份主配置到 %1.server-toolbox.bak").arg(smbMainConf());
        bak.destructive = false;   // 只写一个备份文件，原文件不动
        steps.append(bak);

        Step mod;
        mod.program = privProgram(privPrefix(), "tee");
        mod.args = privArgs(privPrefix(), "tee", { smbMainConf() });
        mod.describe = QString("把 include = %1 加进主 smb.conf 的 [global] 段"
                               "（其余内容照原样重写）").arg(smbIndexPath());
        mod.stdinLines = { Nas::insertSmbInclude(mainText, smbIndexPath()).trimmed() };
        // 这一条改的是**别人的**配置（这台机器上所有共享都归它管），标破坏性：
        // 界面会为它弹强确认，并要手输共享名核对（见 NasPage::exportSmb）。
        mod.destructive = true;
        steps.append(mod);
    }

    // 5) testparm 离线校验：内容不合法就别 reload，免得把整个 Samba 配崩。
    //    顺序要紧：include 行加好了、索引也重写了，这里才测得到新片段。
    Step check;
    check.program = privProgram(privPrefix(), "testparm");
    check.args = privArgs(privPrefix(), "testparm", { "-s", smbMainConf() });
    check.describe = "testparm 校验 smb.conf（片段有语法错误会在这里暴露）";
    check.destructive = false;
    steps.append(check);

    // 5.5) SELinux：Enforcing 时 smbd 除了文件权限还要过标签检查。本机实测：
    //      /mnt/vol1 是 unlabeled_t、mergerfs 的挂载点是 fusefs_t —— 客户端
    //      认证能过，一进共享就"没有权限"（而 cody 自己在桌面上访问是好的，
    //      很容易误判成 Samba 配错了）。分两种情形修：
    //      · FUSE（mergerfs）挂载点：打不了 samba_share_t 标签，SELinux 专设了
    //        samba_share_fusefs 布尔值，打开它；
    //      · 普通分区：给这个路径登记 fcontext 并 restorecon（标签持久、只放行
    //        这一条路径，比"全局允许 Samba 导出任意文件"窄得多）。
    //      工具缺失时退回 samba_export_all_rw。整步 optional：修不了也不许
    //      把导出拖垮（导出本身还是对的）。
    if (selinuxEnforcingNow()) {
        Step sel;
        sel.program = "sh";
        sel.args = QStringList{ QStringLiteral("-c"), selinuxSmbScript(sharePath) };
        sel.describe = QString("让 Samba 能读 %1（SELinux 默认只放行带 samba_share_t 标签的路径）")
                           .arg(sharePath);
        sel.needsRoot = true;   // 并进 ② 的那一次提权
        sel.optional = true;
        steps.append(sel);
    }

    // 6) 让 Samba 重载（不 restart，避免中断已有连接）。单元名按本机实测定，
    //    Debian/Ubuntu/Arch 是 smbd，RHEL/Fedora/openEuler/SUSE 是 smb。
    const QString unit = smbUnit();
    // 整条链合成**一次**提权：逐条 pkexec 在这台机器上就是 7 个密码框（见
    // bundlePrivSteps 的实测说明）。子命令逐条留在 subs 里给确认框摊开。
    const QString bundleTitle = QString("导出 SMB 共享 %1").arg(shareName);
    if (unit.isEmpty()) return bundlePrivRuns(steps, bundleTitle);   // 没有单元文件就别生成一条注定失败的命令
    Step reload;
    reload.program = "systemctl";
    reload.args = { "reload-or-restart", unit };
    reload.describe = QString("重载 %1.service 使新共享生效").arg(unit);
    reload.destructive = false;
    reload.needsRoot = true;   // 非 root 的 systemctl 会回"Interactive authentication required"（沙盒实测）
    steps.append(reload);

    // 7) 查映射用户在 Samba 的本地密码库里有没有账号。
    //    「导出了却连不上」最常就是这个原因：系统里有 cody，Samba 的密码库是
    //    另一套（tdbsam），smbpasswd -a 之前 pdbedit 查不到，登录直接回
    //    NT_STATUS_LOGON_FAILURE —— 用户看到的只是"密码错误"。只读、并进同一次
    //    提权（不额外弹框），失败也不许中断（optional）。页面拿这段输出把红字
    //    换成一句实话，见 NasPage::onAllFinished 的 SmbExport 分支。
    {
        // valid users 才是认证名单；页面写的就是单个用户名。
        // %S、@group、多用户列表这一类不猜（正则不过就跳过检查）。
        QString shareUser;
        for (const QString &line : shareSection.split('\n')) {
            const QString t = line.trimmed();
            if (t.startsWith("valid users =")) { shareUser = t.section('=', 1).trimmed(); break; }
        }
        // 判据在 Nas::validateSmbUser（改属主那一条与文件挂载页共用同一份）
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

    // 删片段前先看它在不在（不存在就别 rm，避免误导性的报错）
    Step del;
    del.program = privProgram(privPrefix(), "rm");
    del.args = privArgs(privPrefix(), "rm", { "-f", confPath });
    del.describe = QString("删除共享配置片段 %1（撤销共享 %2）").arg(confPath, shareName);
    del.destructive = true;   // 删除配置文件，虽可恢复，仍标记为破坏性以走强确认
    steps.append(del);

    // 索引里那条 include 得跟着删。Samba 对指向不存在文件的 include 是
    // 静默忽略（实测 testparm 退出码 0、只把这一行留在段里），所以留着不会
    // 报错，但那是"配置里写着读不到的东西"——下次导出的索引由列表生成，
    // 列表里没有它，这行就再也不会出现。这里当场重写，不留悬空引用。
    QStringList frags = smbExistingFragments();
    frags.removeAll(confPath);
    frags.sort();
    bool idxOk = true;
    const QString index = Nas::smbIndexContent(frags, &idxOk);
    if (!idxOk) return {};   // 列表里有名字不合规矩：不生成半条链
    // 空索引是**正常结果**（撤销最后一个共享）。探针实测：把"正文为空"当失败
    // 判据时，撤销最后一个共享生成 0 步，点了撤销什么也不做，共享留在局域网里。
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
    reload.needsRoot = true;   // 同上：非 root 的 systemctl 注定失败
    steps.append(reload);

    return bundlePrivRuns(steps, bundleTitle);
}

QVector<NasController::Step>
NasController::planSambaPassword(const QString &user, const QString &password) const
{
    // 用户名会进 argv（root 脚本里的参数）→ 只放行 Linux 用户名的字符集。
    static const QRegularExpression userRe("^[A-Za-z_][A-Za-z0-9_.-]{0,31}$");
    if (!userRe.match(user).hasMatch()) return {};
    // smbpasswd 不接受空密码（会把它当成"没输入"），这里先拒，别到 pkexec
    // 授权之后才失败 —— 那时用户已经输过 root 密码了。
    if (password.isEmpty()) return {};
    // 换行会把 stdin 的两行协议打乱（第二行被当成密码重敲），拒绝而不是截断。
    if (password.contains(QLatin1Char('\n')) || password.contains(QLatin1Char('\r')))
        return {};

    Step s;
    s.program = privProgram(privPrefix(), "smbpasswd");
    s.args = privArgs(privPrefix(), "smbpasswd", { "-s", "-a", user });
    s.describe = QString("给 %1 设 Samba 密码（局域网连接共享时输入它）").arg(user);
    s.destructive = false;   // 改的是 Samba 密码库里的一个账号，不碰文件
    s.stdinLines = { password, password };   // 只走 stdin，不进 argv / 日志
    QVector<Step> steps{ s };

    // 立刻用同一个密码在本机登录一次：设没设上、Samba 认不认，当场见分晓。
    // 「设了密码但客户端说密码错误」最难查的就是这一步没人验 —— 现在验了，
    // 失败时的输出是 smbclient 的原话（NT_STATUS_LOGON_FAILURE 之类），
    // 比客户端一句"密码错误"有用得多。
    //
    // 密码同样不进 argv：这条 sh 脚本从 stdin 收凭据、自己写进 0600 的临时
    // 文件（smbclient 的 -A 会读它），用完删掉。临时文件用 mktemp 建，
    // 不抢固定名字 —— /tmp 里放着一份固定名字的凭据文件是白送人。
    const QString smbclient = resolvedProgram("smbclient");
    if (smbclient.isEmpty()) return steps;   // 没装 smbclient：只设密码，不验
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

// ── 执行 ────────────────────────────────────────────────────
void NasController::run(const QVector<Step> &steps)
{
    if (m_queueRunning) return;      // 一次只跑一批
    m_queue = steps;
    m_queueIndex = 0;
    m_cancelRequested = false;
    m_queueRunning = true;

    // 逐条把"将要执行什么"写进日志模块。破坏性操作（建阵列、含删除的同步）
    // 在 confirmSteps 确认闸之后才到这里，所以日志记的是真执行的命令，不是"计划过"。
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
        // 每一步的结果进日志模块：出问题时"哪一步、什么命令、报了什么"能在
        // LogPage 里读到，而不是只剩界面上一句"完成 / 中途失败"。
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

    // 用绝对路径启动：桌面会话的 PATH 常缺 /usr/sbin（见 findTool 注释）
    m_process->start(resolvedProgram(s.program), s.args);

    // stdin 的两样东西按顺序喂，顺序不能换：
    //   ① sudo -S 的密码（这一批一次弹框问来的，见 setSudoPassword）；
    //   ② 这一步要交给子命令的输入（targetcli 一类"从 stdin 读命令"的工具）。
    // sudo 把 stdin 转交给子命令（`sudo -S targetcli -` 那一条），密码必须先进 sudo
    // 的嘴，子命令才拿得到剩下的行。写完关闭写端：不关，targetcli 就一直等输入，
    // 进程永不退出 —— 表现为界面卡死在"步骤 N"（早先这里就是只写不关）。
    // 空密码 = 免密机器（sudo -n 那档）：不喂也不关，让 sudo 自己判定，程序不猜。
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

    // 先确认它真的是我们的挂载点，再动手卸：
    // 对没挂载的目录跑 umount 只是报错，但对挂着的别的文件系统跑
    // umount 会把别人正在用的东西卸掉。umount 对未挂载目标会失败，
    // 所以这一步本身就是那道检查，失败即停。
    const QStringList priv = privPrefix();
    Step um;
    um.program = privProgram(priv, "umount");
    um.args = privArgs(priv, "umount", { mountPoint });
    um.describe = QString("卸载 %1").arg(mountPoint);
    // 卸载会把卷上未落盘的写丢掉，且若有进程正在读这里的文件会失败，
    // 属于会影响别人的操作，走确认。
    um.destructive = true;
    steps.append(um);
    return steps;
}
// ── 软件镜像（nasrs RAID1）──────────────────────────────────
//
// 这条路线是"能真跑通"的那一条：普通用户权限、无内核模块、无 targetcli。
// 所以这里的注释重点不在"还没做什么"（raidfs 那两条写的是那个），而在
// "路径与属主为什么必须这么定"。
//
// 目录形状由模型层的 Nas::validateMirrorDir 把关（纯字符串判断，可离线测）；
// 这里再加一条只有拿着卷名才能判的规矩：目录必须叫 <卷名>.nas-mirror。
// 那条规矩顺手挡掉了最贵的一种填错 —— 把镜像目录写成挂载点本身，
// 也就是"镜像整个分区"，一旦带上删除多余文件，副本分区上原有的东西全没。
QVector<NasController::Step>
NasController::planMirrorCreate(const Nas::Plan &plan, bool autoSync) const
{
    QVector<Step> steps;
    if (!safeVolumeName(plan.volumeName)) return steps;
    if (plan.engine != Nas::Engine::MirrorRs) return steps;
    if (plan.members.size() != Nas::kMirrorMembers) return steps;

    // 叶子目录名必须正好是 <卷名>.nas-mirror，逐段比而不是 endsWith。
    // 这条守卫挡的是最贵的一种填错：把镜像目录写成挂载点本身（/mnt/d1），
    // 形状校验过得去，一旦勾上"删除多余文件"，删的就是那个分区上原有的东西。
    // 用 endsWith 也不行：写成 "." + 卷名 + ".nas-mirror" 会把正确的
    // /mnt/d1/nas.nas-mirror 判成非法（探针就是这么抓出来的 —— 当时两个合法
    // 目录一条命令都生成不出来，界面上表现为"点了创建阵列什么也没发生"）；
    // 写成不带点又会放行 /mnt/d1/xnas.nas-mirror 这种粘在前缀上的名字。
    const QString leafWant = plan.volumeName + ".nas-mirror";
    QStringList dirs;
    bool wholeMerge = false;
    for (int i = 0; i < plan.members.size(); ++i) {
        const QString p = plan.members.at(i).filePath;
        if (Nas::validateMirrorDir(p).isEmpty() == false) return steps;
        // 主副本可以就是合并卷的挂载点本身（"A+B 的合并内容同步到 C"）。
        // 那是用户点名的用法，形状检查对它不适用；只放行真挂着 mergerfs 的路径。
        const bool isMergeRoot = (i == 0) && isMergerfsMountPoint(p);
        if (!isMergeRoot && p.section('/', -1) != leafWant) return steps;
        if (isMergeRoot) wholeMerge = true;
        dirs << p;
    }
    // 两个目录重了必须拒：nasrs 自己也会拒，但那要等到用户点下确认之后。
    if (dirs.at(0) == dirs.at(1)) return steps;

    const QString uid = QString::number(::getuid());
    const QString gid = QString::number(::getgid());

    for (int i = 0; i < dirs.size(); ++i) {
        // 合并卷根目录本来就是挂载点、也已经是那个属主：不去 chmod/chown 它。
        if (wholeMerge && i == 0) continue;
        Step s;
        s.program = privProgram(privPrefix(), "install");
        // -o/-g 给当前用户：挂载点十有八九是 root:root 0755，
        // 建出来的目录若还是 root 所有，后面 nasrs（普通用户）一个文件都写不进去，
        // 而它报的是 EACCES，看不出根因在目录属主上。
        s.args = privArgs(privPrefix(), "install",
                          { "-d", "-m", "0775", "-o", uid, "-g", gid, dirs.at(i) });
        s.describe = QString::fromUtf8("%1 建副本目录 %2（属主给当前用户，后续同步不再要 root）")
                        .arg(i == 0 ? "主网" : "副本", dirs.at(i));
        // install -d 对已存在的目录是幂等的，也不碰里面已有的文件 → 非破坏
        s.destructive = false;
        steps.append(s);
    }

    // 常驻服务：界面只做控制面，同步交给 systemd 监督的 nasrs --watch。
    // 排在 install 之后（目录得先有），并和 install 连续 —— 提权合成一次。
    const auto svc = planMirrorService(plan);
    steps += svc;

    // 建完目录顺手登记元数据（不拷贝）：这样界面立刻能画彩线、重开时能自动回填
    // 主/副，不必先跑一轮。nasrs 写 sidecar 是普通用户权限（目录已属当前用户），
    // 排在最后：服务若先跑了一轮，它也会写 sidecar（--preserve 会 chown 回目录属主），
    // 这一条把它覆盖成同一份内容。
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
    // install + 服务三步合成一次授权；nasrs 那条留在脚本外（普通用户跑，
    // sidecar 才归当前用户 —— install 带 -o/-g 就是为了这个）。见 bundlePrivRuns 注释。
    return bundlePrivRuns(steps, QString("创建镜像卷 %1").arg(plan.volumeName));
}

// 常驻服务要执行引擎，但 SELinux 的 init_t 不允许执行用户家目录里的
// user_home_t 二进制（实测 avc: denied { execute } ... user_home_t），
// 而 AppImage 的 /tmp/.mount_* 又会在程序退出后消失。所以统一安装一份到
// /usr/local/bin/nasrs（那目录是 bin_t，程序退出后仍在），单元指向它。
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
    if (src.isEmpty()) return steps;   // 引擎都找不到：服务无从谈起（沿用建目录那条的语义）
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
    wr.stdinLines = QStringList{ text.trimmed() };   // 正文由程序写入，不进 argv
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
    Q_UNUSED(autoSync);   // 定时同步现在由 systemd 服务负责，这个参数只为兼容旧调用点
    QVector<Step> steps;
    if (!Nas::validateMirrorDir(primaryDir).isEmpty()) return steps;
    if (!Nas::validateMirrorDir(secondaryDir).isEmpty()) return steps;
    if (primaryDir == secondaryDir) return steps;   // 自己拷自己：nasrs 也会拒，这里先挡
    const QString bin = nasrsBinaryPath();
    if (bin.isEmpty()) return steps;
    const QString unit = Nas::mirrorUnitName(volumeName);
    if (unit.isEmpty()) return steps;

    if (!deleteExtras) {
        // 常驻服务是唯一的写入方。start 保证它在跑（已跑就是空操作），
        // SIGUSR1 让它不等下一个 5 分钟、立刻醒一轮。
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

    // 勾了删除：常驻服务永远只增不删（定时那条不许自动删文件），
    // 所以这一轮必须「停服务 → 单跑一次 --delete-extras → 再起服务」，
    // 保证同一时刻只有一个写入方。
    Step stop;
    stop.program = "systemctl";
    stop.args = { "stop", unit };
    stop.needsRoot = true;
    stop.describe = QString::fromUtf8("先停常驻服务 %1（下面这一轮要删文件，不能两个写入方）").arg(unit);
    stop.destructive = false;
    steps.append(stop);

    Step one;
    one.program = bin;                       // 普通用户跑：删的也是用户自己的文件
    one.args = { "mirror", "--primary", primaryDir,
                 "--secondary", secondaryDir, "--once", "--delete-extras" };
    if (!volumeName.isEmpty() && safeVolumeName(volumeName))
        one.args << "--volume" << volumeName;
    one.describe = QString::fromUtf8("同步到副本 %1，并删除副本上主网没有的文件").arg(secondaryDir);
    one.destructive = true;                  // 二次确认 + 手输卷名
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
    dis.optional = true;   // 本来就没启用/没在跑时不要因为它中断拆除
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
//
// 为什么压成一段 bash -c：判"这条规则已在"的 guard 要能把加规则那两条包住
// （已经在的端口不重复加），这个结构用"一步一条命令"摆不出来 —— guard 失败会
// 被 set -e 当成整条链失败。脚本里只塞数字端口与白名单路径，argv 是
// sudo bash -c <脚本>，没有拼接出来的可改写命令。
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
    if (op.run.isEmpty()) return steps;   // None / 越界端口：不生成任何命令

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

// 网页文档服务：共享根与端口先过 Nas:: 那两条判据（判据在页面里也被用一次，
// 这里再挡一次 —— 页面被改、被绕过时，计划本身不该生成一条会写坏配置的链）。
QVector<NasController::Step>
NasController::planDocsInstall(const QString &root, int port, const QString &auth,
                               int systemdVersion, const Nas::FirewallEnv &fw) const
{
    QVector<Step> steps;
    if (!Nas::validateDocsRoot(root).isEmpty()) return steps;
    if (!Nas::validateDocsPort(port).isEmpty()) return steps;
    const QString src = docsEngineCandidate();
    if (src.isEmpty()) return steps;   // 没有认 docs 的引擎：服务无从谈起（沿用镜像那一条的语义）
    // 与镜像服务同一个路径理由：SELinux 的 init_t 不许执行用户家目录里的二进制，
    // AppImage 的 /tmp/.mount_* 在程序退出后消失。见 mirrorServiceBinary 的注释。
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
    cfg.stdinLines = QStringList{ Nas::docsConfigText(root, port, auth, "builtin:blue").trimmed() };
    cfg.describe = QString::fromUtf8("写配置 %1（共享根 %2，端口 %3，认证 %4）")
                       .arg(QString::fromUtf8(Nas::kDocsConfigPath), root)
                       .arg(port).arg(auth);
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
    // 单元正文按这台机器的真版本号裁（见 Nas::docsUnitText 的注释：strict 与
    // ReadWritePaths 必须成对，240 以前只能退回 ProtectSystem=yes）。确认框里
    // 把版本号写出来：人看到的正文与真写的正文是同一份，版本是它的前提。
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

    // restart 单独一条：`enable --now` 对**已经在跑**的服务是空操作 —— 单元与配置
    // 是写进文件的，引擎是拷进 /usr/local/bin 的，服务进程还在用装之前那份。
    // 再点一次「安装并启动」（换端口、换壁纸、装了新引擎）表现是"计划跑完了、
    // 界面显示安装成功"，服务行为一点没变。restart 把这一条补上。
    Step rs;
    rs.program = "systemctl";
    rs.args = { "restart", QString::fromUtf8(Nas::kDocsUnitName) };
    rs.needsRoot = true;
    rs.describe = QString::fromUtf8("重启 %1（刚写进去的配置与拷过去的引擎要重启才生效；"
                                    "enable --now 对已在跑的服务不重启）")
                      .arg(QString::fromUtf8(Nas::kDocsUnitName));
    rs.destructive = false;
    steps.append(rs);

    // 放开端口排在服务起来之后、确认起来之前：端口这条是"人能不能连上"，
    // 服务那条是"服务在不在"。放起不来之后，起不来时脚本已经在端口之前停下，
    // 不会留下"端口开了、服务没有"这种更难解释的状态。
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

// 只停服务：单元与配置留着（重开网页不用重装，端口与目录都还在）。
// 这条不 disable —— "停一下"与"以后开机别自己起"是两件事，页面分开给按钮。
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
    dis.optional = true;   // 本来没启用/没在跑时不要因为它中断拆除（同镜像那条）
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

    // 收回端口放在最后：拆除的对象是这一格自己开的那一条规则（只删这一条）。
    // 端口是从配置里读出来的（页面在拆除前读），配置已经没了时端口是 0，
    // 不生成任何防火墙命令 —— 没有依据时不该猜一个端口去删。
    steps.append(firewallPlanSteps(port, fw, false));

    return bundlePrivRuns(steps, QString::fromUtf8("拆除网页文档服务"));
}

NasController::MirrorStatus
NasController::parseMirrorStatus(const QByteArray &json)
{
    MirrorStatus st;
    const QJsonDocument doc = QJsonDocument::fromJson(json, nullptr);
    if (!doc.isObject()) return st;          // parsed 保持 false：调用方据此说"读不出来"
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
        // 说清"没删"是默认行为，否则这句看起来像漏了功能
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
    // 扫一棵大树要真的遍历磁盘。这里同步等待，所以必须有超时：没有它，
    // 一次 NFS 卡住或几十万个文件就能把界面整个冻死。
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(1000);
        st.error = QString::fromUtf8("扫描副本超过 %1 秒，已中止（文件太多或磁盘正忙）")
                       .arg(timeoutMs / 1000);
        return st;
    }
    st = parseMirrorStatus(p.readAllStandardOutput());
    if (!st.parsed) {
        // 引擎在 JSON 之外把原因写在 stderr（比如副本目录还没建）
        const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        st.error = err.isEmpty()
            ? QString::fromUtf8("引擎退出码 %1，没有给出结果").arg(p.exitCode())
            : err.split('\n').first();
    }
    return st;
}

// 一键装 fuse3。条件已由调用方（Env::canInstallFuse）把过：apt 系 + apt 在
// + fusermount3 缺。这里只负责生成那条命令，不再重复判定 —— 判定和生成
// 分开放，按钮该不该出现的逻辑只有一处。
//
// 为什么 apt-get 前面用 pkexec 而不是 sudo：本工具其余需要 root 的步骤
// 都走 pkexec（图形化提权，与本 App 的 GUI 语境一致），这里保持一致，
// 不混用两套提权。
//
// 为什么固定 -y：这是"一键安装"，点了就是决定要装；但包名是写死的常量
// "fuse3"，不接受任何外部输入 —— 没有可注入的东西，才敢自动确认。
// 更新索引（apt-get update）不自动做：那会改整个系统的包状态、可能拉很久，
// 装不上时让用户自己按需跑，而不是替他动全局。
QVector<NasController::Step> NasController::planInstallFuse() const
{
    QVector<Step> steps;
    Step s;
    // 这一页的「一键安装」走的是 sudo + 程序自己的密码框（见 NasPage::onInstallAllDepsClicked）。
    // 这一条提权步跟它保持同一套：混用两种提权，用户在一页里会遇到两种密码框（或一种没有）。
    s.program    = privProgram(privPrefix(), "apt-get");
    s.args       = privArgs(privPrefix(), "apt-get", { "install", "-y", "fuse3" });
    s.describe   = QString::fromUtf8("安装 fuse3（提供 fusermount3，挂载 FUSE 文件系统需要）");
    // destructive=true：apt 会改系统包状态，确认框要按"改动系统"的级别提示。
    s.destructive = true;
    steps << s;
    return steps;
}

// ── 页顶「一键安装依赖的组件」───────────────────────────────
//
// 与 planInstallFuse 的分工：那条只处理「fuse 缺了」这一个点，走 pkexec；
// 这条管整页缺的依赖，走 sudo + 密码框，因为用户要的是一按到底、并且看得见
// 装的过程（pkexec 只给一个授权对话框，装包那几十行输出没有落点）。
//
// 为什么这里允许拼 shell 脚本，而本文件顶部写着"绝不拼 shell 字符串"：
// 脚本里出现的每一个 token 都来自 Nas::nasDepSpecs() 这张常量表或本函数自己
// 写的字面量，没有一个字来自输入框、文件名或设备名 —— 没有外部输入，就没有
// 注入口。为了让这句话不只是说说，生成前还会逐个包名过白名单，不合规矩就
// 整批作废（返回一个 valid()==false 的计划），而不是"清洗一下照跑"。
//
// 为什么 apt 要先 update：Debian/Ubuntu 的索引过期时 install 会直接
// "Unable to locate package"，那是这台机器上最常见的一次失败；这条链跑在
// set -e 下，update 失败就停，不会接着跑一条注定失败的 install。
// dnf 自己会在元数据过期时刷新，pacman 则**不**做 -Sy —— 部分刷新数据库是
// Arch 官方明确反对的做法（会造成部分升级），宁可让用户自己去刷新。
NasController::InstallPlan NasController::planInstallDeps(const Env &env) const
{
    InstallPlan p;
    p.pmName  = Nas::pkgManagerName(env.pkg);
    p.blocked = Nas::packagesUnavailable(env.pkg, env.missingDeps);
    p.packages = Nas::packagesToInstall(env.pkg, env.missingDeps);

    // mergerfs 在 dnf / pacman 系没有包，但源码自带 vendored libfuse，只要
    // g++/make/curl 就能编出一个静态二进制（见 build-mergerfs.sh 里那段说明）。
    // 所以这两家的"一键安装"不必摊手：把这一项从 blocked 里摘出来，改成编译步骤。
    const bool buildMerger = Nas::mergerfsSourceInstallable(env.pkg, env.missingDeps);
    if (buildMerger) {
        const QString lbl = Nas::dependencyLabels({ QStringLiteral("mergerfs") })
                                .value(0, QStringLiteral("mergerfs"));
        p.blocked.removeAll(lbl);
    }

    for (const QString &pkg : p.packages) {
        if (!Nas::isSafePackageName(pkg)) {
            // 表被改坏了。清空一切：宁可页面上报"生成失败"，
            // 也不把一个没审过的字符集交给 root。
            p.packages.clear();
            p.commands.clear();
            p.script.clear();
            return p;
        }
    }
    // 只有 mergerfs 可编、没有包可装的机器（openEuler 上很常见）也要生成脚本：
    // 这不是"没有可装的东西"，而是一条真能跑通的安装路径。
    if (p.packages.isEmpty() && !buildMerger) return p;

    // 展示行：「缺的东西 → 要装的包」，让人一眼看出这条命令补的是哪个洞
    for (const QString &bin : env.missingDeps) {
        const QStringList pkgs = Nas::packagesToInstall(env.pkg, { bin });
        const QString label = Nas::dependencyLabels({ bin }).value(0, bin);
        if (bin == QLatin1String("mergerfs") && buildMerger && pkgs.isEmpty())
            // 说清"编"而不是"装"：确认框里看到的是 make，用户才不会以为自己
            // 点错了按钮（这条命令不看包管理器）。
            p.rows << QString("%1 → 从源码编译（自带 libfuse，不需要 fuse3 开发头）")
                          .arg(label);
        else
            p.rows << (pkgs.isEmpty()
                           ? QString("%1 → 无包可装").arg(label)
                           : QString("%1 → %2").arg(label, pkgs.join(" ")));
    }

    QStringList lines;
    lines << QStringLiteral("set -e");   // 任一条失败就停，不带病继续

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
            // --needed：已装着的跳过，不重复下载也不重装，重复点这个按钮无害
            lines << QStringLiteral("pacman -S --noconfirm --needed ") + joined;
            p.commands << QStringLiteral("pacman -S --noconfirm --needed ") + joined;
            break;
        case Nas::Pkg::None:
            return p;   // 认不出包管理器，什么都不生成
        }
    }

    // 从源码编 mergerfs。这一段里出现的每个 token 都是本文件的字面量：POOL 是常量，
    // 版本号是那台机器上 curl 回来的目录列表里挑出来的最新一项 —— 没有输入框、没有
    // 文件名、没有设备名参与，注入口与上面包名那条同一个来源（没有外部输入）。
    //
    // 装到 /usr/local/bin：程序按「同目录 → ../lib → /usr/local/bin → /usr/bin →
    // PATH」找它，这是非 apt 系机器上程序能看见它的落点之一，而且 root 可写。
    // 编完立刻 --version 自检：确认产物真能跑，而不是"make 返回 0 就当成功"
    // （错架构、缺库这两种都在这里露馅）。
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
        lines << QStringLiteral("V=${TARBALL#mergerfs_}");   // 去掉前缀
        lines << QStringLiteral("V=${V%.orig.tar.gz}");      // 去掉后缀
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

// ── Jellyfin 一键安装 ────────────────────────────────────────
//
// 为什么是官方 tarball 而不是包管理器 —— 这条是实测出来的，不是偏好：
//   · openEuler 26.09 的源里没有 jellyfin（`dnf list --available 'jellyfin*'`
//     直接 No matching Packages，本机 2026-12-05 实测），连 .NET 运行时都没有
//     （`dnf list --available 'dotnet*'` 同样为空），"发行版包"这条路连依赖都凑不齐；
//   · Jellyfin 官方的 RHEL/Fedora dnf 仓库**已经撤掉**：repo.jellyfin.org 的
//     redhat 路径现在返回 410 Gone（实测）。Fedora 系改走 RPMFusion；
//   · apt 家有官方仓库，那是用户自己加源之后才有，页顶按钮不能假设它存在。
// tarball 是唯一各家都能落地的路径，且自带 .NET 运行时（88 MB 的 .xz，解出来
// 2843 个文件，里面**没有** ffmpeg —— 所以 ffmpeg 必须一起装，见依赖表那条）。
//
// 版本钉死（12.4 + stable 路径），不用 latest-stable：钉版本才谈得上"装的确认框
// 里写的那一个"。latest-stable 的 URL 里带版本号，上游一发新版这个字面量就 404，
// 用户看到的是一次没有原因的下载失败。
//
// SELinux 那几步是实测出来的，不是装饰。本机 Enforcing 下服务直接 ABRT，根因写在
// audit.log 里：/etc/jellyfin 与 /var/cache/jellyfin 的默认标签是 etc_t / var_t，
// 服务进程在 init_t 域写不了它们；.NET 还会在 /tmp 建 clr-debug-pipe（tmp_t 的
// fifo），init_t 也建不了 —— 所以单元里带 Environment=DOTNET_EnableDiagnostics=0。
// 解法：三个可写目录打 init_var_lib_t（systemd 服务默认可写的那类），可执行目录
// 打 bin_t，再 restorecon。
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

    // 这条链自己的前提。缺了就在装之前停下，并说清"页顶那个按钮能装" ——
    // 不要跑到 curl 那一步才报一个读者看不懂的退出码。
    lines << QStringLiteral("command -v curl >/dev/null || { echo '缺 curl：用页顶的「一键安装依赖」装上，再点这个按钮'; exit 1; }");
    lines << QStringLiteral("command -v xz   >/dev/null || { echo '缺 xz：同上（tarball 完整性校验要用）'; exit 1; }");

    // ffmpeg：包名来自 Nas::nasDepSpecs 那张表，不在这里写死（与页顶按钮同源）。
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

    // 1) 下载 + 完整性校验 + 解包。解出来的东西必须真在，后面才敢 mv ——
    //    tarball 结构变了就在这一步停，不会写出半套安装。
    lines << QStringLiteral("mkdir -p ") + kTmp;
    lines << QStringLiteral("cd ") + kTmp;
    lines << QStringLiteral("curl -fsSL -o jellyfin.tar.xz ") + kUrl;
    lines << QStringLiteral("xz -t jellyfin.tar.xz");
    lines << QStringLiteral("tar -xf jellyfin.tar.xz");
    lines << QStringLiteral("test -x jellyfin/jellyfin || { echo 'tarball 里没有可执行文件 jellyfin/jellyfin（结构变了？）'; exit 1; }");
    lines << QStringLiteral("test -d jellyfin/jellyfin-web || { echo 'tarball 里没有 jellyfin-web'; exit 1; }");

    // 2) 落位。旧目录**改名留着**，不是删掉：这一条是"装"，不是"覆盖"，出问题时
    //    得有一处能回退的东西（本机重装前也是这么处理的）。
    lines << QStringLiteral("if [ -d /usr/lib64/jellyfin ]; then mv /usr/lib64/jellyfin \"/usr/lib64/jellyfin.bak.$(date +%Y%m%d)\"; fi");
    lines << QStringLiteral("mv jellyfin /usr/lib64/jellyfin");
    lines << QStringLiteral("if [ -d /usr/share/jellyfin-web ]; then mv /usr/share/jellyfin-web \"/usr/share/jellyfin-web.bak.$(date +%Y%m%d)\"; fi");
    lines << QStringLiteral("mv /usr/lib64/jellyfin/jellyfin-web /usr/share/jellyfin-web");
    lines << QStringLiteral("ln -sfn /usr/share/jellyfin-web /usr/lib64/jellyfin/jellyfin-web");
    lines << QStringLiteral("chown -R root:root /usr/lib64/jellyfin /usr/share/jellyfin-web");
    lines << QStringLiteral("chmod -R a+rX /usr/lib64/jellyfin /usr/share/jellyfin-web");
    lines << QStringLiteral("chmod 755 /usr/lib64/jellyfin/jellyfin");

    // 3) 用户与目录。-r 是系统用户（没有登录能力），可写目录 750：媒体数据是
    //    用户的东西，不该让整机读得到。
    lines << QStringLiteral("id -u jellyfin >/dev/null 2>&1 || useradd -r -s /sbin/nologin -d /var/lib/jellyfin -c 'Jellyfin Media Server' jellyfin");
    lines << QStringLiteral("mkdir -p /var/lib/jellyfin /var/cache/jellyfin /var/log/jellyfin /etc/jellyfin");
    lines << QStringLiteral("chown -R jellyfin:jellyfin /var/lib/jellyfin /var/cache/jellyfin /var/log/jellyfin /etc/jellyfin");
    lines << QStringLiteral("chmod 750 /var/lib/jellyfin /etc/jellyfin");

    // 媒体库目录：页面算出来的那个（jellyfinMediaPath），这里建出来并给 jellyfin。
    // 白名单外的一律不进脚本（见 safeMediaPath）；被拒时页面上要说"这一条没生成"，
    // 不能点下去没反应。目录是 750 jellyfin: 数据在用户自己的挂载点上，不该整机读得到。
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

    // 4) SELinux —— 只在 Enforcing 时做。semanage 不在时让 restorecon 继续跑，
    //    最后那条 is-active 会诚实失败，不会留下"报告成功、服务起不来"这种假象。
    if (env.selinuxEnforcing) {
        lines << QStringLiteral("if command -v semanage >/dev/null; then");
        lines << QStringLiteral("  for d in /etc/jellyfin /var/cache/jellyfin /var/log/jellyfin; do semanage fcontext -a -t init_var_lib_t \"$d(/.*)?\" || true; done");
        lines << QStringLiteral("  semanage fcontext -a -t bin_t '/usr/lib64/jellyfin(/.*)?' || true");
        lines << QStringLiteral("else echo '注意：没有 semanage（policycoreutils），SELinux 标签没改，服务可能起不来'; fi");
        lines << QStringLiteral("restorecon -R /usr/lib64/jellyfin /usr/share/jellyfin-web /etc/jellyfin /var/cache/jellyfin /var/log/jellyfin || true");
        if (safeMediaPath(media))
            lines << QStringLiteral("restorecon -R ") + media + QStringLiteral(" || true");
    }

    // 5) 单元。正文每个 token 都是本文件的字面量，heredoc 的分隔符用引号包住 ——
    //    正文里的 $ 与 ` 原样进文件，不做展开（与 bundlePrivSteps 同一手法）。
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

    // 6) 装依赖、起服务、**验**。最后两条是这一格最要紧的：没有它们，"安装成功"
    //    就只是退出码 0。curl 真打一次本机 8096，才算在服务而不是"进程起来了"。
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
    if (env.jellyfinUnit.isEmpty()) return steps;   // 没有单元文件，起停没有对象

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

// jellyfin 用户能不能读到某个媒体目录。
//
// 为什么非要"以 jellyfin 的身份问内核"：本机上卷 3 的媒体文件是 660 cody cody。
// jellyfin 是系统用户，不在 cody 组就读不到 —— 把属主和权限模式摆出来也推不出
// 结论，因为 jellyfin 属于哪些组不是从模式能算的。界面上"看着能读"而 Jellyfin
// 建库扫不出东西，是这一格最难查的那种坑。
//
// 路径先进白名单（safeMediaPath），所以它嵌进脚本里的双引号串是安全的：白名单
// 里根本没有 " $ ` \ ; ( ) 这些能改写命令的字符。
QVector<NasController::Step>
NasController::planJellyfinReadCheck(const QString &path, const Env &env) const
{
    QVector<Step> steps;
    if (!safeMediaPath(path)) return steps;
    if (env.jellyfinBinary.isEmpty()) return steps;  // 没装 jellyfin，问谁读得到没有意义

    const QString script = QStringLiteral("set -e\n")
        // 目录还不存在时先说这件事：ls -ld 会失败、set -e 会把整条链打断，
        // 界面收到的就是"检查没跑完"—— 而真相是"这一条路径还没建"（建它是
        // 安装那一步的事）。这条必须能被区分出来，不能都算"没跑完"。
        + QStringLiteral("if [ ! -d ") + path + QStringLiteral(" ]; then echo MISSING; exit 0; fi\n")
        // 先把属主与权限摆出来：答"读不到"时，这一行就是读者要看的原因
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
