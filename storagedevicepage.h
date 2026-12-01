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

// 一个设备此刻的挂载实况。lsblk 只告诉我们「挂在哪儿」，
// 挂给谁（属主 / 组）、什么权限（rw / ro 与目录权限位）、还能写多少，
// 得从 /proc/mounts 的选项列 + statvfs + 挂载点目录本身凑齐。
struct MountInfo {
    bool    valid = false;

    QString source;       // /proc/mounts 第一列原样：/dev/sda1、/dev/mapper/vg-root、//srv/share
    QString target;       // 挂载点
    QString fstype;
    QString options;      // 完整挂载选项（含 " - " 之后的 super options）

    QString owner;        // 挂载点属主（谁能读写这块盘）
    QString group;
    QString mode;         // 挂载点权限位，如 0755
    bool    readOnly = false;

    bool    inFstab  = false;   // 出现在 /etc/fstab → 开机自动挂载
    QString fsSpec;             // fstab 第一列原样（UUID=… 或 /dev/…）
    QString fstabOpts;          // fstab 里的选项，和实际挂载选项并排看差异

    qint64  total = 0;          // 字节；statvfs 失败时为 0
    qint64  used  = 0;
    qint64  avail = 0;

    QStringList otherTargets;   // 同一设备还被挂到别处（bind、多路径）
};

// fstab 里的一条挂载记录。设备路径要解出来给「就绪」状态判定用，
// 第一列和选项原样留着给挂载详情，好把「fstab 里怎么写的」和
// 「实际挂上了什么选项」并排放在一起（两者不一致是家用服务器的常见问题）。
struct FstabEntry {
    QString devPath;      // 用 lsblk 的 UUID 映射解出来的 /dev/…，解不出为空
    QString spec;         // 第一列原样：UUID=… / LABEL=… / /dev/…
    QString target;       // 挂载点
    QString fstype;
    QString opts;         // 第四列
    bool    autoMount = true;   // noauto 的条目不参与「就绪」判定
};

// /etc/passwd 与 /etc/group 里挑出来的候选，填进「改属主」的下拉框
struct Account { QString name; quint32 uid = 0; quint32 gid = 0; QString gecos; };
struct Group   { QString name; quint32 gid = 0; QStringList members; };

// 「改属主」的执行计划。纯计算、不碰系统：走哪条路由文件系统类型决定
// （vfat/ntfs 这类靠重挂带 uid=，ext4/xfs 只能 chown），
// 单独摆出来才能拿真的挂载选项喂进去验证。
namespace MountOwner {

struct Plan {
    bool             valid   = false;
    QString          error;          // 不能改的原因（界面据此按住按钮）
    QString          method;         // "remount" / "chown"
    QList<QStringList> steps;        // 依次执行，每条不含 pkexec 前缀
    QStringList      rollback;       // 中途失败的补救（卸载成功但挂载失败要把盘挂回去）
    QString          summary;        // 原样写给用户看的「将要执行什么」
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
    // 向父页面（StoragePage）透传格式化状态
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

    // ── 挂载实况 ──
    QMap<QString, MountInfo> collectMounts(const QList<FstabEntry> &fstabEntries) const;
    const MountInfo *findMount(QTreeWidgetItem *item) const;
    void  fillMountColumns(QTreeWidgetItem *item) const;
    void  applyMountTooltip(QTreeWidgetItem *item) const;

    // ── 右键菜单动作 ──
    void openMountDialog(QTreeWidgetItem *item);
    void unmountDevice(QTreeWidgetItem *item);
    void changeMountOwner(QTreeWidgetItem *item);
    void runSteps(const MountOwner::Plan &plan, std::function<void(bool, QString)> done);
    void showMountDetail(QTreeWidgetItem *item);

    QTreeWidget *m_tree;
    QLabel *m_status;

    // fstab 中标记需要挂载的设备路径集合
    QSet<QString> m_fstabDevices;

    // 设备 → 挂载实况，键见 collectMounts() 的注释
    QMap<QString, MountInfo> m_mounts;

    // 后台格式化状态栏（控件在 StoragePage，这里只保留引用以更新按钮状态）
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
