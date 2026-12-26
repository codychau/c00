#include "nasmodel.h"
#include <QByteArray>
#include <pwd.h>
#include <unistd.h>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QStringList>
#include <QSet>
#include <QHash>
#include <QPair>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QRegularExpression>
#include <sys/xattr.h>
namespace Nas {
// lsblk 的 SIZE 是字符串（如 "1.8T"）还是字节数取决于版本与参数， 这里统一按"字节数字符串"解析；用 lsblk 时务必带 -b 强制字节。
static qint64 toBytes(const QJsonValue &v)
{
    if (v.isDouble()) return qint64(v.toDouble());
    const QString s = v.toString();
    if (s.isEmpty()) return 0;
    bool ok = false;
    const qint64 n = s.toLongLong(&ok);
    return ok ? n : 0;
}
static Block toBlock(const QJsonObject &o)
{
    Block b;
    b.name       = o.value("name").toString();
    b.type       = o.value("type").toString();
    b.fstype     = o.value("fstype").toString();
    b.mountpoint = o.value("mountpoint").toString();
    b.label      = o.value("label").toString();
    b.uuid       = o.value("uuid").toString();
    b.size       = toBytes(o.value("size"));
    b.path = b.name.startsWith("/") ? b.name : ("/dev/" + b.name);
    const QJsonArray kids = o.value("children").toArray();
    for (const QJsonValue &k : kids)
        b.children.append(toBlock(k.toObject()));
    return b;
}
QVector<Block> parseLsblk(const QByteArray &json)
{
    QVector<Block> out;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return out;
    const QJsonArray devs = doc.object().value("blockdevices").toArray();
    for (const QJsonValue &d : devs)
        out.append(toBlock(d.toObject()));
    return out;
}
QVector<Block> flatten(const QVector<Block> &tree)
{
    QVector<Block> out;
    for (const Block &b : tree) {
        const QVector<Block> kids = b.children;
        out.append(b);
        out += flatten(kids);
    }
    return out;
}
// nvme0n1p2 -> nvme0n1；mmcblk0p1 -> mmcblk0；sda2 -> sda；vda1 -> vda 规则。
QString parentDiskOf(const QString &name)
{
    if (name.isEmpty()) return name;
    if (name.startsWith("nvme") || name.startsWith("mmcblk")
        || name.startsWith("loop") || name.contains("np")) {
        const int k = name.lastIndexOf('p');
        if (k > 0 && name.at(k + 1).isDigit())
            return name.left(k);
        return name;
    }
    int end = name.size();
    while (end > 0 && name.at(end - 1).isDigit()) --end;
    return end > 0 ? name.left(end) : name;
}
// 只认 /proc/mounts 里挂成 /、/boot、/boot/efi 的设备，把这些设备的 **整块盘**也算进去：选系统盘上任何一个分区都危险。
QVector<QString> systemDiskNames(const QString &procMounts)
{
    static const QStringList critical = { "/", "/boot", "/boot/efi", "/home" };
    QSet<QString> parts;
    for (const QString &line : procMounts.split('\n')) {
        const QStringList f = line.split(' ');
        if (f.size() < 2) continue;
        const QString dev = f[0], mnt = f[1];
        if (!critical.contains(mnt)) continue;
        if (!dev.startsWith("/dev/")) continue;
        parts.insert(dev.section('/', 2));
    }
    QSet<QString> disks;
    for (const QString &p : parts)
        disks.insert(parentDiskOf(p));
    QVector<QString> out;
    for (const QString &d : disks) out << d;
    return out;
}
static bool looksLikeRaidMember(const QString &fstype)
{
    static const QStringList sigs = {
        "linux_raid_member", "isw_raid_member", "romise_raid_member",
        "hpfs_raid_member", "ddf_raid_member", "LVM2_member",
        "crypto_LUKS", "zfs_member", "btrfs",
    };
    return sigs.contains(fstype);
}
static constexpr qint64 kMinBytes = 2LL * 1024 * 1024 * 1024;
// 进程本身就是 root（euid==0）时，系统盘 / 已挂载分区那两条硬锁放开成 「可选、但强制二次确认」：这些锁是给 pkexec 起来的普通用户挡误删的。
static bool runningAsRoot() { return ::geteuid() == 0; }
// 该引擎是否要求分区**已有可写的文件系统**。mdadm 直接拿分区当成员（会抹掉上面的文件系统），所以"已挂载"是障碍、 "空分区"正合适。
static bool needsExistingFileSystem(Engine e) { return e != Engine::Mdadm; }
Verdict judge(const Block &b, const QVector<QString> &systemDisks, Engine engine)
{
    Verdict v;
    if (b.type == "loop" || b.type == "rom") {
        v.risk = Risk::LoopOrRom;
        v.reason = "回环设备或光驱，不是真实磁盘";
        v.selectable = false;
        return v;
    }
    if (b.type == "disk") {
        v.risk = Risk::WholeDisk;
        v.reason = "整块磁盘，请展开选择它下面的分区";
        v.selectable = false;
        return v;
    }
    const QString parent = parentDiskOf(b.name);
    if (systemDisks.contains(parent)) {
        v.risk = Risk::FileSystemRoot;
        const bool isCriticalPart = (b.mountpoint == "/"
                                     || b.mountpoint == "/boot"
                                     || b.mountpoint == "/boot/efi"
                                     || b.mountpoint == "/home"
                                     || b.mountpoint.startsWith("/home/"));
        if (runningAsRoot()) {
            v.selectable = true;
            v.needsConfirm = true;
            v.reason = QString("所在磁盘 %1 承载系统/用户分区，root 下可选").arg(parent);
            v.confirmText = QString("%1 所在磁盘 %2 承载系统或用户分区（/、/boot、/home），"
                                    "加入 RAID 会**破坏相关分区**。确认要动它？")
                                .arg(b.name, parent);
            return v;
        }
        if (isCriticalPart) {
            v.selectable = false;
            v.reason = QString("%1 就是系统/家目录挂载点（%2），抹了它系统起不来").arg(b.name, b.mountpoint);
            return v;
        }
        const QString user = currentUserName();
        const QString owner = (!b.mountpoint.isEmpty()) ? QFileInfo(b.mountpoint).owner() : QString();
        if (!user.isEmpty() && !b.mountpoint.isEmpty() && owner == user) {
            v.selectable = true;
            v.needsConfirm = true;
            v.reason = QString("所在磁盘 %1 承载系统分区；本分区挂在 %2、属主是你").arg(parent, b.mountpoint);
            v.confirmText = QString("%1 挂在 %2、属主是当前用户 %3，加入 RAID 会**抹掉该分区上的数据**。"
                                    "确认要动它？").arg(b.name, b.mountpoint, user);
            return v;
        }
        v.selectable = false;
        v.reason = QString("所在磁盘 %1 承载系统或用户分区，不可动").arg(parent);
        return v;
    }
    if (b.type != "part") {
        v.risk = Risk::WholeDisk;
        v.reason = QString("类型为 %1，只支持分区").arg(b.type);
        v.selectable = false;
        return v;
    }
    if (!b.mountpoint.isEmpty()) {
        if (needsExistingFileSystem(engine)) {
            if (b.fstype.isEmpty()) {
                v.risk = Risk::HasFilesystem;
                v.reason = "已挂载但文件系统类型未知，无法确认能否放文件";
                v.selectable = false;
                return v;
            }
            v.risk = Risk::Safe;
            return v;
        }
        v.risk = Risk::Mounted;
        v.reason = QString("已挂载在 %1；mdadm 会抹掉该分区，先卸载").arg(b.mountpoint);
        if (runningAsRoot()) {
            v.selectable = true;
            v.needsConfirm = true;
            v.confirmText = QString("%1 已挂载在 %2（属主 %3），加入 RAID 会先卸载并"
                                    "**抹掉该分区上的文件系统**。确认要动它？")
                                .arg(b.name, b.mountpoint, Nas::currentUserName());
            return v;
        }
        v.selectable = false;
        return v;
    }
    if (b.fstype == "swap") {
        v.risk = Risk::Swap;
        v.reason = "swap 分区";
        v.selectable = false;
        return v;
    }
    if (b.size > 0 && b.size < kMinBytes) {
        v.risk = Risk::TooSmall;
        v.reason = QString("容量 %1，小于 2 GiB").arg(humanSize(b.size));
        v.selectable = false;
        return v;
    }
    if (looksLikeRaidMember(b.fstype)) {
        v.risk = Risk::ExistingRaid;
        v.reason = QString("已是 %1 成员，抹掉会连带破坏其阵列").arg(b.fstype);
        v.selectable = false;
        return v;
    }
    if (!b.fstype.isEmpty()) {
        v.risk = Risk::HasFilesystem;
        v.reason = QString("含 %1 文件系统").arg(b.fstype);
        v.selectable = true;
        v.needsConfirm = true;
        v.confirmText = QString("%1 上有 %2 文件系统（UUID %3），"
                                "加入 RAID 会**全部销毁**其内容。").arg(b.name, b.fstype,
                                b.uuid.isEmpty() ? "无" : b.uuid);
        return v;
    }
    if (needsExistingFileSystem(engine)) {
        v.risk = Risk::HasFilesystem;
        v.reason = (engine == Engine::MirrorRs)
                     ? "没有文件系统，自研镜像无法在其上建副本目录"
                     : "没有文件系统，自研引擎无法在其上建 backing 文件";
        v.selectable = false;
        return v;
    }
    v.risk = Risk::Safe;
    return v;
}
// RAID0 的可用容量是 **最小成员 × 成员数**，不是各成员之和。
static QVector<QString> devicesOf(const Plan &plan)
{
    QVector<QString> v;
    v.reserve(plan.members.size());
    for (const Member &m : plan.members) v << m.device;
    return v;
}
ArrayInfo evaluateArray(const Plan &plan)
{
    ArrayInfo info;
    info.members = plan.members.size();
    if (info.members == 0) {
        info.health = ArrayHealth::Empty;
        info.note = "还没有成员，拖动接线到 RAID 卡口加入阵列。";
        return info;
    }
    qint64 minCap = -1;
    for (const Member &m : plan.members) {
        if (m.capacity <= 0) {
            info.health = ArrayHealth::CapacityLow;
            info.note = "有成员容量未知，先刷新分区列表。";
            info.members = info.members;
            return info;
        }
        info.totalRaw += m.capacity;
        if (minCap < 0 || m.capacity < minCap) minCap = m.capacity;
    }
    if (plan.engine == Engine::MergerFs) {
        info.usable = info.totalRaw;
        info.wasted = 0;
        const QString memberWarn = mergerMembersWarning(devicesOf(plan));
        if (!memberWarn.isEmpty()) {
            info.health = ArrayHealth::Single;
            info.note = memberWarn;
            return info;
        }
        info.health = ArrayHealth::Ok;
        info.note = QString("mergerfs：可用 %1（各分区空闲之和），策略 %2。"
                            "一个文件整个落在一个分区上 —— 没有条带；"
                            "坏一块盘丢的是它上面的文件，不是整卷。")
                        .arg(humanSize(info.usable), mergerPolicyLabel(plan.mergerPolicy));
        return info;
    }
    if (info.members == 1) {
        info.health = ArrayHealth::Single;
        info.usable = minCap;
        info.note = "只有一个成员，等同直连单盘，没有条带加速。";
        return info;
    }
    if (plan.engine == Engine::MirrorRs) {
        info.usable = minCap;
        info.wasted = info.totalRaw - minCap;
        const QString memberWarn = mirrorMembersWarning(devicesOf(plan));
        if (!memberWarn.isEmpty()) {
            info.health = ArrayHealth::Single;
            info.note = memberWarn;
            return info;
        }
        info.health = ArrayHealth::Ok;
        info.note = QString("镜像：可用 %1，另有 %2 作为副本（不计容量）。写满 %1 就真满了。")
                        .arg(humanSize(info.usable), humanSize(minCap));
        return info;
    }
    info.usable = minCap * info.members;
    info.wasted = info.totalRaw - info.usable;
    if (info.wasted > 0) {
        info.health = ArrayHealth::Uneven;
        info.note = QString("各分区容量不等，按最小的 %1 计，"
                            "多出的 %2 用不上（合计 %3，实际可用 %4）。")
                        .arg(humanSize(minCap), humanSize(info.wasted),
                             humanSize(info.totalRaw), humanSize(info.usable));
    } else {
        info.health = ArrayHealth::Ok;
        info.note = QString("%1 路条带，可用 %2。")
                        .arg(info.members).arg(humanSize(info.usable));
    }
    return info;
}
QString mirrorDirPath(const QString &mountpoint, const QString &volumeName)
{
    if (mountpoint.isEmpty() || volumeName.isEmpty()) return QString();
    if (!mountpoint.startsWith('/')) return QString();
    QString n = volumeName;
    n.replace(QRegularExpression("[^A-Za-z0-9._-]"), "_");
    n = n.remove(QRegularExpression("^[._-]+"));
    if (n.isEmpty()) return QString();
    const QString base = QDir::cleanPath(mountpoint);
    if (base == "/" || base == "/mnt" || base == "/media") return QString();
    return base + "/" + n + ".nas-mirror";
}
QString mirrorUnitName(const QString &volumeName)
{
    QString n = volumeName;
    n.replace(QRegularExpression("[^A-Za-z0-9._-]"), "_");
    n = n.remove(QRegularExpression("^[._-]+"));
    if (n.isEmpty()) return QString();
    return "nasrs-mirror-" + n;
}
QString mirrorUnitPath(const QString &volumeName)
{
    const QString u = mirrorUnitName(volumeName);
    return u.isEmpty() ? QString() : "/etc/systemd/system/" + u + ".service";
}
QString mirrorUnitText(const QString &volumeName, const QString &primaryDir,
                       const QString &secondaryDir, const QString &nasrsPath,
                       int intervalSec)
{
    const QString unit = mirrorUnitName(volumeName);
    if (unit.isEmpty() || primaryDir.isEmpty() || secondaryDir.isEmpty() || nasrsPath.isEmpty())
        return QString();
    if (intervalSec <= 0) intervalSec = 300;
    QString s;
    s += "[Unit]\n";
    s += "Description=nasrs 镜像常驻同步 " + volumeName
         + "（server-toolbox 生成，手改会在下次生成时被覆盖）\n";
    s += "After=local-fs.target\n";
    s += "RequiresMountsFor=" + primaryDir + " " + secondaryDir + "\n";
    s += "StartLimitIntervalSec=0\n";
    s += "\n[Service]\n";
    s += "Type=simple\n";
    s += "User=root\n";
    s += "Nice=10\n";
    s += "IOSchedulingClass=best-effort\n";
    s += "Restart=always\n";
    s += "RestartSec=10\n";
    s += "TimeoutStopSec=30\n";
    s += "SyslogIdentifier=" + unit + "\n";
    s += "ExecStart=" + nasrsPath + " mirror --primary " + primaryDir
         + " --secondary " + secondaryDir + " --watch --interval "
         + QString::number(intervalSec) + " --preserve --volume " + volumeName + "\n";
    s += "\n[Install]\n";
    s += "WantedBy=multi-user.target\n";
    return s;
}
QString validateMirrorDir(const QString &path)
{
    if (path.isEmpty()) return QString::fromUtf8("镜像目录不能为空");
    if (!path.startsWith('/')) return QString::fromUtf8("镜像目录必须是绝对路径");
    const QString clean = QDir::cleanPath(path);
    if (clean != path)
        return QString::fromUtf8("镜像目录要写成规范路径（不要含 .. 或 //）：") + clean;
    const QStringList parts = clean.mid(1).split('/', Qt::SkipEmptyParts);
    if (parts.size() < 2)
        return QString::fromUtf8("镜像目录要在挂载点之下，例如 /mnt/d1/nas.nas-mirror");
    static const QRegularExpression ok("^[A-Za-z0-9][A-Za-z0-9._-]*$");
    for (const QString &p : parts)
        if (!ok.match(p).hasMatch())
            return QString::fromUtf8("目录名只能用字母、数字、点、下划线、短横，且以字母数字开头：") + p;
    static const QSet<QString> deny = {
        "bin", "boot", "dev", "etc", "lib", "lib32", "lib64",
        "proc", "root", "run", "sbin", "srv", "sys", "usr", "var"
    };
    if (deny.contains(parts.first()))
        return QString::fromUtf8("镜像目录不能在系统目录 %1 下面").arg(parts.first());
    return QString();
}
QString mirrorDirConflict(const QString &path, const QStringList &mountPoints)
{
    const QString clean = QDir::cleanPath(path);
    for (const QString &m : mountPoints) {
        const QString mm = QDir::cleanPath(m);
        if (mm.isEmpty()) continue;
        if (clean == mm)
            return QString::fromUtf8(
                "镜像目录正好等于挂载点 %1：那意味着镜像对象是整个分区，"
                "而删除多余文件那一步会把该分区上原有的内容全部删掉。"
                "请在它下面再指一层子目录。").arg(mm);
    }
    return QString();
}
// 父盘计算只写一份：镜像与 mergerfs 的"同盘"是**同一条判据**，只是话要说两遍。
static QSet<QString> parentDisksOf(const QVector<QString> &devicePaths, bool *incomplete)
{
    QSet<QString> parents;
    *incomplete = false;
    for (const QString &p : devicePaths) {
        const QString name = p.section('/', -1);
        if (name.isEmpty()) { *incomplete = true; return parents; }
        parents.insert(parentDiskOf(name));
    }
    return parents;
}
// 判据与文案只写一份：两个 API（issue / warning）都从这里出来，且**文案在这里 就格式化好**。
static QPair<MembersIssue, QString> mirrorMembersCheck(const QVector<QString> &devicePaths)
{
    if (devicePaths.size() != kMirrorMembers)
        return { MembersIssue::Count,
                 QString::fromUtf8("镜像阵列要正好 %1 个成员（一主一备），当前 %2 个。")
                     .arg(kMirrorMembers).arg(devicePaths.size()) };
    bool incomplete = false;
    const QSet<QString> parents = parentDisksOf(devicePaths, &incomplete);
    if (incomplete)
        return { MembersIssue::Count,
                 QString::fromUtf8("成员设备名不完整：%1").arg(devicePaths.first()) };
    if (parents.size() == 1)
        return { MembersIssue::SameDisk,
                 QString::fromUtf8("两个分区都在 %1 上：这块盘一坏，两份副本一起没 —— "
                                   "那等于没有镜像。要就用也行（同一块盘上的备份目录，"
                                   "防误删有用、防坏盘没用），点右边的「知道了」就放行。")
                     .arg(*parents.constBegin()) };
    return { MembersIssue::None, QString() };
}
static QPair<MembersIssue, QString> mergerMembersCheck(const QVector<QString> &devicePaths)
{
    if (devicePaths.size() < kMergerMinMembers)
        return { MembersIssue::Count,
                 QString::fromUtf8("mergerfs 要至少 %1 个分区才有意义（1 个就是直连单盘，"
                                   "没有合并这件事），当前 %2 个。")
                     .arg(kMergerMinMembers).arg(devicePaths.size()) };
    bool incomplete = false;
    const QSet<QString> parents = parentDisksOf(devicePaths, &incomplete);
    if (incomplete)
        return { MembersIssue::Count,
                 QString::fromUtf8("成员设备名不完整：%1").arg(devicePaths.first()) };
    if (parents.size() == 1)
        return { MembersIssue::SameDisk,
                 QString::fromUtf8("%1 个分区都在 %2 上：mergerfs 摊写落在同一块盘上，"
                                   "没有加速（只有一个设备在转），坏盘时这些分区上的文件"
                                   "一起没。要就用也行（同一块盘上的一个大目录），"
                                   "点右边的「知道了」就放行。")
                     .arg(devicePaths.size()).arg(*parents.constBegin()) };
    return { MembersIssue::None, QString() };
}
MembersIssue mirrorMembersIssue(const QVector<QString> &devicePaths)
{
    return mirrorMembersCheck(devicePaths).first;
}
QString mirrorMembersWarning(const QVector<QString> &devicePaths)
{
    return mirrorMembersCheck(devicePaths).second;
}
MembersIssue mergerMembersIssue(const QVector<QString> &devicePaths)
{
    return mergerMembersCheck(devicePaths).first;
}
QString mergerMembersWarning(const QVector<QString> &devicePaths)
{
    return mergerMembersCheck(devicePaths).second;
}
// 只给三条，每条都**在真机上试过**： mfs 最空闲优先（默认） ff 第一块盘优先（"first found"）：新文件总落第一支。
QString mergerPolicyOption(MergerPolicy p)
{
    switch (p) {
        case MergerPolicy::Mfs: return "mfs";
        case MergerPolicy::Ff:  return "ff";
        case MergerPolicy::Lfs: return "lfs";
    }
    return "mfs";
}
QString mergerPolicyLabel(MergerPolicy p)
{
    switch (p) {
        case MergerPolicy::Mfs: return QString::fromUtf8("最空闲优先（mfs）");
        case MergerPolicy::Ff:  return QString::fromUtf8("顺序填满（ff）");
        case MergerPolicy::Lfs: return QString::fromUtf8("最紧优先（lfs）");
    }
    return QString::fromUtf8("最空闲优先（mfs）");
}
// 策略的后果必须写在选它的那一刻，不能写进 tooltip：这里选错的代价是"我以为 数据撒在几块盘上，其实全在第一块盘上"，那要当场看见。
QString mergerPolicyNote(MergerPolicy p)
{
    switch (p) {
        case MergerPolicy::Ff:
            return QString::fromUtf8("顺序填满：新文件总落在第一个分区，写满了才轮到下一个。"
                                     "账最好算，但第一块盘承担了全部写入 —— 它坏掉丢得最多。"
                                     "一个文件整个落在一个分区上，mergerfs 没有条带。");
        case MergerPolicy::Lfs:
            return QString::fromUtf8("最紧优先：新文件写到当前最紧的分区，把空的留给后来的"
                                     "大文件。少用。一个文件整个落在一个分区上，没有条带。");
        case MergerPolicy::Mfs:
            return QString::fromUtf8("最空闲优先：新文件写到当前最空的分区，各盘使用率均衡。"
                                     "一个文件整个落在一个分区上 —— mergerfs 没有条带，"
                                     "坏一块盘丢的是它上面的文件，不是整卷。");
    }
    return QString();
}
static const QStringList kSystemDirs = {
    QStringLiteral("/bin"),  QStringLiteral("/boot"), QStringLiteral("/dev"),
    QStringLiteral("/etc"),  QStringLiteral("/home"), QStringLiteral("/lib"),
    QStringLiteral("/lib64"), QStringLiteral("/proc"), QStringLiteral("/root"),
    QStringLiteral("/run"),  QStringLiteral("/sbin"), QStringLiteral("/srv"),
    QStringLiteral("/sys"),  QStringLiteral("/tmp"),  QStringLiteral("/usr"),
    QStringLiteral("/var"),
};
QString validateMergerSource(const QString &path)
{
    if (path.isEmpty())
        return QString::fromUtf8("source 不能为空：分区没挂载就没有 source");
    if (!path.startsWith('/'))
        return QString::fromUtf8("source 必须是绝对路径");
    if (QDir::cleanPath(path) != path)
        return QString::fromUtf8("source 路径要规范（不要有 // 或 ./）");
    if (path == "/" || path == "/mnt" || path == "/media")
        return QString::fromUtf8("source 不能是 /、/mnt 或 /media 本身 —— 那是整层挂载树，"
                                 "不是某个分区。请在它下面指一层目录。");
    if (path.contains(':'))
        return QString::fromUtf8("source 路径不能含冒号：mergerfs 用冒号分隔 source，"
                                 "含冒号会被解析成两个 source。");
    if (kSystemDirs.contains(path))
        return QString::fromUtf8("%1 是系统目录，不能当 source —— 并进来等于把系统树"
                                 "摊进合并目录，写进去的东西落在根盘上。").arg(path);
    return QString();
}
QString mergerSourcesConflict(const QVector<QString> &paths)
{
    QSet<QString> seen;
    for (const QString &p : paths) {
        if (seen.contains(p))
            return QString::fromUtf8("同一个目录出现两次（%1）：mergerfs 会把同一份数据当两支 source，"
                                     "容量算两遍，删除动作也会作用到不该作用的那一层。").arg(p);
        seen.insert(p);
    }
    for (const QString &outer : paths)
        for (const QString &inner : paths)
            if (inner != outer && inner.startsWith(outer + "/"))
                return QString::fromUtf8("%1 在 %2 里面：嵌套的 source 会让同一份数据被算两次容量。")
                        .arg(inner, outer);
    return QString();
}
// argv 的那条拼装，③ 挂载与重挂共用。
QStringList mergerfsArgsForOption(const QVector<QString> &sources, const QString &mountPoint,
                                  const QString &policyOption)
{
    QStringList args;
    // minfreespace 用 mergerfs 自己的默认值（4G）：mfs 类策略在一个分区接近写满时 不该再把新文件塞进去，这条阈值是策略的一部分，不是可调参数。
    args << "-o" << QString("category.create=%1,minfreespace=4G,allow_other").arg(policyOption);
    QStringList srcs;
    for (const QString &s : sources) srcs << s;
    args << srcs.join(':');
    args << mountPoint;
    return args;
}
QStringList mergerfsArgs(const QVector<QString> &sources, const QString &mountPoint,
                         MergerPolicy p)
{
    return mergerfsArgsForOption(sources, mountPoint, mergerPolicyOption(p));
}
QString safeMergerPolicyOption(const QString &opt)
{
    const QString o = opt.trimmed().toLower();
    if (o.isEmpty()) return QStringLiteral("mfs");
    // mergerfs 认的 category.create 值全是小写字母（mfs/ff/lfs/ep/epff/lru/tfu/xf…）。
    static const QRegularExpression letters("^[a-z]{1,12}$");
    if (!letters.match(o).hasMatch()) return QString();
    return o;
}
QVector<ExistingArray> parseMdstat(const QString &text)
{
    QVector<ExistingArray> out;
    const QStringList lines = text.split('\n');
    for (const QString &line : lines) {
        const int colon = line.indexOf(':');
        if (colon <= 2) continue;
        const QString head = line.left(colon).trimmed();
        if (!head.startsWith("md")) continue;
        bool numOk = false;
        head.mid(2).toInt(&numOk);
        if (!numOk) continue;
        QStringList members;
        QString raid;
        const QStringList tok = line.mid(colon + 1).split(' ', Qt::SkipEmptyParts);
        for (const QString &raw : tok) {
            const int br = raw.indexOf('[');
            const QString base = br > 0 ? raw.left(br) : raw;
            if (base.isEmpty() || !base.at(0).isLetterOrNumber()) continue;
            if (base == "active" || base == "inactive" || base == "auto-read-only")
                continue;
            if (base.startsWith("raid") || base == "linear" || base == "multipath"
                || base == "container") {
                raid = base;
                continue;
            }
            if (br <= 0) continue;
            if (base.contains('=')) continue;
            members << "/dev/" + base;
        }
        if (members.isEmpty()) continue;
        ExistingArray a;
        a.engine = Engine::Mdadm;
        a.name = "/dev/" + head;
        a.members = members;
        a.note = QString("mdadm %1 · %2").arg(raid.isEmpty() ? "RAID" : raid.toUpper(),
                                              a.name);
        out << a;
    }
    return out;
}
bool mergerfsCmdlineSources(const QStringList &argv, QStringList *sources,
                            QString *mountPoint)
{
    if (argv.isEmpty()) return false;
    if (QFileInfo(argv.first()).fileName() != "mergerfs") return false;
    QStringList positional;
    for (int i = 1; i < argv.size(); ++i) {
        const QString a = argv.at(i);
        if (a == "-o" || a == "--options") { ++i; continue; }
        if (a.startsWith("-o")) continue;
        if (a == "--") continue;
        if (a.startsWith('-')) continue;
        positional << a;
    }
    if (positional.size() < 2) return false;
    const QStringList srcs = positional.at(0).split(':');
    if (srcs.size() < 1) return false;
    for (const QString &s : srcs)
        if (!s.startsWith('/')) return false;
    if (sources) *sources = srcs;
    if (mountPoint) *mountPoint = positional.at(1);
    return true;
}
// 这里刻意**不**做"把挂载表里的相对形状还原成挂载点"。
QStringList mergerfsMountPoints(const QString &mountsText)
{
    QStringList out;
    for (const QString &line : mountsText.split('\n')) {
        const QStringList parts = line.simplified().split(' ', Qt::SkipEmptyParts);
        if (parts.size() < 3) continue;
        const QString dev  = parts.at(0);
        const QString mp   = parts.at(1);
        const QString type = parts.at(2);
        const bool isMerger = type == QLatin1String("fuse.mergerfs")
                           || type == QLatin1String("mergerfs")
                           || type.startsWith(QLatin1String("mergerfs#"))
                           || type.startsWith(QLatin1String("fuse#mergerfs"))
                           || dev.startsWith(QLatin1String("mergerfs#"));
        if (!isMerger) continue;
        QString clean = mp;
        clean.replace("\\040", " ");
        clean = QDir::cleanPath(clean);
        if (clean.isEmpty() || clean == QLatin1String("/")) continue;
        if (!out.contains(clean)) out << clean;
    }
    return out;
}
QStringList mergerfsXattrSources(const QString &mountPoint, QString *policyOption)
{
    QStringList out;
    const QByteArray pseudo = QFile::encodeName(QDir(mountPoint).filePath(QStringLiteral(".mergerfs")));
    auto readAttr = [&](const char *name) -> QByteArray {
        char buf[8192];
        const ssize_t n = getxattr(pseudo.constData(), name, buf, sizeof(buf) - 1);
        if (n <= 0) return QByteArray();
        buf[n] = '\0';
        return QByteArray(buf, int(n));
    };
    const QByteArray raw = readAttr("user.mergerfs.srcmounts");
    if (raw.isEmpty()) return out;
    QStringList toks = QString::fromUtf8(raw).split(':', Qt::SkipEmptyParts);
    if (toks.size() <= 1) toks = QString::fromUtf8(raw).split(QChar('\0'), Qt::SkipEmptyParts);
    for (const QString &t : toks) {
        const QString p = QDir::cleanPath(t);
        if (p.startsWith('/') && !out.contains(p)) out << p;
    }
    if (policyOption)
        *policyOption = QString::fromUtf8(readAttr("user.mergerfs.category.create")).trimmed();
    return out;
}
QString mergerPolicyLabelForOption(const QString &opt)
{
    const QString o = opt.trimmed().toLower();
    if (o == QLatin1String("mfs")) return mergerPolicyLabel(MergerPolicy::Mfs);
    if (o == QLatin1String("ff"))  return mergerPolicyLabel(MergerPolicy::Ff);
    if (o == QLatin1String("lfs")) return mergerPolicyLabel(MergerPolicy::Lfs);
    if (o.isEmpty()) return QString();
    return opt;
}
QString mergerMetaFileName()
{
    return QStringLiteral(".server-toolbox-mergerfs.json");
}
QString mergerMetaText(const QStringList &sources, const QString &mountPoint,
                       const QString &policyOption)
{
    QJsonObject o;
    QJsonArray arr;
    for (const QString &s : sources) arr.append(QDir::cleanPath(s));
    o.insert("mount", QDir::cleanPath(mountPoint));
    o.insert("srcs", arr);
    if (!policyOption.isEmpty()) o.insert("create", policyOption);
    o.insert("by", QStringLiteral("server-toolbox"));
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}
bool parseMergerMeta(const QByteArray &json, QStringList *sources,
                     QString *mountPoint, QString *policyOption)
{
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (doc.isNull() || !doc.isObject()) return false;
    const QJsonObject o = doc.object();
    const QString mp = QDir::cleanPath(o.value("mount").toString());
    if (mp.isEmpty() || !mp.startsWith('/')) return false;
    QStringList srcs;
    const QJsonArray arr = o.value("srcs").toArray();
    for (const QJsonValue &v : arr) {
        const QString p = QDir::cleanPath(v.toString());
        if (p.isEmpty() || !p.startsWith('/')) return false;
        if (!srcs.contains(p)) srcs << p;
    }
    if (srcs.isEmpty()) return false;
    if (mountPoint)    *mountPoint = mp;
    if (sources)       *sources = srcs;
    if (policyOption)  *policyOption = o.value("create").toString();
    return true;
}
QVector<ExistingArray> parseFstabMerger(const QString &fstabText)
{
    QVector<ExistingArray> out;
    QStringList seen;
    for (const QString &raw : fstabText.split('\n')) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        const QStringList parts = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        if (parts.size() < 3) continue;
        const QString fs   = parts.at(0);
        const QString mp   = parts.at(1);
        const QString type = parts.at(2);
        const QString opts = parts.size() > 3 ? parts.at(3) : QString();
        if (type != QLatin1String("mergerfs") && type != QLatin1String("fuse.mergerfs")) continue;
        QStringList srcs;
        for (const QString &s : fs.split(':', Qt::SkipEmptyParts)) {
            QString p = s;
            p.replace("\\040", " ");
            p = QDir::cleanPath(p);
            if (p.startsWith('/')) srcs << p;
        }
        if (srcs.isEmpty()) continue;
        QString mpClean = mp;
        mpClean.replace("\\040", " ");
        mpClean = QDir::cleanPath(mpClean);
        if (mpClean.isEmpty() || mpClean == QLatin1String("/")) continue;
        if (seen.contains(mpClean)) continue;
        seen << mpClean;
        QString pol;
        for (const QString &kv : opts.split(',', Qt::SkipEmptyParts))
            if (kv.startsWith(QLatin1String("category.create=")))
                pol = kv.mid(int(qstrlen("category.create=")));
        ExistingArray a;
        a.engine = Engine::MergerFs;
        a.name = mpClean;
        a.members = srcs;
        a.policyOption = pol;
        a.mounted = false;
        a.note = QString::fromUtf8("mergerfs · %1（未挂载）").arg(mpClean);
        const QString lab = mergerPolicyLabelForOption(pol);
        if (!lab.isEmpty()) a.note += QString::fromUtf8("，策略 %1").arg(lab);
        out << a;
    }
    return out;
}
// 集合相等才算"这一批分区就是那个已有的卷"。
QString mergerMountForSources(const QVector<ExistingArray> &arrays,
                              const QStringList &sourceMounts)
{
    if (sourceMounts.size() < kMergerMinMembers) return QString();
    const QSet<QString> want = QSet<QString>(sourceMounts.begin(), sourceMounts.end());
    for (const ExistingArray &a : arrays) {
        if (a.engine != Engine::MergerFs) continue;
        if (a.name.isEmpty()) continue;
        const QSet<QString> have = QSet<QString>(a.members.begin(), a.members.end());
        if (have == want) return a.name;
    }
    return QString();
}
// 元数据里的 primary/secondary 是镜像目录本身（<挂载点>/<卷名>.nas-mirror）。
bool parseMirrorMeta(const QByteArray &json, QString *volume, QString *primaryMount,
                     QString *secondaryMount, bool *deleteExtras, bool *autoSync)
{
    QJsonDocument doc = QJsonDocument::fromJson(json);
    if (doc.isNull() || !doc.isObject()) return false;
    const QJsonObject o = doc.object();
    const QString vol  = o.value("volume").toString();
    const QString pdir = o.value("primary").toString();
    const QString sdir = o.value("secondary").toString();
    if (vol.isEmpty() || pdir.isEmpty() || sdir.isEmpty()) return false;
    const QFileInfo pfi(pdir), sfi(sdir);
    const bool pShaped = pfi.fileName() == vol + QStringLiteral(".nas-mirror");
    const QString pm = pShaped ? pfi.dir().path() : pfi.absoluteFilePath();
    const QString sm = sfi.dir().path();
    if (pm.isEmpty() || sm.isEmpty() || pm == sdir || sm == pdir) return false;
    if (volume)        *volume = vol;
    if (primaryMount)  *primaryMount = QDir::cleanPath(pm);
    if (secondaryMount)*secondaryMount = QDir::cleanPath(sm);
    if (deleteExtras)  *deleteExtras = o.value("delete_extras").toBool(false);
    if (autoSync)      *autoSync = o.value("auto_sync").toBool(false);
    return true;
}
QString mirrorRoleNote(bool primaryIsAccess)
{
    return primaryIsAccess
        ? QString::fromUtf8("访问走主副本：写入也在主副本，副本是它的完整拷贝。"
                            "主盘坏了把这里切到「副本网」，共享立刻还能读到文件。")
        : QString::fromUtf8("访问暂时走副本网：读到的是上一次同步时的内容，"
                            "这期间主副本上的新写入看不见；共享同时被强制只读 —— "
                            "访客写进来的东西会在下一轮同步被盖掉。切回主副本即可恢复。");
}
// iSCSI Qualified Name 规范：iqn.<年份>-<月份>.<反序域名>:<自定义> 域名必须是申请人控制的。
QString makeIqn(const QString &reverseDomain, const QString &dateYYMM,
                const QString &serial)
{
    QString rd = reverseDomain.trimmed();
    rd.replace(' ', '-');
    if (rd.isEmpty()) rd = "local";
    QString d = dateYYMM.trimmed();
    if (d.isEmpty()) d = "26-11";
    QString s = serial.trimmed();
    if (s.isEmpty()) s = "01";
    return QString("iqn.%1.%2:servertoolbox-%3").arg(d, rd, s);
}
QString humanSize(qint64 bytes)
{
    if (bytes <= 0) return "未知";
    static const char *units[] = { "B", "KiB", "MiB", "GiB", "TiB", "PiB" };
    double v = double(bytes);
    int i = 0;
    while (v >= 1024.0 && i < 5) { v /= 1024.0; ++i; }
    return QString::number(v, 'f', v < 10 && i > 0 ? 2 : (v < 100 && i > 0 ? 1 : 0))
           + " " + units[i];
}
QString validateShareName(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) return QString("共享名不能为空");
    if (trimmed.size() > 31) return QString("共享名超过 31 字符（SMB 传统上限）");
    static const QString illegal = QString("\\/*?\"<>|:");
    for (const QChar &c : trimmed)
        if (illegal.contains(c))
            return QString("共享名含非法字符 '%1'").arg(c);
    const QString upper = trimmed.toUpper();
    static const QStringList reserved = {
        "IPC$", "ADMIN$", "print$", "HOMES", "CON", "PRN",
        "AUX", "NUL", "COM1", "COM2", "COM3", "COM4",
        "LPT1", "LPT2", "LPT3" };
    if (reserved.contains(upper))
        return QString("'%1' 是 SMB 保留名，换一个").arg(trimmed);
    if (upper.endsWith("$"))
        return QString("以 $ 结尾会成为隐藏共享，通常不是本意");
    return QString();
}
bool isRiskySharePath(const QString &path, const QStringList &systemMounts)
{
    const QString p = path.trimmed();
    if (p.isEmpty()) return true;
    if (p == "/") return true;
    for (const QString &mRaw : systemMounts) {
        const QString m = mRaw.trimmed();
        if (m.isEmpty()) continue;
        if (m == "/") continue;
        if (p == m) return true;
        if (p.startsWith(m + "/")) return true;
        if (m.startsWith(p + "/")) return true;
    }
    return false;
}
QString validateSharePath(const QString &path)
{
    const QString p = path.trimmed();
    if (p.isEmpty()) return QString("路径不能为空");
    if (!p.startsWith('/')) return QString("必须是绝对路径");
    if (p.contains(';')) return QString("路径含分号，Samba 会解析失败");
    if (p.contains('\n') || p.contains('\r'))
        return QString("路径含换行，会破坏 smb.conf 结构");
    return QString();
}
// Samba 的 systemd 单元名。
QString smbUnitName(const QStringList &unitDirs)
{
    const QStringList candidates = { "smbd", "smb", "samba" };
    for (const QString &dir : unitDirs) {
        for (const QString &u : candidates) {
            if (QFileInfo::exists(dir + QLatin1Char('/') + u + ".service"))
                return u;
        }
    }
    return QString();
}
QString validateDocsRoot(const QString &path)
{
    const QString p = path.trimmed();
    if (p.isEmpty()) return QString::fromUtf8("共享根是空的（先在上方点选一个分区）");
    if (!p.startsWith('/')) return QString::fromUtf8("共享根必须是绝对路径");
    if (p.contains(QLatin1Char('\n')) || p.contains(QLatin1Char('\r')))
        return QString::fromUtf8("共享根含换行（配置是一行一条，换行会把一行拆成两行）");
    const QString canon = QDir::cleanPath(p);
    if (canon == QLatin1String("/mnt"))
        return QString::fromUtf8("/mnt 本身不能当共享根：那是挂载容器，以后挂上的 U 盘会一起被共享");
    if (!canon.startsWith(QLatin1String("/mnt/")))
        return QString::fromUtf8("共享根必须在 /mnt 下（这是页面上的硬规定）。这一条算出来是 %1").arg(canon);
    return QString();
}
QString validateServicePort(int port)
{
    if (port < 1024 || port > 65535)
        return QString::fromUtf8("端口要在 1024–65535（1–1023 是系统保留端口，这一层不往那儿放）");
    return QString();
}
QString validateDocsPort(int port)
{
    return validateServicePort(port);
}
QString docsConfigText(const QString &root, int port, const QString &auth,
                       const QString &wallpaper,
                       const QVector<QPair<QString, QString>> &users)
{
    QString t = QStringLiteral("# server-toolbox 网页文档管理（nasrs docs serve）\n");
    t += QStringLiteral("root = ") + root + QLatin1Char('\n');
    t += QStringLiteral("port = ") + QString::number(port) + QLatin1Char('\n');
    t += QStringLiteral("auth = ") + auth + QLatin1Char('\n');
    t += QStringLiteral("wallpaper = ") + wallpaper + QLatin1Char('\n');
    // auth = local 的账号：一行一个 `user = 名字:$6$哈希`（哈希是 nasrs docs hash 算的，
    // 配置里不存明文口令）。名字里不能有冒号/换行（解析是一行一条、按第一个冒号切）。
    for (const auto &u : users)
        t += QStringLiteral("user = ") + u.first + QLatin1Char(':') + u.second + QLatin1Char('\n');
    return t;
}
int parseSystemdVersion(const QString &text)
{
    // "systemd 255 (v255-69.oe2609)" 这一行的第一个整数就是版本号。
    const QRegularExpression re(QStringLiteral("systemd (\\d+)"));
    const auto m = re.match(text);
    return m.hasMatch() ? m.captured(1).toInt() : 0;
}
bool engineSupportsDocs(const QString &output)
{
    return !output.contains(QStringLiteral("第一个参数必须是 mirror"));
}
QString docsUnitText(const QString &bin, const QString &root, int systemdVersion)
{
    if (bin.isEmpty()) return QString();
    if (!validateDocsRoot(root).isEmpty()) return QString();
    QString t;
    t += QStringLiteral("[Unit]\n");
    t += QStringLiteral("Description=server-toolbox 网页文档管理（nasrs docs serve）\n");
    t += QStringLiteral("After=network-online.target\n");
    t += QStringLiteral("Wants=network-online.target\n\n");
    t += QStringLiteral("[Service]\n");
    t += QStringLiteral("Type=simple\n");
    t += QStringLiteral("ExecStart=") + bin + QStringLiteral(" docs serve --config ")
       + QString::fromUtf8(kDocsConfigPath) + QLatin1Char('\n');
    t += QStringLiteral("User=root\nGroup=root\n");
    const int v = systemdVersion;
    const bool strictPair  = (v >= 240);
    const bool restrictFam = (v >= 231);
    const bool restrictRt  = (v >= 237);
    const bool restrictSg  = (v >= 239);
    const bool denyWx      = (v >= 231);
    const bool noNewPriv   = (v >= 223);
    if (strictPair) {
        t += QStringLiteral("ProtectSystem=strict\n");
        t += QStringLiteral("ReadWritePaths=") + root + QLatin1Char('\n');
    } else {
        t += QStringLiteral("ProtectSystem=yes\n");
        t += QStringLiteral("# 这台机器的 systemd 是 %1（读不到就写 0）。"
                            "ProtectSystem=strict 要配上 ReadWritePaths 才能把共享目录"
                            "留成可写，而 ReadWritePaths 是 240 才有的。这里退回 "
                            "ProtectSystem=yes：只锁 /usr /boot /efi，共享目录仍可写 —— "
                            "少一道防护，比上传悄悄失败好。\n")
           .arg(v);
    }
    t += QStringLiteral("ProtectHome=yes\nPrivateTmp=yes\n");
    // /run/nasrs-docs/port：服务把实际监听端口写在这里，端口速查表（非 root 跑）靠它
    // 在自定义端口下也能认出这是 NAS 的网页文档管理（ProtectSystem=strict 下 RuntimeDirectory 可写）。
    t += QStringLiteral("RuntimeDirectory=nasrs-docs\nRuntimeDirectoryMode=0755\n");
    if (noNewPriv) t += QStringLiteral("NoNewPrivileges=yes\n");
    if (restrictFam) t += QStringLiteral("RestrictAddressFamilies=AF_INET AF_INET6\n");
    if (restrictRt)  t += QStringLiteral("RestrictRealtime=yes\n");
    if (restrictSg)  t += QStringLiteral("RestrictSUIDSGID=yes\n");
    if (denyWx)      t += QStringLiteral("MemoryDenyWriteExecute=yes\n");
    t += QStringLiteral("LimitNOFILE=4096\n");
    t += QStringLiteral("Restart=on-failure\n");
    t += QStringLiteral("RestartSec=3\n\n");
    t += QStringLiteral("[Install]\nWantedBy=multi-user.target\n");
    return t;
}
QStringList docsRootCandidates(const QStringList &mountPoints)
{
    QStringList out;
    for (const QString &m : mountPoints) {
        const QString canon = QDir::cleanPath(m);
        if (!validateDocsRoot(canon).isEmpty()) continue;
        if (!out.contains(canon)) out << canon;
    }
    out.sort();
    return out;
}
// 逐行看 include 关键字，值按空白分词后找 indexPath。
bool smbIncludePresent(const QString &smbConfText, const QString &indexPath)
{
    if (indexPath.isEmpty()) return false;
    for (const QString &raw : smbConfText.split(QLatin1Char('\n'))) {
        const QString t = raw.simplified();
        if (t.startsWith(QLatin1Char('#')) || t.startsWith(QLatin1Char(';'))) continue;
        if (!t.startsWith(QLatin1String("include"), Qt::CaseInsensitive)) continue;
        const QString val = t.section(QLatin1Char('='), 1).trimmed();
        for (const QString &one : val.split(QRegularExpression("\\s+")))
            if (one == indexPath) return true;
    }
    return false;
}
// 把 include 行插进主配置全文，返回**新的整份内容**。已经有那一行时原样返回 （调用方不该进来，兜一道底）。带一行注释，让人事后能在主配置里认出这是程序加的。
QString insertSmbInclude(const QString &smbConfText, const QString &indexPath)
{
    if (indexPath.isEmpty()) return smbConfText;
    if (smbIncludePresent(smbConfText, indexPath)) return smbConfText;
    const QString block = QStringLiteral(
        "   # server-toolbox：共享片段索引（Samba 的 include 不认通配符，索引逐条列出片段）\n"
        "   include = %1\n").arg(indexPath);
    const QStringList lines = smbConfText.split(QLatin1Char('\n'));
    QString out;
    bool inGlobal = false, inserted = false;
    for (const QString &l : lines) {
        const QString t = l.simplified();
        if (t.compare(QLatin1String("[global]"), Qt::CaseInsensitive) == 0) {
            inGlobal = true;
            out += l; out += QLatin1Char('\n');
            continue;
        }
        if (inGlobal && !inserted && t.startsWith(QLatin1Char('[')) && t.endsWith(QLatin1Char(']'))) {
            out += block;
            inserted = true;
            inGlobal = false;
        }
        out += l;
        out += QLatin1Char('\n');
    }
    if (!inserted) out += block;
    return out;
}
// 索引正文。每行一个 include = 具体文件。
QString smbIndexContent(const QStringList &fragmentPaths, bool *ok)
{
    if (ok) *ok = true;
    QString out;
    for (const QString &raw : fragmentPaths) {
        const QString p = raw.trimmed();
        if (p.isEmpty())                       { if (ok) *ok = false; return QString(); }
        if (!p.startsWith(QLatin1Char('/')))   { if (ok) *ok = false; return QString(); }
        if (p.contains(QRegularExpression("[ \\t\\n\\r]"))) {
            if (ok) *ok = false;
            return QString();
        }
        out += QStringLiteral("include = %1\n").arg(p);
    }
    return out;
}
SmbPassdbProbe parsePdbeditList(const QString &output, const QString &user)
{
    SmbPassdbProbe r;
    for (const QString &ln : output.split(QLatin1Char('\n'))) {
        const QString t = ln.trimmed();
        if (t.isEmpty()) continue;
        if (t.contains(QLatin1String("tdbsam"), Qt::CaseInsensitive)
            || t.contains(QLatin1String("Failed"), Qt::CaseInsensitive)
            || t.contains(QLatin1String("not found"), Qt::CaseInsensitive)
            || t.contains(QLatin1String("not supported"), Qt::CaseInsensitive)
            || t.contains(QLatin1String("ldapsam"), Qt::CaseInsensitive)
            || t.contains(QLatin1String("winbind"), Qt::CaseInsensitive)
            || t.contains(QLatin1String("Unable"), Qt::CaseInsensitive)
            || t.contains(QLatin1String("denied"), Qt::CaseInsensitive)) {
            r.known = false;
            continue;
        }
        if (!user.isEmpty() && t.startsWith(user + QLatin1Char(':')))
            r.hasUser = true;
    }
    return r;
}
static QString iniEscape(const QString &v)
{
    QString out;
    out.reserve(v.size());
    for (const QChar &c : v) {
        if (c == '\n' || c == '\r') continue;
        if (c == ';') out += "\\;";
        else out += c;
    }
    return out;
}
QString makeShareSection(const SmbShare &share)
{
    QString s;
    s += "[" + iniEscape(share.shareName) + "]\n";
    s += "   path = " + iniEscape(share.path) + "\n";
    s += "   browseable = " + QString(share.browseable ? "yes" : "no") + "\n";
    switch (share.auth) {
    case SmbAuth::Password:
        s += "   guest ok = no\n";
        s += "   writable = " + QString(share.writable ? "yes" : "no") + "\n";
        s += "   valid users = " + iniEscape(share.user) + "\n";
        s += "   force user = " + iniEscape(share.user) + "\n";
        break;
    case SmbAuth::GuestRO:
        s += "   guest ok = yes\n";
        s += "   writable = no\n";
        s += "   read only = yes\n";
        s += "   force user = " + iniEscape(share.user) + "\n";
        break;
    case SmbAuth::GuestRW:
        s += "   guest ok = yes\n";
        s += "   writable = yes\n";
        s += "   read only = no\n";
        s += "   force user = " + iniEscape(share.user) + "\n";
        break;
    }
    return s;
}
QString suggestShareName(const QString &mountpoint, const QString &partitionName)
{
    QString base = mountpoint.trimmed();
    if (!base.isEmpty()) {
        const QString seg = base.split('/', Qt::SkipEmptyParts).last();
        if (!seg.isEmpty()) base = seg;
    }
    if (base.isEmpty()) base = partitionName.trimmed();
    if (base.isEmpty()) base = QStringLiteral("share");
    QString clean;
    clean.reserve(base.size());
    for (const QChar &c : base) {
        if (c == ' ' || c == '-') { clean += c; continue; }
        if (c.isLetterOrNumber() || c == '.' || c == '_') clean += c;
        else clean += '-';
    }
    clean = clean.trimmed();
    while (clean.startsWith('-')) clean.remove(0, 1);
    while (clean.endsWith('-') || clean.endsWith('.')) clean.chop(1);
    if (clean.size() > 31) clean = clean.left(31);
    if (clean.isEmpty()) clean = QStringLiteral("share");
    static const QStringList reserved = {
        "IPC$", "ADMIN$", "print$", "HOMES", "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "LPT1", "LPT2", "LPT3" };
    if (reserved.contains(clean.toUpper()) || clean.endsWith("$"))
        clean += "2";
    return clean;
}
QString defaultSharePath(const QString &mountpoint)
{
    const QString p = mountpoint.trimmed();
    return p;
}
QString currentUserName()
{
    const QByteArray su = qgetenv("SUDO_USER");
    if (!su.isEmpty() && su != "root") return QString::fromLocal8Bit(su);
    const QByteArray u = qgetenv("USER");
    if (!u.isEmpty() && u != "root") return QString::fromLocal8Bit(u);
    const QByteArray hl = qgetenv("LOGNAME");
    if (!hl.isEmpty() && hl != "root") return QString::fromLocal8Bit(hl);
    if (struct passwd *pw = getpwuid(geteuid())) {
        const QString n = QString::fromLocal8Bit(pw->pw_name);
        if (!n.isEmpty() && n != "root") return n;
    }
    return QString();
}
QStringList systemMountPoints(const QVector<Block> &blocks,
                              const QString &procMounts)
{
    QStringList out;
    const QVector<QString> sys = systemDiskNames(procMounts);
    for (const Block &b : blocks) {
        if (b.mountpoint.isEmpty()) continue;
        const QString mp = b.mountpoint;
        if ((mp == "/" || mp == "/boot" || mp == "/home") && !out.contains(mp)) {
            out << mp; continue;
        }
        const QString parent = parentDiskOf(b.name);
        if (!parent.isEmpty() && sys.contains(parent) && !out.contains(mp))
            out << mp;
    }
    return out;
}
// 只读是硬约束：不重命名、不删除、不改任何媒体文件。刮削器最可怕 的不是读，是替用户改文件名，一旦弄错就是不可逆地打乱整个库。
qint64 minVideoBytes() { return qint64(20) * 1024 * 1024; }
static QString extOf(const QString &path)
{
    const int s = path.lastIndexOf('.');
    if (s < 0 || s == path.size() - 1) return QString();
    return path.mid(s + 1).toLower();
}
bool isVideoExtension(const QString &path)
{
    const QString lower = path.toLower();
    if (lower.endsWith(".d.mts") || lower.endsWith(".d.cts")
        || lower.endsWith(".d.ts"))
        return false;
    static const QSet<QString> v = {
        "mkv", "mp4", "m4v", "avi", "mov",
        "wmv", "flv", "webm", "mpg", "mpeg",
        "m2ts", "mts", "vob", "iso", "strm",
    };
    return v.contains(extOf(path));
}
bool isSubtitleExtension(const QString &path)
{
    static const QSet<QString> s = { "srt", "ass", "ssa", "sub", "vtt", "idx" };
    return s.contains(extOf(path));
}
// 完整的「这文件像不像视频」判定：扩展名与 .ts 的体积歧义一起处理。扫目录应该用这个，而不是 isVideoExtension 再自己记得过滤。
bool isVideoFile(const QString &path, qint64 sizeBytes)
{
    if (extOf(path) == "ts")
        return looksLikeMpegTs(path, sizeBytes);
    return isVideoExtension(path);
}
bool looksLikeMpegTs(const QString &path, qint64 sizeBytes)
{
    if (extOf(path) != "ts") return true;
    if (path.toLower().endsWith(".d.ts")) return false;
    return sizeBytes >= minVideoBytes();
}
NameGuess guessFromFileName(const QString &fileName)
{
    NameGuess g;
    QString base = fileName;
    const int slash = base.lastIndexOf('/');
    if (slash >= 0) base = base.mid(slash + 1);
    const int dot = base.lastIndexOf('.');
    if (dot > 0) base = base.left(dot);
    // 年份。踩过两个坑： · 组号歧义。(19|20) 是捕获组、(?:19|20) 才是非捕获的。
    static const QRegularExpression yearRe("(?<![0-9])(19[0-9]{2}|20[0-9]{2})(?![0-9])");
    QRegularExpressionMatch ym;
    {
        QRegularExpressionMatchIterator it = yearRe.globalMatch(base);
        while (it.hasNext()) ym = it.next();
    }
    if (ym.hasMatch()) g.year = ym.captured(1).toInt();
    // 季集：S01E02 / s1e2 / 1x02。
    static const QRegularExpression seRe("[Ss]([0-9]{1,2})[\\s._-]*[Ee]([0-9]{1,3})");
    const QRegularExpressionMatch sm = seRe.match(base);
    if (sm.hasMatch()) {
        g.season  = sm.captured(1).toInt();
        g.episode = sm.captured(2).toInt();
    } else {
        static const QRegularExpression xRe("(?<![0-9])([0-9]{1,2})[xX]([0-9]{1,3})(?![0-9])");
        const QRegularExpressionMatch xm = xRe.match(base);
        if (xm.hasMatch()) {
            g.season  = xm.captured(1).toInt();
            g.episode = xm.captured(2).toInt();
        }
    }
    QString title = base;
    int cut = title.size();
    if (sm.hasMatch()) cut = qMin(cut, sm.capturedStart());
    if (ym.hasMatch()) cut = qMin(cut, ym.capturedStart());
    title = title.left(cut);
    title.replace(QRegularExpression("[._]+"), " ");
    title.replace(QRegularExpression("[\\s\\-\\(\\[]+$"), QString());
    g.title = title.trimmed();
    return g;
}
// 取 <tag>…</tag> 的文本。nfo 是扁平 XML、元素不嵌套同名，显式取 标签比引入完整 XML 解析器更好读也更好测（Qt6 已移除 QDom）。
static QString nfoTag(const QString &xml, const QString &tag)
{
    const QString open  = QString("<%1>").arg(tag);
    const QString close = QString("</%1>").arg(tag);
    const int a = xml.indexOf(open);
    if (a < 0) return QString();
    const int b = xml.indexOf(close, a + open.size());
    if (b < 0) return QString();
    QString v = xml.mid(a + open.size(), b - a - open.size()).trimmed();
    if (v.startsWith("<![CDATA[") && v.endsWith("]]>"))
        v = v.mid(9, v.size() - 12).trimmed();
    v.replace("&lt;",   "<");
    v.replace("&gt;",   ">");
    v.replace("&quot;", QString(QChar(0x22)));
    v.replace("&apos;", QString(QChar(0x27)));
    v.replace("&amp;",  "&");
    return v;
}
static QStringList nfoTags(const QString &xml, const QString &tag)
{
    QStringList out;
    const QString open  = QString("<%1>").arg(tag);
    const QString close = QString("</%1>").arg(tag);
    int from = 0;
    while (true) {
        const int a = xml.indexOf(open, from);
        if (a < 0) break;
        const int b = xml.indexOf(close, a + open.size());
        if (b < 0) break;
        const QString v = xml.mid(a + open.size(), b - a - open.size()).trimmed();
        if (!v.isEmpty()) out << v;
        from = b + close.size();
    }
    return out;
}
NfoInfo parseNfo(const QString &xml)
{
    NfoInfo n;
    if (xml.trimmed().isEmpty() || !xml.contains('<')) return n;
    n.title         = nfoTag(xml, "title");
    n.originalTitle = nfoTag(xml, "originaltitle");
    n.sortTitle     = nfoTag(xml, "sorttitle");
    n.plot          = nfoTag(xml, "plot");
    n.tagline       = nfoTag(xml, "tagline");
    n.imdbId        = nfoTag(xml, "imdbid");
    n.tmdbId        = nfoTag(xml, "tmdbid");
    n.mediatype     = nfoTag(xml, "mediatype");
    // premiered 形如 2019-05-21；year 通常就是四位数。两个都试。
    static const QRegularExpression yearRe("(19|20)[0-9]{2}");
    for (const QString &cand : { nfoTag(xml, "premiered"), nfoTag(xml, "year") }) {
        const QRegularExpressionMatch m = yearRe.match(cand);
        if (m.hasMatch()) { n.year = m.captured(0).toInt(); break; }
    }
    n.season  = nfoTag(xml, "season").toInt();
    n.episode = nfoTag(xml, "episode").toInt();
    n.genres  = nfoTags(xml, "genre");
    n.studios = nfoTags(xml, "studio");
    n.actors  = nfoTags(xml, "name");
    n.rating  = nfoTag(xml, "rating").toDouble();
    n.ok = !n.title.isEmpty();
    return n;
}
bool looksLikeNfoFile(const QString &path)
{
    return extOf(path) == "nfo";
}
QString validateMountPoint(const QString &path)
{
    if (path.isEmpty()) return QString::fromUtf8("挂载点不能为空");
    if (!path.startsWith("/")) return QString::fromUtf8("挂载点必须是绝对路径");
    const QString clean = QDir::cleanPath(path);
    if (clean != path)
        return QString("挂载点要写成规范路径（不要含 .. 或 //）：") + clean;
    if (clean == "/mnt")
        return QString::fromUtf8("不能直接挂到 /mnt 本身，请用 /mnt/<目录名>");
    const QStringList parts = clean.mid(1).split("/", Qt::SkipEmptyParts);
    if (parts.size() != 2 || parts.first() != "mnt")
        return QString::fromUtf8("挂载点必须是 /mnt 的直接子目录，例如 /mnt/raid");
    const QString leaf = parts.last();
    // 目录名会进 shell 命令与 systemd 单元名，字符集收到最小。
    static const QRegularExpression ok("^[A-Za-z0-9][A-Za-z0-9._-]*$");
    if (!ok.match(leaf).hasMatch())
        return QString("目录名只能用字母、数字、点、下划线、短横，且以字母数字开头：") + leaf;
    if (leaf == "." || leaf == "..")
        return QString::fromUtf8("目录名不能是 . 或 ..");
    return QString();
}
QString validateRecordedMountPoint(const QString &path)
{
    if (path.isEmpty())
        return QString::fromUtf8("记录里没有挂载点");
    if (!path.startsWith('/'))
        return QString::fromUtf8("记录里的挂载点不是绝对路径：") + path;
    const QString clean = QDir::cleanPath(path);
    if (clean != path)
        return QString::fromUtf8("记录里的挂载点不是规范路径：") + clean;
    if (path.contains(':'))
        return QString::fromUtf8("挂载点不能含冒号（mergerfs 用它分隔 source，含冒号会被读成两支）：") + path;
    static const QRegularExpression ok("^[A-Za-z0-9][A-Za-z0-9._/-]*$");
    if (!ok.match(path).hasMatch())
        return QString::fromUtf8("挂载点只能用字母、数字、点、下划线、短横和斜杠，且以字母数字开头：") + path;
    if (path == QLatin1String("/"))
        return QString::fromUtf8("记录里的挂载点是 / —— 那不能挂，挂上去是把整棵树盖住");
    if (kSystemDirs.contains(path))
        return QString::fromUtf8("记录里的挂载点 %1 是系统目录，挂上去等于把系统树盖住").arg(path);
    return QString();
}
// 段定位：[name] 行到下一个 [ 行之前。smb.conf 是 ini，段边界只看行首的 [， 键值行在段内可以缩进。
static int sectionStart(const QStringList &lines, const QString &name)
{
    for (int i = 0; i < lines.size(); ++i) {
        const QString t = lines.at(i).trimmed();
        if (t.startsWith('[') && t.endsWith(']')) {
            if (t.mid(1, t.length() - 2).trimmed().compare(name, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}
static int sectionEnd(const QStringList &lines, int start)
{
    for (int i = start + 1; i < lines.size(); ++i)
        if (lines.at(i).trimmed().startsWith('[')) return i;
    return lines.size();
}
QString patchMainSection(const QString &confText, const QString &shareName,
                         const QVector<QPair<QString, QString>> &keyValues)
{
    if (shareName.compare("global", Qt::CaseInsensitive) == 0) return QString();
    QStringList lines = confText.split('\n');
    const int s = sectionStart(lines, shareName);
    if (s < 0) return QString();
    const int e = sectionEnd(lines, s);
    QVector<QPair<QString, QString>> pending = keyValues;
    for (int i = s + 1; i < e; ++i) {
        const QString t = lines.at(i).trimmed();
        const int eq = t.indexOf('=');
        if (eq < 0) continue;
        const QString key = t.left(eq).trimmed().toLower();
        for (int k = 0; k < pending.size(); ++k) {
            if (pending.at(k).first.toLower() == key) {
                lines[i] = "   " + pending.at(k).first + " = " + pending.at(k).second;
                pending.remove(k);
                break;
            }
        }
    }
    for (int k = 0; k < pending.size(); ++k)
        lines.insert(e + k, "   " + pending.at(k).first + " = " + pending.at(k).second);
    return lines.join('\n');
}
QString removeMainSection(const QString &confText, const QString &shareName)
{
    if (shareName.compare("global", Qt::CaseInsensitive) == 0) return QString();
    QStringList lines = confText.split('\n');
    const int s = sectionStart(lines, shareName);
    if (s < 0) return QString();
    const int e = sectionEnd(lines, s);
    lines.remove(s, e - s);
    return lines.join('\n');
}
QString validateSmbUser(const QString &user)
{
    static const QRegularExpression re("^[A-Za-z_][A-Za-z0-9_.-]{0,31}$");
    if (re.match(user).hasMatch()) return QString();
    return QString::fromUtf8("用户名只能是字母/数字/下划线/点/短横，以字母或下划线开头，"
                             "最长 32：") + user;
}
QVector<SmbShareInfo> parseTestparmShares(const QString &out,
                                          const QStringList &fragmentNames)
{
    QVector<SmbShareInfo> shares;
    SmbShareInfo cur;
    bool inSection = false;
    auto flush = [&]() {
        if (!inSection) return;
        if (cur.name.compare("global", Qt::CaseInsensitive) != 0) shares << cur;
        inSection = false;
    };
    for (const QString &raw : out.split('\n')) {
        const QString line = raw.trimmed();
        if (line.isEmpty()) continue;
        if (line.startsWith('#')) continue;
        if (line.startsWith('[') && line.endsWith(']')) {
            flush();
            cur = SmbShareInfo();
            cur.name = line.mid(1, line.length() - 2);
            inSection = true;
            continue;
        }
        if (!inSection) continue;
        const int eq = line.indexOf('=');
        if (eq < 0) continue;
        const QString key = line.left(eq).trimmed().toLower();
        const QString val = line.mid(eq + 1).trimmed();
        if (key == QLatin1String("include")) continue;
        auto yesno = [&](bool def) {
            if (val.compare("yes", Qt::CaseInsensitive) == 0) return true;
            if (val.compare("no", Qt::CaseInsensitive) == 0) return false;
            if (val.compare("true", Qt::CaseInsensitive) == 0) return true;
            if (val.compare("false", Qt::CaseInsensitive) == 0) return false;
            return def;
        };
        if (key == QLatin1String("path")) cur.path = val;
        else if (key == QLatin1String("comment")) cur.comment = val;
        else if (key == QLatin1String("read only")) cur.readOnly = yesno(true);
        else if (key == QLatin1String("writable")) cur.readOnly = !yesno(true);
        else if (key == QLatin1String("guest ok")) cur.guestOk = yesno(false);
        else if (key == QLatin1String("browseable")) cur.browsable = yesno(true);
        else if (key == QLatin1String("printable")) cur.printable = yesno(false);
        else if (key == QLatin1String("valid users")) {
            for (const QString &u : val.split(',')) {
                const QString t = u.trimmed();
                if (!t.isEmpty()) cur.validUsers << t;
            }
        }
        else if (key == QLatin1String("force user")) cur.forceUser = val;
    }
    flush();
    for (SmbShareInfo &s : shares)
        s.fromFragment = fragmentNames.contains(s.name + ".conf", Qt::CaseInsensitive);
    return shares;
}
QString defaultMountPoint(const QString &volumeName)
{
    QString n = volumeName;
    n.replace(QRegularExpression("[^A-Za-z0-9._-]"), "_");
    n = n.remove(QRegularExpression("^[._-]+"));
    if (n.isEmpty()) return QString();
    return "/mnt/" + n;
}
QString mountPointConflict(const QString &path, const QStringList &systemMounts)
{
    const QString clean = QDir::cleanPath(path);
    const bool rootMounted = systemMounts.contains("/");
    if (rootMounted) {
    }
    for (const QString &m : systemMounts) {
        const QString mm = QDir::cleanPath(m);
        if (mm.isEmpty() || mm == "/") continue;
        if (mm == clean)
            return QString("该路径已挂载 ") + mm;
        if (clean.startsWith(mm + "/"))
            return QString("该路径位于已挂载的 ") + mm + " 之内";
        if (mm.startsWith(clean + "/"))
            return QString("该目录内已有挂载 ") + mm + "，挂上去会把它遮住";
    }
    return QString();
}
QString mountPointBusy(const QString &path, const QStringList &existingEntries)
{
    Q_UNUSED(path);
    if (existingEntries.isEmpty()) return QString();
    return QString("目录已存在且有 ") + QString::number(existingEntries.size()) +
           QString(" 项内容，挂载后这些会暂时看不见");
}
QStringList osReleaseIds(const QString &osReleaseText)
{
    QStringList ids;
    for (const QString &raw : osReleaseText.split(QChar(10))) {
        const QString line = raw.trimmed();
        if (!(line.startsWith("ID=") || line.startsWith("ID_LIKE="))) continue;
        const int eq = line.indexOf(QChar(61));
        if (eq < 0) continue;
        QString val = line.mid(eq + 1).trimmed();
        if (val.startsWith(QChar(34)) && val.endsWith(QChar(34)) && val.size() >= 2)
            val = val.mid(1, val.size() - 2);
        for (const QString &p : val.split(QChar(32), Qt::SkipEmptyParts))
            ids << p.toLower();
    }
    return ids;
}
bool aptInstallable(const QString &osReleaseText)
{
    const QStringList ids = osReleaseIds(osReleaseText);
    return ids.contains(QStringLiteral("ubuntu")) || ids.contains(QStringLiteral("debian"));
}
// 每条都写的是"那家官方仓库里真的存在"的名字，各家叫法不一样的地方标在 注释里。
const QVector<DepSpec> &nasDepSpecs()
{
    static const QVector<DepSpec> specs = {
        { QStringLiteral("mdadm（内核 RAID 工具）"), QStringLiteral("mdadm"),
          { QStringLiteral("mdadm") },
          { QStringLiteral("mdadm") },
          { QStringLiteral("mdadm") } },
        { QStringLiteral("targetcli（LIO/iSCSI 配置工具）"), QStringLiteral("targetcli"),
          { QStringLiteral("targetcli-fb") },
          { QStringLiteral("targetcli") },
          {} },
        { QStringLiteral("fuse3（挂载 FUSE 卷的助手）"), QStringLiteral("fusermount3"),
          { QStringLiteral("fuse3") },
          { QStringLiteral("fuse3") },
          { QStringLiteral("fuse3") } },
        { QStringLiteral("mergerfs（FUSE 合并目录）"), QStringLiteral("mergerfs"),
          { QStringLiteral("mergerfs") },
          {},
          {} },
        { QStringLiteral("samba（SMB 文件共享）"), QStringLiteral("smbd"),
          { QStringLiteral("samba"), QStringLiteral("samba-common-bin") },
          { QStringLiteral("samba") },
          { QStringLiteral("samba") } },
        { QStringLiteral("ffmpeg（媒体探测与转码）"), QStringLiteral("ffmpeg"),
          { QStringLiteral("ffmpeg") },
          { QStringLiteral("ffmpeg") },
          { QStringLiteral("ffmpeg") } },
        { QStringLiteral("curl（下载 Jellyfin 官方 tarball）"), QStringLiteral("curl"),
          { QStringLiteral("curl") },
          { QStringLiteral("curl") },
          { QStringLiteral("curl") } },
        { QStringLiteral("xz（Jellyfin tarball 完整性校验）"), QStringLiteral("xz"),
          { QStringLiteral("xz") },
          { QStringLiteral("xz") },
          { QStringLiteral("xz") } },
    };
    return specs;
}
Pkg detectPkgManager(const QString &osReleaseText, bool haveApt,
                     bool haveDnf, bool havePacman)
{
    const QStringList ids = osReleaseIds(osReleaseText);
    auto like = [&ids](const char *n) { return ids.contains(QLatin1String(n)); };
    if (havePacman && (like("arch") || like("manjaro") || like("endeavouros")
                    || like("garuda") || like("cachyos")))
        return Pkg::Pacman;
    if (haveApt && (like("ubuntu") || like("debian")))
        return Pkg::Apt;
    if (haveDnf  && (like("fedora") || like("rhel") || like("centos") || like("openeuler")
                  || like("almalinux") || like("rocky")  || like("amzn")))
        return Pkg::Dnf;
    if (haveDnf)    return Pkg::Dnf;
    if (haveApt)    return Pkg::Apt;
    if (havePacman) return Pkg::Pacman;
    return Pkg::None;
}
QString pkgManagerName(Pkg pm)
{
    switch (pm) {
    case Pkg::Apt:    return QStringLiteral("apt-get");
    case Pkg::Dnf:    return QStringLiteral("dnf");
    case Pkg::Pacman: return QStringLiteral("pacman");
    case Pkg::None:   break;
    }
    return QString();
}
namespace {
// 按缺失项从表里取某一家的包名列表。
const QStringList &familyPackages(const DepSpec &s, Pkg pm)
{
    switch (pm) {
    case Pkg::Apt:    return s.apt;
    case Pkg::Dnf:    return s.dnf;
    case Pkg::Pacman: return s.pacman;
    case Pkg::None:   break;
    }
    static const QStringList none;
    return none;
}
} // namespace
QStringList packagesToInstall(Pkg pm, const QStringList &missingBinaries)
{
    QStringList out;
    if (pm == Pkg::None) return out;
    for (const DepSpec &s : nasDepSpecs()) {
        if (!missingBinaries.contains(s.binary)) continue;
        for (const QString &p : familyPackages(s, pm))
            if (!out.contains(p)) out << p;
    }
    return out;
}
QStringList packagesUnavailable(Pkg pm, const QStringList &missingBinaries)
{
    QStringList out;
    if (pm == Pkg::None) return out;
    for (const DepSpec &s : nasDepSpecs())
        if (missingBinaries.contains(s.binary) && familyPackages(s, pm).isEmpty())
            out << s.label;
    return out;
}
bool mergerfsSourceInstallable(Pkg pm, const QStringList &missingBinaries)
{
    if (pm != Pkg::Dnf && pm != Pkg::Pacman) return false;
    if (!missingBinaries.contains(QStringLiteral("mergerfs"))) return false;
    return packagesToInstall(pm, { QStringLiteral("mergerfs") }).isEmpty();
}
QStringList dependencyLabels(const QStringList &missingBinaries)
{
    QStringList out;
    for (const DepSpec &s : nasDepSpecs())
        if (missingBinaries.contains(s.binary)) out << s.label;
    return out;
}
bool isSafePackageName(const QString &name)
{
    // 白名单而不是转义：这条命令的终点是 root，能一眼看懂的字符集比 "什么都能塞但我会转义"好审得多。合法包名都在这个集合里。
    static const QRegularExpression re("^[A-Za-z0-9][A-Za-z0-9._+~:-]{0,63}$");
    return re.match(name).hasMatch();
}
FirewallKind firewallKind(bool firewalldRunning, bool ufwPresent, bool iptablesPresent)
{
    if (firewalldRunning) return FirewallKind::Firewalld;
    if (ufwPresent)       return FirewallKind::Ufw;
    if (iptablesPresent)  return FirewallKind::Iptables;
    return FirewallKind::None;
}
// iptables 的持久化位置由发行版决定，写错地方的表现是"规则在跑、重启全丢"。
QString iptablesPersistPath(bool sysconfigExists, bool debianDirExists)
{
    if (sysconfigExists)  return QStringLiteral("/etc/sysconfig/iptables");
    if (debianDirExists)  return QStringLiteral("/var/lib/iptables/rules-save");
    return QString();
}
static QPair<QString, QStringList> cmd(const QString &program, const QStringList &args)
{
    return qMakePair(program, args);
}
// 这一套里唯一带 shell 字符串的是两条：ufw 没有"这条规则在不在"的命令（只能读 status 的输出），iptables 的保存是标准输出重定向。
FirewallOp firewallOpenRule(FirewallKind kind, int port, const QString &persistPath)
{
    FirewallOp op;
    if (port < 1 || port > 65535) return op;
    const QString spec = QString::number(port) + QStringLiteral("/tcp");
    switch (kind) {
    case FirewallKind::Firewalld:
        op.guard = cmd(QStringLiteral("firewall-cmd"),
                       { QStringLiteral("--query-port=") + spec });
        op.run.append(cmd(QStringLiteral("firewall-cmd"),
                          { QStringLiteral("--permanent"), QStringLiteral("--add-port=") + spec }));
        op.run.append(cmd(QStringLiteral("firewall-cmd"), { QStringLiteral("--reload") }));
        break;
    case FirewallKind::Ufw:
        op.guard = cmd(QStringLiteral("sh"), { QStringLiteral("-c"),
                     QStringLiteral("ufw status | grep -q '^") + QString::number(port)
                     + QStringLiteral("/tcp ") });
        op.run.append(cmd(QStringLiteral("ufw"), { QStringLiteral("allow"), spec }));
        break;
    case FirewallKind::Iptables:
        op.guard = cmd(QStringLiteral("iptables"),
                       { QStringLiteral("-C"), QStringLiteral("INPUT"), QStringLiteral("-p"),
                         QStringLiteral("tcp"), QStringLiteral("--dport"), QString::number(port) });
        op.run.append(cmd(QStringLiteral("iptables"),
                          { QStringLiteral("-A"), QStringLiteral("INPUT"), QStringLiteral("-p"),
                            QStringLiteral("tcp"), QStringLiteral("--dport"), QString::number(port),
                            QStringLiteral("-j"), QStringLiteral("ACCEPT") }));
        if (!persistPath.isEmpty())
            op.run.append(cmd(QStringLiteral("sh"),
                              { QStringLiteral("-c"),
                                QStringLiteral("iptables-save > ") + persistPath }));
        break;
    case FirewallKind::None:
        break;
    }
    return op;
}
FirewallOp firewallCloseRule(FirewallKind kind, int port, const QString &persistPath)
{
    FirewallOp op;
    if (port < 1 || port > 65535) return op;
    const QString spec = QString::number(port) + QStringLiteral("/tcp");
    switch (kind) {
    case FirewallKind::Firewalld:
        op.guard = cmd(QStringLiteral("firewall-cmd"),
                       { QStringLiteral("--query-port=") + spec });
        op.run.append(cmd(QStringLiteral("firewall-cmd"),
                          { QStringLiteral("--permanent"), QStringLiteral("--remove-port=") + spec }));
        op.run.append(cmd(QStringLiteral("firewall-cmd"), { QStringLiteral("--reload") }));
        break;
    case FirewallKind::Ufw:
        op.guard = cmd(QStringLiteral("sh"), { QStringLiteral("-c"),
                     QStringLiteral("ufw status | grep -q '^") + QString::number(port)
                     + QStringLiteral("/tcp ") });
        op.run.append(cmd(QStringLiteral("ufw"),
                          { QStringLiteral("delete"), QStringLiteral("allow"), spec }));
        break;
    case FirewallKind::Iptables:
        op.guard = cmd(QStringLiteral("iptables"),
                       { QStringLiteral("-C"), QStringLiteral("INPUT"), QStringLiteral("-p"),
                         QStringLiteral("tcp"), QStringLiteral("--dport"), QString::number(port) });
        op.run.append(cmd(QStringLiteral("iptables"),
                          { QStringLiteral("-D"), QStringLiteral("INPUT"), QStringLiteral("-p"),
                            QStringLiteral("tcp"), QStringLiteral("--dport"), QString::number(port),
                            QStringLiteral("-j"), QStringLiteral("ACCEPT") }));
        if (!persistPath.isEmpty())
            op.run.append(cmd(QStringLiteral("sh"),
                              { QStringLiteral("-c"),
                                QStringLiteral("iptables-save > ") + persistPath }));
        break;
    case FirewallKind::None:
        break;
    }
    return op;
}
// 界面探测到的环境，压成一个结构体传给计划（计划自己不读机器状态：判据在界面读、 在这里合成，计划才能拿假环境做单测 —— 探针里那几条"没防火墙/没持久化目录"的 情形。
FirewallEnv makeFirewallEnv(bool firewalldRunning, bool ufwPresent, bool iptablesPresent,
                            bool sysconfigExists, bool debianDirExists)
{
    FirewallEnv env;
    env.kind = firewallKind(firewalldRunning, ufwPresent, iptablesPresent);
    env.persistPath = (env.kind == FirewallKind::Iptables)
                    ? iptablesPersistPath(sysconfigExists, debianDirExists) : QString();
    return env;
}
// 计划步骤的说明文字。
QString firewallOpenLabel(FirewallKind kind, int port)
{
    const QString p = QString::number(port);
    switch (kind) {
    case FirewallKind::Firewalld:  return QString::fromUtf8("放开端口 %1/tcp（firewalld 区域配置 + reload，重启后保持）").arg(p);
    case FirewallKind::Ufw:        return QString::fromUtf8("放开端口 %1/tcp（ufw 规则，重启后保持）").arg(p);
    case FirewallKind::Iptables:   return QString::fromUtf8("放开端口 %1/tcp（iptables 当前规则，并保存到本机认的持久文件）").arg(p);
    case FirewallKind::None:       return QString::fromUtf8("本机没有防火墙工具，端口 %1 本来就能连，不改防火墙").arg(p);
    }
    return QString();
}
QString firewallCloseLabel(FirewallKind kind, int port)
{
    const QString p = QString::number(port);
    switch (kind) {
    case FirewallKind::Firewalld:  return QString::fromUtf8("收回端口 %1/tcp（只删这一条，重启后保持）").arg(p);
    case FirewallKind::Ufw:        return QString::fromUtf8("收回端口 %1/tcp（只删这一条）").arg(p);
    case FirewallKind::Iptables:   return QString::fromUtf8("收回端口 %1/tcp（只删这一条，并保存）").arg(p);
    case FirewallKind::None:       return QString::fromUtf8("本机没有防火墙工具，无需收回端口 %1").arg(p);
    }
    return QString();
}
} // namespace Nas
