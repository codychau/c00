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

    // 主板画板 + 折叠分组
    void syncBoard();                       // 把采集到的数据推送到画板
    void updateGroupHeaders();              // 折叠标题上的摘要
    void setGroupOpen(QPushButton *toggle, QWidget *body, bool open);
    QWidget *makeCollapsible(const QString &title, QWidget *body, bool collapsed,
                             QPushButton *&toggle);
    static double parseHumanSize(const QString &s);   // "31.2Gi" / "100G" -> 字节
    static double ratioOf(const QString &text);       // "12.3Gi / 31.2Gi" -> 使用率

    // smartctl 免密权限（借鉴 AI 方案：sudo -n smartctl）
    QString smartctlPath() const;                  // 查找当前系统的 smartctl 可执行文件
    bool hasPasswordlessSmartctl() const;          // 检测 sudo -n smartctl 是否可用
    bool setupSmartctlSudo(const QString &password); // 一次性写入 /etc/sudoers.d/smartctl
    void fetchDiskTemp(const QString &devName, int tableRow);

    // GPU 温度自动检测（列出 GPU0..GPUx，含型号与温度）
    void fetchGpuTemps();
    struct GpuInfo {
        QString slot;      // PCI 槽位，如 "03:00.0"
        QString model;
        QString temp;
        QString sclk;
        QString fan;    // 风扇转速 RPM（无风扇则为空）
        QString vram;   // 显存占用，如 "19.58 / 31.86 GiB"
        bool canLimit = false;  // 是否支持修改核心频率
        bool hasOd = false;     // 是否有 pp_od_clk_voltage（可设任意上限）
        QString devPath;        // /sys/class/drm/cardN/device 路径
        QStringList limitBands; // 档位行，如 "2: 2350Mhz"（含索引，写入 pp_dpm_sclk 用）
        QString stockMax;       // 出厂最高档（如 2350Mhz）
    };
    void readGpuTemperature(GpuInfo &g);          // 按 PCI 槽位读 hwmon 温度
    void checkGpuTools(GpuInfo &g);               // 检测能否限频并收集档位
    void limitGpuFreq(const GpuInfo &g, const QString &maxMhz);  // 写入频率上限
    void resetGpuFreq(const GpuInfo &g);          // 恢复默认（不限制）

    // NVIDIA 的卡不导出 amdgpu 那套 sysfs：PCI 设备下没有 hwmon 子目录，也没有
    // mem_info_vram_* / pp_od_clk_voltage。温度、显存这些只能问 nvidia-smi。
    // 早先只读 sysfs，所以 NVIDIA 上"卡认得出（走 lspci，不需要驱动）、数全空"。
    struct NvMetrics {
        QString temp;
        QString sclk;
        QString fan;
        QString vram;
    };
    // 解析 nvidia-smi 一次查询的输出（csv,noheader,nounits），按归一化后的槽位
    // 索引。没装 nvidia-smi 或输出不对时返回空表 —— 那时逐卡退回读 sysfs。
    static QHash<QString, NvMetrics> parseNvidiaSmi(const QString &csv);
    // "00000000:04:00.0" 和 "04:00.0" 归一成同一个槽位：nvidia-smi 给 8 位 PCI
    // 域、lspci 默认不给，不归一化就永远配不上对
    static QString pciSlotOf(const QString &busId);

    // 系统信息标签（常量先声明，供数组使用）
    static constexpr int kLineCount = 12;
    QLabel *m_labels[kLineCount];
    // 磁盘监控表格
    QTableWidget *m_diskTable;
    QLabel *m_diskStatus;
    QPushButton *m_tempBtn;
    QPushButton *m_shutdownBtn;
    QPushButton *m_restartBtn;
    // GPU 温度表格（GPU0..GPUx）
    QTableWidget *m_gpuTable;
    QList<GpuInfo> m_gpus; // 当前检测到的 GPU（右键菜单使用）
    QTimer *m_timer;
    bool m_disksInited = false;
    bool m_hasShown = false;
    bool m_smartSetupAsked = false; // 每会话只询问一次
    bool m_smartSetupDone = false;  // 免密已配置成功
    QHash<QString, QString> m_tempCache; // 设备 -> 上次温度，供刷新时保留

    QHash<int, QString> m_lineVals;      // 概览各行当前值，画板复用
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
