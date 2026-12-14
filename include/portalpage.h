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
// 服务门户（桌面页） 本机监听端口 → 卡片（主功能）；顶部三张资源卡、底部端口速查表， 外加网页版的状态与开关（网页版本身是 PortalWebServer，数据同源）。
class PortalPage : public QWidget
{
    Q_OBJECT
public:
    // configPath：portal.toml 的路径，空 = 默认（~/.config/ServerToolbox/portal.toml）。
    explicit PortalPage(const QString &configPath = QString(), QWidget *parent = nullptr);
    // 离线探针用。
    int cardCount() const { return m_cardViews.size(); }
    QStringList cardTitles() const;
    QString statusText() const;
protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    void refreshAll();
    void rebuildCards();
    void refreshResources();
    void refreshPortTable();
    void refreshHint();
    void refreshHostBox();
    void refreshWebUi();
    QWidget *makeCard(const PortalCard &v);
    QWidget *makeMetricCard(const QString &title, const QString &detailHint,
                            QLabel **value, QLabel **detail, QProgressBar **bar);
    // 单张卡片：改名/说明/地址/隐藏；动作卡片还能删。
    void editCard(const PortalCard &v);
    // 新增卡片：端口卡片，或 IPMI / 关机 / 重启这些动作卡片。
    void addCard();
    // 卡片上的「删除」：配置里的卡片从 portal.toml 删掉；扫出来的（真在监听） 只能隐藏 —— 删不掉别人的服务。隐藏的卡片可以用「已隐藏 N 张」恢复。
    void deleteCard(const PortalCard &v);
    void restoreHiddenCards();
    int hiddenCardCount() const;
    // 端口速查表右键：按这一行直接建卡片（一行多个端口时列出/全部创建）。
    void portTableMenu(const QPoint &pos);
    bool createCardFromNote(quint16 port, Ports::Proto proto, const QString &name,
                            const QString &note, bool quiet = false);
    // 输当前用户密码 → 换 token（只存在内存里，关掉程序就没了）。
    void unlockToken(quint16 port);
    // 动作卡片的执行。
    void queryIpmiStatus();
    void runIpmiAction(const QString &verb, const QString &label);
    void runFansMode(int mode, const QString &label);
    void runMinFan(int pct);
    void runProfile(int mode, const QString &label);
    void runHostAction(const QString &kind);
    // QEMU 虚机卡片的开关机（verb: start / stop / force），执行前确认。
    void runVmAction(const QString &vmName, const QString &verb, const QString &label);
    void copyToClipboard(const QString &text);
    void openUrl(const QString &url);
    static QString browserExecutable();
    // 停掉宿主上的 nginx 门户 pod（要确认；命令逐条写进确认框）。
    void retireNginxPortal();
    // 在宿主的 mount 命名空间里跑 podman（工具箱在容器里，podman 在宿主上）。
    void runHostPodman(const QStringList &args,
                       const std::function<void(bool, const QString &)> &done);
    void setStatus(const QString &text, bool bad = false);
    PortalData m_data;
    PortalWebServer *m_web = nullptr;
    QVector<PortalCard> m_rows;
    QVector<PortalCard> m_cardViews;
    QHash<quint16, QString> m_tokens;
    QHash<quint16, Gate::TokenInfo> m_gateInfo;
    QWidget *m_cardHost = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_hint = nullptr;
    QLabel *m_webStatus = nullptr;
    QComboBox *m_hostBox = nullptr;
    QStringList m_hostItems;
    bool m_hostUpdating = false;
    QPushButton *m_webCopy = nullptr;
    QPushButton *m_webTakeover = nullptr;
    QCheckBox *m_udp = nullptr;
    QCheckBox *m_webOnly = nullptr;
    QPushButton *m_addBtn = nullptr;
    QPushButton *m_restoreBtn = nullptr;
    QString m_ipmiSummary;
    QString m_fansSummary;
    QString m_powerSummary;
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
