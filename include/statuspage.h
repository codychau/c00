#ifndef STATUSPAGE_H
#define STATUSPAGE_H
#include <QWidget>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QProcess>
#include <QHash>
#include <QList>
#include <QVector>
#include <functional>
#include "motherboardwidget.h"
class QShowEvent;
class StatusPage : public QWidget
{
    Q_OBJECT
public:
    explicit StatusPage(QWidget *parent = nullptr);
private slots:
    void refresh();
    void fetchAllTemps();
    void onGpuContextMenu(const QPoint &pos);
    void onBoardPartClicked(const QString &id);
protected:
    void showEvent(QShowEvent *event) override;
private:
    void installWatchdog();
    void restoreKernelSettings();
    void runCmd(const QString &cmd, const QStringList &args,
                std::function<void(const QString &)> cb);
    void setLine(int row, const QString &val, const QString &suffix = QString());
    // 主板画板 + 折叠分组。
    void syncBoard();
    void updateGroupHeaders();
    void setGroupOpen(QPushButton *toggle, QWidget *body, bool open);
    QWidget *makeCollapsible(const QString &title, QWidget *body, bool collapsed,
                             QPushButton *&toggle);
    static double parseHumanSize(const QString &s);
    static double ratioOf(const QString &text);
    // smartctl 免密权限（借鉴 AI 方案：sudo -n smartctl）。
    QString smartctlPath() const;
    bool hasPasswordlessSmartctl() const;
    bool setupSmartctlSudo(const QString &password);
    void fetchDiskTemp(const QString &devName, int tableRow);
    // GPU 温度自动检测（列出 GPU0..GPUx，含型号与温度）。
    void fetchGpuTemps();
    struct GpuInfo {
        QString slot;
        QString model;
        QString temp;
        QString sclk;
        QString fan;
        QString vram;
        bool canLimit = false;
        bool hasOd = false;
        QString devPath;
        QStringList limitBands;
        QString stockMax;
    };
    void readGpuTemperature(GpuInfo &g);
    void checkGpuTools(GpuInfo &g);
    void limitGpuFreq(const GpuInfo &g, const QString &maxMhz);
    void resetGpuFreq(const GpuInfo &g);
    // NVIDIA 的卡不导出 amdgpu 那套 sysfs：PCI 设备下没有 hwmon 子目录。
    struct NvMetrics {
        QString temp;
        QString sclk;
        QString fan;
        QString vram;
    };
    // 解析 nvidia-smi 一次查询的输出（csv,noheader,nounits），按归一化后的槽位 索引。
    static QHash<QString, NvMetrics> parseNvidiaSmi(const QString &csv);
    // "00000000:04:00.0" 和 "04:00.0" 归一成同一个槽位：nvidia-smi 给 8 位 PCI 域、lspci 默认不给，不归一化就永远配不上对。
    static QString pciSlotOf(const QString &busId);
    static constexpr int kLineCount = 12;
    QLabel *m_labels[kLineCount];
    QTableWidget *m_diskTable;
    QLabel *m_diskStatus;
    QPushButton *m_tempBtn;
    QPushButton *m_shutdownBtn;
    QPushButton *m_restartBtn;
    QTableWidget *m_gpuTable;
    QList<GpuInfo> m_gpus;
    QTimer *m_timer;
    bool m_disksInited = false;
    bool m_hasShown = false;
    bool m_smartSetupAsked = false;
    bool m_smartSetupDone = false;
    QHash<QString, QString> m_tempCache;
    QHash<int, QString> m_lineVals;
    MotherboardWidget *m_board = nullptr;
    struct DiskRow {
        QString name, model, size, used, mount, temp;
        bool nvme = false;
        double fill = -1.0;
    };
    QVector<DiskRow> m_diskRows;
    QWidget *m_diskBody = nullptr;   QPushButton *m_diskToggle = nullptr;
    QWidget *m_gpuBody = nullptr;    QPushButton *m_gpuToggle = nullptr;
};
#endif // STATUSPAGE_H
