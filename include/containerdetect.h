#pragma once
#include <QString>
#include <QStringList>
// 认一认自己是不是跑在容器里（Podman / Docker），以及这台容器能看到宿主的多少。
namespace Container {
struct Info
{
    bool inContainer = false;
    QString runtime = QStringLiteral("容器");
    QStringList evidence;
    bool hostVisible = false;
    bool sharesPidNamespace = false;
    bool kvmUsable = false;
    // 这台容器具体哪块不可信。空 = 没有已知的坑。
    QStringList caveats() const;
    // 弹窗正文里那句结论下面跟的东西：哪几块不可信。
    QString detailText() const;
    // 「显示详情」里的东西：凭什么说在容器里 + 怎么做才对。
    QString evidenceText() const;
};
Info detect();
// 宿主根挂在哪（"/host"；空 = 没挂）。
QString hostRootPath();
// 宿主的挂载表文本：优先宿主的 /proc/1/mounts，读不到才退回本进程的 /proc/mounts。容器里那份只有容器自己的挂载，直接读它会静默拿到错数据。
QString hostMountsText();
// 把容器视角的路径换回宿主视角（"/host/boot" -> "/boot"）。
QString hostViewPath(const QString &path);
}
