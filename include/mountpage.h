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
    void editShare();
    void rightsShare();
    void deleteShare();
private:
    void runCmd(const QString &cmd, const QStringList &args,
                std::function<void(const QString &)> cb);
    // 当前选中的共享（读出来的那一份，行索引对得上）。没有选中返回 nullptr。
    const Nas::SmbShareInfo *selectedShare() const;
    // 整批的统一入口：确认 → 问密码（一次，整批共用）→ 交给控制器跑。
    void runPrivSteps(const QVector<NasController::Step> &steps, const QString &title);
    // 强确认：改/删主 smb.conf 的段要手输共享名。
    bool strongConfirm(const QString &title, const QString &shareName);
    // 由"当前共享 + 界面上改成的样子"生成这一批命令。共享定义落在两处（片段 / 主配置的段），两条形状不同，见 .cpp 的注释。
    QVector<NasController::Step> planForShare(const Nas::SmbShareInfo &sh,
                                              const Nas::SmbShare &ed,
                                              bool chownToUser, bool selinuxLabel);
    QTableWidget *m_table;
    QTableWidget *m_shareTable;
    QLabel *m_status;
    QPushButton *m_refreshBtn;
    QPushButton *m_unmountBtn;
    QPushButton *m_editBtn;
    QPushButton *m_rightsBtn;
    QPushButton *m_delBtn;
    NasController m_ctl;
    QVector<Nas::SmbShareInfo> m_shares;
    QString m_pendingTitle;
};
#endif // MOUNTPAGE_H
