#include "containerdetect.h"

#include <QFile>
#include <QFileInfo>

#include <unistd.h>      // ::readlink —— 读 /proc/*/ns/* 那种 magic symlink 只能用它的原始返回

namespace Container {
namespace {

// 读符号链接的**原始**目标。
// 不能用 QFileInfo::symLinkTarget()：procfs 的 ns 链接目标是 "pid:[4026531836]"
// 这种不是路径的东西，Qt 会把它当成相对路径去规范化，返回
// "/proc/self/ns/pid:[4026531836]"（实测），比对就废了。
QString rawLinkTarget(const QString &path)
{
    char buf[128];
    const ssize_t n = ::readlink(QFile::encodeName(path).constData(), buf, sizeof(buf) - 1);
    if (n <= 0) return QString();
    buf[n] = '\0';
    return QString::fromUtf8(buf);
}

QString readTextFile(const QString &path, qint64 limit = 1 << 20)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return QString();
    return QString::fromUtf8(f.read(limit));
}

bool canOpenReadWrite(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadWrite))
        return false;
    f.close();
    return true;
}

// 宿主的根挂在哪。/host 是本项目的约定（adminhelper 读 /host/etc/shadow、
// NAS 页读宿主挂载表用的都是它）。列几个别的写法是因为别人打包时未必照
// 这个约定，但**必须有宿主的 /proc/1/mounts** 才算数 —— 光有个空目录
// /host 说明不了任何事，认成"看得到宿主"就等于撒了个更容易信的谎。
QString findHostRoot()
{
    const QStringList cands = { QStringLiteral("/host"),
                                QStringLiteral("/hostroot"),
                                QStringLiteral("/mnt/host") };
    for (const QString &p : cands)
        if (QFileInfo::exists(p + QStringLiteral("/proc/1/mounts")))
            return p;
    return QString();
}
}   // namespace

QString hostRootPath()
{
    return findHostRoot();
}

QString hostViewPath(const QString &path)
{
    if (path == QLatin1String("/host"))
        return QStringLiteral("/");
    if (path.startsWith(QLatin1String("/host/")))
        return path.mid(5);
    return path;
}

QString hostMountsText()
{
    const QString root = findHostRoot();
    const QStringList cands = {
        root.isEmpty() ? QString() : root + QStringLiteral("/proc/1/mounts"),
        QStringLiteral("/proc/mounts"),
    };
    for (const QString &p : cands) {
        if (p.isEmpty()) continue;
        const QString t = readTextFile(p);
        if (!t.isEmpty()) return t;
    }
    return QString();
}

Info detect()
{
    Info i;

    // ① 运行时自己在容器里留的标记：Podman 建容器时放 /run/.containerenv
    //    并设 container=podman；Docker 放 /.dockerenv。
    if (QFileInfo::exists(QStringLiteral("/run/.containerenv"))) {
        i.inContainer = true;
        i.runtime = QStringLiteral("Podman");
        i.evidence << QStringLiteral("/run/.containerenv 存在（Podman 留的）");
    }
    if (QFileInfo::exists(QStringLiteral("/.dockerenv"))) {
        i.inContainer = true;
        if (i.runtime == QStringLiteral("容器")) i.runtime = QStringLiteral("Docker");
        i.evidence << QStringLiteral("/.dockerenv 存在（Docker 留的）");
    }

    // ② container 环境变量：Podman / systemd-nspawn / LXC 都会设，值是运行时名。
    const QString envKind = qEnvironmentVariable("container").trimmed();
    if (!envKind.isEmpty()) {
        i.inContainer = true;
        if (i.runtime == QStringLiteral("容器"))
            i.runtime = envKind.compare(QLatin1String("docker"), Qt::CaseInsensitive) == 0
                            ? QStringLiteral("Docker")
                            : (envKind.compare(QLatin1String("podman"), Qt::CaseInsensitive) == 0
                                   ? QStringLiteral("Podman")
                                   : QStringLiteral("容器（%1）").arg(envKind));
        i.evidence << QStringLiteral("环境变量 container=%1").arg(envKind);
    }

    // ③ 我们自己的**根文件系统**就是容器存储里的那层 overlay。①② 都被抹掉时
    //    （自建启动脚本、K8s 里的容器）靠这条兜底。
    //    范围必须收窄到 "/" 那一行：笼统地看"挂载表里有没有 containers/storage"
    //    在宿主机上会误判 —— 实测宿主的 /proc/self/mountinfo 里就有 4 行
    //    容器 overlay（宿主本来就看得见它跑的容器的挂载），那样用户在宿主上
    //    直接跑反而会被警告"你在容器里"。宿主自己的根是
    //    `ext4 /dev/mapper/...`，容器里的根才是 lowerdir 指向存储目录的 overlay。
    const QString mountinfo = readTextFile(QStringLiteral("/proc/self/mountinfo"));
    static const char *const storageSigs[] = {
        "/containers/storage/",     // podman / containerd
        "/docker/overlay2",         // docker
        "/docker/containers/",
        "/kubepods",
        "/lxc/",
    };
    for (const QString &line : mountinfo.split(QLatin1Char('\n'))) {
        const int sep = line.indexOf(QLatin1String(" - "));
        if (sep < 0) continue;
        const QStringList left = line.left(sep).split(QLatin1Char(' '));
        // mountinfo 的字段： maj:min parent mountpoint propagation… 然后 " - fstype source opts"
        if (left.size() < 5 || left[4] != QLatin1String("/")) continue;
        const QString right = line.mid(sep + 3);
        for (const char *sig : storageSigs) {
            if (right.contains(QLatin1String(sig))) {
                i.inContainer = true;
                i.evidence << QStringLiteral("根文件系统是容器存储里的层（%1）")
                                  .arg(QLatin1String(sig));
                break;
            }
        }
        break;
    }

    if (i.inContainer && i.evidence.isEmpty())
        i.evidence << QStringLiteral("运行环境特征（没抓出具体是哪一条）");

    // 这台容器能看到宿主的多少 —— 决定哪几页的数据可信
    const QString root = findHostRoot();
    i.hostVisible = !root.isEmpty();

    // 与宿主共用 PID 命名空间（--pid=host）吗？决定虚机管理、服务门户这些
    // 能不能看到宿主上的进程。
    // 权威的做法是比两边的 ns inode 号，但实测读不动宿主的：/proc/1/ns/pid
    // 是 magic symlink，读别人的要 ptrace 权限，容器里 --privileged 也
    // Permission denied。所以按 inode 号本身判：Linux **初始** PID 命名空间
    // 的号就是 4026531836（宿主直接启动出来的那个），我们的号等于它，就是
    // 和宿主共用。宿主自己也是容器的情况下这条会偏保守（报成没共用），
    // 不会反过来把人骗了。
    const QString selfNs = rawLinkTarget(QStringLiteral("/proc/self/ns/pid"));
    const QString hostNs = root.isEmpty()
        ? QString() : rawLinkTarget(root + QStringLiteral("/proc/1/ns/pid"));
    i.sharesPidNamespace = (!hostNs.isEmpty() && selfNs == hostNs)
                           || selfNs == QLatin1String("pid:[4026531836]");

    i.kvmUsable = QFileInfo::exists(QStringLiteral("/dev/kvm"))
                  && canOpenReadWrite(QStringLiteral("/dev/kvm"));

    return i;
}

QStringList Info::caveats() const
{
    QStringList c;
    if (!inContainer) return c;

    // 只写这台容器实测拿不到的那些，没验证过的不写
    if (!hostVisible)
        c << QStringLiteral("看不到宿主机的磁盘与挂载表 —— NAS 页的分区列表、"
                            "存储管理、文件挂载列的是容器自己的设备");
    if (!sharesPidNamespace)
        c << QStringLiteral("没有证据表明与宿主机共用 PID 命名空间 —— 虚机管理、"
                            "服务门户、状态仪表列出来的多半是容器里的进程与端口");
    if (!kvmUsable)
        c << QStringLiteral("开不了 /dev/kvm —— 虚机起不来");
    if (!QFileInfo::exists(QStringLiteral("/run/systemd/system")))
        c << QStringLiteral("容器里没有 systemd —— 服务控制、开机启动没有对象可管");

    return c;
}

QString Info::detailText() const
{
    if (!inContainer) return QString();

    // 正文只说"别信什么"；凭什么判定放 evidenceText()（点开才看）。
    QString t = QStringLiteral("这个程序读到的是容器自己的磁盘、进程、端口，不是宿主机的。");

    const QStringList c = caveats();
    if (!c.isEmpty())
        t += QStringLiteral("\n\n· ") + c.join(QStringLiteral("\n· "));
    return t;
}

QString Info::evidenceText() const
{
    if (!inContainer) return QString();

    QString t;
    if (!evidence.isEmpty())
        t += QStringLiteral("判定依据：\n· ") + evidence.join(QStringLiteral("\n· "));
    t += QStringLiteral("\n\n要管宿主机，就在宿主机上直接跑这个程序，"
                        "或者按挂上宿主 /proc、/dev、/ 的方式起容器"
                        "（本项目的桌面容器就是那么起的）。");
    return t;
}

}   // namespace Container
