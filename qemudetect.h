#ifndef QEMUDETECT_H
#define QEMUDETECT_H

#include <QString>
#include <QStringList>
#include <QVector>

// ─────────────────────────────────────────────────────────────
//  QEMU 虚机：认出来，并且能开关机
//
//  认的顺序（这是用户要的顺序）：
//   ① 工具箱自己的虚机管理器（虚机管理页那套配置，vms.toml）—— 名字、内存、
//      网卡、VNC 都在配置里，开机命令用 buildQemuArgs 现拼，永远跟着配置走。
//   ② 进程里扫 QEMU（qemu-system-*、qemu-kvm）—— 本机那些「不是工具箱建的」
//      实例（比如 shell 脚本起的）只能这样认：-name / -monitor / -qmp /
//      -pidfile / -vnc / -netdev hostfwd 都从命令行读出来，**整条命令记下来**，
//      关机之后卡片还在、还能按原样开机。
//   ③ websockify / noVNC 的命令行里写着「网页控制台端口 → VNC 端口」，用它给
//      卡片一个「打开」，不把某台机器上的 6090 写死在代码里。
//
//  开机 / 关机 / 强制停止都会改变机器状态：调用方（桌面页、网页版）必须先确认，
//  网页版还要输当前用户的密码（与 IPMI、主机关机同一套规则）。
//
//  应用跑在容器里时（c00 桌面就是这么跑的），宿主的根在 /host：路径都要映射，
//  宿主上的 qemu 二进制靠宿主的 ld.so + 宿主的库目录跑起来。宿主的 pid 命名空间
//  与容器共用（--pid=host），所以 /proc 里看得到宿主进程，kill() 也直接生效。
// ─────────────────────────────────────────────────────────────
struct PortalVM
{
    QString name;                  // -name 里的名字，或虚机管理配置里的名字
    QString source;                // "toolbox"（虚机管理器）/ "proc"（扫进程认出的）
    bool    running = false;
    int     pid = 0;

    QString pidfile;               // -pidfile
    QString monSock;               // -monitor unix:...（HMP，可以直接发命令）
    QString qmpSock;               // -qmp unix:...（要 qmp_capabilities 握手）
    QString diskPath;              // 系统盘（用来跟虚机管理的配置对上）
    QStringList argv;              // 整条命令行；关机后按它原样开机

    int     vncPort = 0;           // -vnc :11 → 5911
    int     webPort = 0;           // noVNC 网页控制台端口（从 websockify 认出）
    int     memMB = 0;
    int     cpu = 0;
    QVector<int> fwdPorts;         // -netdev hostfwd 转发出来的宿主端口

    QString blockStart;            // 不在门户里开机（root / 服务化）时的人话原因

    // 卡片键（与 portal.toml 的 order 一致）
    QString key() const { return QStringLiteral("vm/") + name; }
    QString consoleUrl(const QString &host) const;
    QString stateText() const;     // "运行中（pid …）· …" / "已停止"
    QString noteText() const;      // 卡片说明行
    QString sourceText() const;    // 这台虚机是怎么被认出来的
    QString startReason() const;   // 不能开机的人话原因（空 = 可以）
};

namespace QemuVm {

// ①+②+③ 一起扫。vmsPath 空 = 用虚机管理器的默认位置（vms.toml）。
QVector<PortalVM> scan(const QString &vmsPath);

// 动作执行完让缓存过期（界面马上看到运行状态变了）
void invalidate();

// 开机：argv（或 cmdOverride）→ 跑起来，3 秒内确认进程真出现了。
bool start(const PortalVM &vm, QString *error);

// 优雅关机：走 monitor / QMP 的 system_powerdown（等于按机箱电源键，客户机自己关）。
bool powerdown(const PortalVM &vm, QString *error);

// 强制停止：SIGTERM，5 秒没走就 SIGKILL（客户机里没保存的东西会丢，所以是"强制"）。
bool forceStop(const PortalVM &vm, QString *error);

// "a b 'c d'" → ["a","b","c d"]（界面里手写开机命令用，portal.toml 里也可以这么写）
QStringList splitArgs(const QString &line);

// 反向：参数列表拼回一行（每项按需加引号），界面回显 / 配置文件里好看
QString joinArgs(const QStringList &args);

} // namespace QemuVm

#endif // QEMUDETECT_H
