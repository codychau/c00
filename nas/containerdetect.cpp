#include "containerdetect.h"
#include <QFile>
#include <QFileInfo>
#include <unistd.h>
namespace Container {
namespace {
// 读符号链接的**原始**目标。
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
// 宿主的根挂在哪。/host 是本项目的约定（adminhelper 读 /host/etc/shadow、 NAS 页读宿主挂载表用的都是它）。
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
    const QString mountinfo = readTextFile(QStringLiteral("/proc/self/mountinfo"));
    static const char *const storageSigs[] = {
        "/containers/storage/",
        "/docker/overlay2",         // docker
        "/docker/containers/",
        "/kubepods",
        "/lxc/",
    };
    for (const QString &line : mountinfo.split(QLatin1Char('\n'))) {
        const int sep = line.indexOf(QLatin1String(" - "));
        if (sep < 0) continue;
        const QStringList left = line.left(sep).split(QLatin1Char(' '));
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
    const QString root = findHostRoot();
    i.hostVisible = !root.isEmpty();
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
