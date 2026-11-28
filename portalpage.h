#ifndef PORTALPAGE_H
#define PORTALPAGE_H

#include <QWidget>
#include <QVector>
#include <QStringList>

#include "portscan.h"
#include "portalconfig.h"

class QLabel;
class QPushButton;
class QCheckBox;
class QTimer;
class QVBoxLayout;
class QProgressBar;
class QTableWidget;
class QShowEvent;
class QHideEvent;

// ─────────────────────────────────────────────────────────────
//  服务门户
//
//  本机监听端口 → 卡片（这是主功能）；外加两个照门户搬过来的块：
//  顶部三张资源卡（CPU / 内存 / 磁盘）与底部的端口速查表。
//
//  设计上的两条硬约束：
//   · 卡片是"扫描出来的"，不是写死的清单 —— 所以端口表只用来给已知端口
//     起名字，不在表里的端口也必须出卡片（用进程名 + 端口号）；
//   · 扫描与资源都是只读的：这一页不启动、不停止、不改任何服务。
//     「打开」只是把 URL 交给浏览器，跑不跑得起来由机器上的浏览器决定。
// ─────────────────────────────────────────────────────────────
class PortalPage : public QWidget
{
    Q_OBJECT
public:
    explicit PortalPage(QWidget *parent = nullptr);

    // 离线探针用：卡片数与标题（不暴露内部结构）
    int cardCount() const { return m_cardViews.size(); }
    QStringList cardTitles() const;
    QString statusText() const;

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    struct CardView
    {
        quint16 port = 0;
        Ports::Proto proto = Ports::Proto::Tcp;
        QString name;
        QString note;
        QString url;
        QString process;
        QString binds;
        QString cmdline;
        int  uid = -1;
        bool web = false;
        bool known = false;
        bool listening = false;
        bool manual = false;
        bool hidden = false;
    };

    void refreshAll();          // 扫描 + 重建卡片 + 资源 + 状态
    void scanPorts();
    void rebuildCards();
    void refreshResources();
    void refreshPortTable();
    void refreshHint();

    QWidget *makeCard(const CardView &v);
    QWidget *makeMetricCard(const QString &title, const QString &unit,
                            QLabel **value, QLabel **detail, QProgressBar **bar);
    void editCards();

    void copyToClipboard(const QString &text);
    void openUrl(const QString &url);
    static QString localHost();
    static QString browserExecutable();   // 找不到返回空

    void setStatus(const QString &text, bool bad = false);

    PortalCardStore m_store;
    QVector<Ports::Listener> m_listeners;
    QVector<CardView> m_rows;        // 全部（含隐藏）—— 编辑对话框用它
    QVector<CardView> m_cardViews;   // 真正显示出来的

    QWidget *m_cardHost = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_hint = nullptr;
    QCheckBox *m_udp = nullptr;
    QCheckBox *m_webOnly = nullptr;
    QPushButton *m_editBtn = nullptr;

    QLabel *m_cpuVal = nullptr, *m_cpuDetail = nullptr;
    QLabel *m_memVal = nullptr, *m_memDetail = nullptr;
    QLabel *m_diskVal = nullptr, *m_diskDetail = nullptr;
    QProgressBar *m_cpuBar = nullptr, *m_memBar = nullptr, *m_diskBar = nullptr;

    QTableWidget *m_table = nullptr;
    QTimer *m_timer = nullptr;

    quint64 m_prevTotal = 0;
    quint64 m_prevIdle = 0;
    bool    m_havePrevCpu = false;
    QString m_lastStatus;
};

#endif // PORTALPAGE_H
