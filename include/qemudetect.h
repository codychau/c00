#ifndef QEMUDETECT_H
#define QEMUDETECT_H
#include <QString>
#include <QStringList>
#include <QVector>
// QEMU 虚机：认出来，并且能开关机 认的顺序（这是用户要的顺序）： ① 工具箱自己的虚机管理器（虚机管理页那套配置。
struct PortalVM
{
    QString name;
    QString source;
    bool    running = false;
    int     pid = 0;
    QString pidfile;
    QString monSock;
    QString qmpSock;
    QString diskPath;
    QStringList argv;
    int     vncPort = 0;
    int     webPort = 0;
    int     memMB = 0;
    int     cpu = 0;
    QVector<int> fwdPorts;
    QString blockStart;
    // 卡片键（与 portal.toml 的 order 一致）。
    QString key() const { return QStringLiteral("vm/") + name; }
    QString consoleUrl(const QString &host) const;
    QString stateText() const;
    QString noteText() const;
    QString sourceText() const;
    QString startReason() const;
};
namespace QemuVm {
// ①+②+③ 一起扫。vmsPath 空 = 用虚机管理器的默认位置（vms.toml）。
QVector<PortalVM> scan(const QString &vmsPath);
// 动作执行完让缓存过期（界面马上看到运行状态变了）。
void invalidate();
// 开机：argv（或 cmdOverride）→ 跑起来，3 秒内确认进程真出现了。
bool start(const PortalVM &vm, QString *error);
// 优雅关机：走 monitor / QMP 的 system_powerdown（等于按机箱电源键，客户机自己关）。
bool powerdown(const PortalVM &vm, QString *error);
// 强制停止：SIGTERM，5 秒没走就 SIGKILL（客户机里没保存的东西会丢，所以是"强制"）。
bool forceStop(const PortalVM &vm, QString *error);
// "a b 'c d'" → ["a","b","c d"]（界面里手写开机命令用，portal.toml 里也可以这么写）。
QStringList splitArgs(const QString &line);
// 反向：参数列表拼回一行（每项按需加引号），界面回显 / 配置文件里好看。
QString joinArgs(const QStringList &args);
} // namespace QemuVm
#endif // QEMUDETECT_H
