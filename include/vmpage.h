#ifndef VMPAGE_H
#define VMPAGE_H

#include <QWidget>
#include <QLabel>
#include <QTableWidget>
#include <QPushButton>
#include <QTimer>
#include <QMap>
#include <QSet>
#include <QProcess>

#include "vmconfig.h"

class VMPage : public QWidget
{
    Q_OBJECT

public:
    explicit VMPage(QWidget *parent = nullptr);
    ~VMPage() override = default;

    // 供场景定时任务等外部调用（不弹交互对话框）
    bool startVMByName(const QString &name, bool quiet = true);
    bool stopVMByName(const QString &name, bool force = true, bool quiet = true);
    bool isVMRunning(const QString &name) const;

private slots:
    void addVM();
    void editVM(int row);
    void deleteVM();
    void startVM();
    void stopVM();
    void connectVNC();
    void refreshTable();
    void refreshStatus();
    void startAutoStartVMs();
    void onSelectionChanged();

private:
    bool startVMAt(int row, bool quiet);
    bool stopVMAt(int row, bool force, bool quiet);
    // VirtualBox 分支
    bool startVBoxVM(const VMConfig &vm, bool quiet);
    // 服务化执行: 写 /etc/systemd/system/vm-<名称>.service 并 systemctl start
    bool startVMAsService(const VMConfig &vm, const QStringList &args,
                          const QString &sockPath, bool quiet);
    bool stopVBoxVM(const VMConfig &vm, bool force, bool quiet);
    void saveConfig();
    void updateStartButton();
    void sendQemuPowerdown(const QString &vmName, const QString &sockPath);
    QString findVNCViewer() const;
    QString findRDPClient() const;
    QString qmpSocketPath(const QString &vmName) const;
    bool checkPermissionError(const QString &stderr);
    void configureQemuSudoers(const QString &vmName);
    // 虚机退出后倒数 10 秒关机主机（倒数期间点取消或按 Ctrl+C 即可留下）
    void showExitShutdownCountdown(const QString &vmName);

    VMConfigManager m_mgr;
    QTableWidget   *m_table;
    QLabel         *m_status;
    QPushButton    *m_addBtn;
    QPushButton    *m_editBtn;
    QPushButton    *m_deleteBtn;
    QPushButton    *m_startBtn;
    QPushButton    *m_vncBtn;
    QTimer         *m_statusTimer;
    QString         m_vncViewer;
    QString         m_rdpClient;

    // 跟踪运行的虚机进程，用于停止操作
    QMap<QString, QProcess*> m_runningProcs;

    // 上一次状态轮询时「运行中」的虚机名：服务化虚机没有 QProcess 可接
    // finished 信号，只能靠它两次轮询的差异发现「刚刚退出」。
    QSet<QString> m_knownRunning;
    bool m_shutdownCountdownActive = false;   // 同一时间只允许一个倒计时窗口
};

#endif // VMPAGE_H
