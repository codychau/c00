#ifndef MOUNTPAGE_H
#define MOUNTPAGE_H

#include <QWidget>
#include <QLabel>
#include <QTableWidget>
#include <QPushButton>
#include <QProcess>
#include <functional>

#include "nascontroller.h"
#include "nasmodel.h"

class MountPage : public QWidget
{
    Q_OBJECT

public:
    explicit MountPage(QWidget *parent = nullptr);

private slots:
    void refresh();
    void unmount();
    void onSelectionChanged();
    void onShareSelection();
    void editShare();      // 改：路径、可写、可见、认证模式
    void rightsShare();    // 调整赋权：只读↔读写、限定用户、目录属主、SELinux 标签
    void deleteShare();    // 删除共享

private:
    void runCmd(const QString &cmd, const QStringList &args,
                std::function<void(const QString &)> cb);

    // 当前选中的共享（读出来的那一份，行索引对得上）。没有选中返回 nullptr。
    const Nas::SmbShareInfo *selectedShare() const;
    // 整批的统一入口：确认 → 问密码（一次，整批共用）→ 交给控制器跑。
    // 与 NAS 页的 runPrivPlan 同一套判据（needsPriv / privLabel / promptSudoPassword
    // 都在控制器与 AdminHelper 里），这一页只负责把自己的措辞写在状态栏。
    void runPrivSteps(const QVector<NasController::Step> &steps, const QString &title);
    // 强确认：改/删主 smb.conf 的段要手输共享名。这一条改的是整台机器的共享入口，
    // 与 NAS 页改主 smb.conf 的 include 行是同一类动作（那一处也要求手输共享名）。
    bool strongConfirm(const QString &title, const QString &shareName);
    // 由"当前共享 + 界面上改成的样子"生成这一批命令。共享定义落在两处（片段 /
    // 主配置的段），两条形状不同，见 .cpp 的注释。目录赋权要有对象：[homes] 没有
    // 目录，chown/标签两条没有东西可改。
    QVector<NasController::Step> planForShare(const Nas::SmbShareInfo &sh,
                                              const Nas::SmbShare &ed,
                                              bool chownToUser, bool selinuxLabel);

    QTableWidget *m_table;        // 上表：按分区（挂载点）
    QTableWidget *m_shareTable;   // 下表：按 SMB 共享名
    QLabel *m_status;
    QPushButton *m_refreshBtn;
    QPushButton *m_unmountBtn;
    QPushButton *m_editBtn;
    QPushButton *m_rightsBtn;
    QPushButton *m_delBtn;

    NasController m_ctl;
    QVector<Nas::SmbShareInfo> m_shares;   // 与下表行号一一对应（refresh 整份重写）
    QString m_pendingTitle;                // 这一批是什么，跑完在状态栏点名
};

#endif // MOUNTPAGE_H
