#ifndef STORAGEDEVICEPAGE_H
#define STORAGEDEVICEPAGE_H
#include <QWidget>
#include <QLabel>
#include <QProgressBar>
#include <QTreeWidget>
#include <QPushButton>
#include <QProcess>
#include <QMap>
#include <QList>
#include <QPair>
#include <QSet>
#include <QStringList>
class QCheckBox;
class FormatDialog;
// 一个设备此刻的挂载实况。
struct MountInfo {
    bool    valid = false;
    QString source;
    QString target;
    QString fstype;
    QString options;
    QString owner;
    QString group;
    QString mode;
    bool    readOnly = false;
    bool    inFstab  = false;
    QString fsSpec;
    QString fstabOpts;
    qint64  total = 0;
    qint64  used  = 0;
    qint64  avail = 0;
    QStringList otherTargets;
};
// fstab 里的一条挂载记录。
struct FstabEntry {
    QString devPath;
    QString spec;
    QString target;
    QString fstype;
    QString opts;
    bool    autoMount = true;
};
// /etc/passwd 与 /etc/group 里挑出来的候选，填进「改属主」的下拉框。
struct Account { QString name; quint32 uid = 0; quint32 gid = 0; QString gecos; };
struct Group   { QString name; quint32 gid = 0; QStringList members; };
// 「改属主」的执行计划。
namespace MountOwner {
struct Plan {
    bool             valid   = false;
    QString          error;
    QString          method;
    QList<QStringList> steps;
    QStringList      rollback;
    QString          summary;
};
Plan buildPlan(const QString &fstype, const QString &device, const QString &target,
               const QString &currentOptions, const QString &who, quint32 uid,
               const QString &grp, quint32 gid, const QString &mode, bool recursive);
} // namespace MountOwner
class StorageDevicePage : public QWidget
{
    Q_OBJECT
public:
    explicit StorageDevicePage(QWidget *parent = nullptr);
    ~StorageDevicePage() override;
signals:
    // 向父页面（StoragePage）透传格式化状态。
    void formatProgress(int percent, const QString &status);
    void formatFinished(bool success);
private slots:
    void refresh();
    void onSelectionChanged();
    void showSmart();
    void showMountDialog();
    void showFormatDialog();
    void onFormatFinished(bool success);
    void onTreeContextMenu(const QPoint &pos);
    void onItemDoubleClicked(QTreeWidgetItem *item, int column);
private:
    void runCmd(const QString &cmd, const QStringList &args,
                std::function<void(const QString &)> cb);
    void buildTree(const QString &json);
    QTreeWidgetItem *addDevice(QTreeWidgetItem *parent,
                               const QString &name, const QString &size,
                               const QString &type, const QString &fstype,
                               const QString &mount);
    void setFormatRunning(bool running);
    void onFormatProgress(int percent, const QString &status);
    QMap<QString, MountInfo> collectMounts(const QList<FstabEntry> &fstabEntries) const;
    const MountInfo *findMount(QTreeWidgetItem *item) const;
    void  fillMountColumns(QTreeWidgetItem *item) const;
    void  applyMountTooltip(QTreeWidgetItem *item) const;
    void openMountDialog(QTreeWidgetItem *item);
    void unmountDevice(QTreeWidgetItem *item);
    void changeMountOwner(QTreeWidgetItem *item);
    void runSteps(const MountOwner::Plan &plan, std::function<void(bool, QString)> done);
    void showMountDetail(QTreeWidgetItem *item);
    QTreeWidget *m_tree;
    QLabel *m_status;
    QSet<QString> m_fstabDevices;
    QMap<QString, MountInfo> m_mounts;
    QPushButton *m_refreshBtn;
    QPushButton *m_smartBtn;
    QPushButton *m_mountBtn;
    QPushButton *m_formatBtn;
    QCheckBox   *m_hideLoopsCheck = nullptr;
    FormatDialog *m_formatDlg = nullptr;
    bool m_formatRunning = false;
    bool m_formatBackground = false;
};
#endif // STORAGEDEVICEPAGE_H
