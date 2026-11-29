#ifndef PORTALPAGE_H
#define PORTALPAGE_H

#include <QWidget>
#include <QVector>
#include <QHash>
#include <QStringList>

#include <functional>

#include "portalgate.h"
#include "portalservice.h"
#include "portalconfig.h"

class QLabel;
class QComboBox;
class QSpinBox;
class QPushButton;
class QCheckBox;
class QTimer;
class QVBoxLayout;
class QProgressBar;
class QTableWidget;
class QShowEvent;
class QHideEvent;
class PortalWebServer;

// ─────────────────────────────────────────────────────────────
//  服务门户（桌面页）
//
//  本机监听端口 → 卡片（主功能）；顶部三张资源卡、底部端口速查表，
//  外加网页版的状态与开关（网页版本身是 PortalWebServer，数据同源）。
//
//  两条硬约束：
//   · 卡片是"扫描出来的"，不是写死的清单 —— 端口表只用来给已知端口起名字；
//   · 这一页只读：不启动、不停止、不改任何服务。唯一的例外是「停掉 nginx
//     门户」那个动作 —— 它销毁宿主上的一个 pod，所以必须走确认框，并且
//     把会跑的命令逐条列出来。
// ─────────────────────────────────────────────────────────────
class PortalPage : public QWidget
{
    Q_OBJECT
public:
    // configPath：portal.toml 的路径，空 = 默认（~/.config/ServerToolbox/portal.toml）。
    // 面板带 --config / daemon 模式都从这里进来。
    explicit PortalPage(const QString &configPath = QString(), QWidget *parent = nullptr);

    // 离线探针用
    int cardCount() const { return m_cardViews.size(); }
    QStringList cardTitles() const;
    QString statusText() const;

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void refreshAll();          // 扫描 + 重建卡片 + 资源 + 网页版状态
    void rebuildCards();
    void refreshResources();
    void refreshPortTable();
    void refreshHint();
    void refreshHostBox();
    void refreshWebUi();

    QWidget *makeCard(const PortalCard &v);
    QWidget *makeMetricCard(const QString &title, const QString &detailHint,
                            QLabel **value, QLabel **detail, QProgressBar **bar);
    // 单张卡片：改名/说明/地址/隐藏；动作卡片还能删
    void editCard(const PortalCard &v);
    // 新增卡片：端口卡片，或 IPMI / 关机 / 重启这些动作卡片
    void addCard();
    // 卡片上的「删除」：配置里的卡片从 portal.toml 删掉；扫出来的（真在监听）
    // 只能隐藏 —— 删不掉别人的服务。隐藏的卡片可以用「已隐藏 N 张」恢复。
    void deleteCard(const PortalCard &v);
    void restoreHiddenCards();
    int hiddenCardCount() const;
    // 端口速查表右键：按这一行直接建卡片（一行多个端口时列出/全部创建）
    void portTableMenu(const QPoint &pos);
    bool createCardFromNote(quint16 port, const QString &name,
                            const QString &note, bool quiet = false);
    // 输当前用户密码 → 换 token（只存在内存里，关掉程序就没了）
    void unlockToken(quint16 port);
    // 动作卡片的执行
    void queryIpmiStatus();
    void runIpmiAction(const QString &verb, const QString &label);
    void runFansMode(int mode, const QString &label);
    void runMinFan(int pct);
    void runProfile(int mode, const QString &label);
    void runHostAction(const QString &kind);
    // QEMU 虚机卡片的开关机（verb: start / stop / force），执行前确认
    void runVmAction(const QString &vmName, const QString &verb, const QString &label);

    void copyToClipboard(const QString &text);
    void openUrl(const QString &url);
    static QString browserExecutable();
    // 停掉宿主上的 nginx 门户 pod（要确认；命令逐条写进确认框）
    void retireNginxPortal();
    // 在宿主的 mount 命名空间里跑 podman（工具箱在容器里，podman 在宿主上）
    void runHostPodman(const QStringList &args,
                       const std::function<void(bool, const QString &)> &done);

    void setStatus(const QString &text, bool bad = false);

    PortalData m_data;
    PortalWebServer *m_web = nullptr;
    QVector<PortalCard> m_rows;        // 全部（含隐藏）—— 编辑对话框用它
    QVector<PortalCard> m_cardViews;   // 真正显示出来的
    QHash<quint16, QString> m_tokens;        // 已解锁的 token（端口 → token）
    QHash<quint16, Gate::TokenInfo> m_gateInfo;  // 打码/可用性，每次刷新重读

    QWidget *m_cardHost = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_hint = nullptr;
    QLabel *m_webStatus = nullptr;
    QComboBox *m_hostBox = nullptr;          // 对外地址（可编辑下拉框）
    QStringList m_hostItems;                 // 上一次的候选列表
    bool m_hostUpdating = false;             // 程序改下拉框时别触发保存
    QPushButton *m_webCopy = nullptr;
    QPushButton *m_webTakeover = nullptr;
    QCheckBox *m_udp = nullptr;
    QCheckBox *m_webOnly = nullptr;
    QPushButton *m_addBtn = nullptr;
    QPushButton *m_restoreBtn = nullptr;   // 「已隐藏 N 张」：把隐藏的卡片恢复出来
    QString m_ipmiSummary;           // 电源卡片上的状态行
    QString m_fansSummary;           // 风扇卡片上的状态行
    QString m_powerSummary;          // 功耗卡片上的状态行

    QLabel *m_cpuVal = nullptr, *m_cpuDetail = nullptr;
    QLabel *m_memVal = nullptr, *m_memDetail = nullptr;
    QLabel *m_diskVal = nullptr, *m_diskDetail = nullptr;
    QProgressBar *m_cpuBar = nullptr, *m_memBar = nullptr, *m_diskBar = nullptr;

    QTableWidget *m_table = nullptr;
    QTimer *m_timer = nullptr;
    bool m_cpuPending = false;
    QString m_lastStatus;
};

#endif // PORTALPAGE_H
