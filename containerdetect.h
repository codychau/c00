#pragma once

#include <QString>
#include <QStringList>

// ─────────────────────────────────────────────────────────────
// 认一认自己是不是跑在容器里（Podman / Docker），以及这台容器能看到宿主的多少。
//
// 为什么要认：这个程序报的是"它看到的那台机器"—— lsblk、/proc/mounts、
// 监听端口、/dev/kvm。容器里这几样都可能是容器的，不是宿主机的，而界面
// 上一切看起来都很正常。这不是理论：实测容器里 /proc/mounts 的根是 overlay，
// 宿主的 / 与 /boot 根本不在表里，NAS 页于是把承载根分区的那块盘当成
// 可选分区摆了出来。
//
// 判定按证据来，不押单一信号：Podman 留 /run/.containerenv 并设
// container=podman，Docker 留 /.dockerenv，两边的挂载表里都写着各自的存储
// 路径。只认一条的话另一家就静默漏判 —— 而漏判的后果恰恰是"用户以为自己
// 看到的是宿主机"。
// ─────────────────────────────────────────────────────────────
namespace Container {

struct Info
{
    bool inContainer = false;
    QString runtime = QStringLiteral("容器");   // Podman / Docker / 容器（认不出哪家）
    QStringList evidence;                       // 凭什么说在容器里，逐条给用户看

    // 能看到宿主的多少。认不出的一律留 false，不猜 —— 猜成"看得到"更坏：
    // 用户会拿一份假数据当真。
    bool hostVisible = false;                   // 宿主根挂在 /host（本项目的约定）
    bool sharesPidNamespace = false;            // 有证据表明与宿主共用 PID 命名空间
    bool kvmUsable = false;                     // /dev/kvm 开着读写

    // 这台容器具体哪块不可信。空 = 没有已知的坑。
    QStringList caveats() const;
    // 弹窗正文里那句结论下面跟的东西：哪几块不可信
    QString detailText() const;
    // 「显示详情」里的东西：凭什么说在容器里 + 怎么做才对。
    // 判定依据不写在正文里 —— 正文要说的是"哪些功能别信"，
    // 凭什么判定属于"你凭什么这么说"，点开再看的人才是想看这个的。
    QString evidenceText() const;
};

Info detect();

// 宿主根挂在哪（"/host"；空 = 没挂）
QString hostRootPath();
// 宿主的挂载表文本：优先宿主的 /proc/1/mounts，读不到才退回本进程的
// /proc/mounts。容器里那份只有容器自己的挂载，直接读它会静默拿到错数据。
QString hostMountsText();
// 把容器视角的路径换回宿主视角（"/host/boot" -> "/boot"）
QString hostViewPath(const QString &path);
}
