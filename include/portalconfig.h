#ifndef PORTALCONFIG_H
#define PORTALCONFIG_H
#include <QString>
#include <QVector>
#include "portscan.h"
// 服务门户卡片的手工覆盖项 扫描出来的卡片是"机器说了算"，但机器不知道你想叫它什么。
struct PortalCardEdit
{
    QString kind = QStringLiteral("port");
    quint16 port = 0;
    Ports::Proto proto = Ports::Proto::Tcp;
    QString name;
    QString note;
    bool hidden = false;
    bool manual = false;
    QString url;
    QString vmName;
    QStringList vmArgs;
};
class PortalCardStore
{
public:
    explicit PortalCardStore(const QString &configPath = QString());
    bool load();
    bool save() const;
    QString path() const { return m_path; }
    static QString defaultPath();
    const QVector<PortalCardEdit> &edits() const { return m_edits; }
    void setEdits(const QVector<PortalCardEdit> &edits) { m_edits = edits; }
    // 网页版（工具箱自己起的那个）。默认开、8088。只看网页服务：默认开。桌面页那个勾选框与网页版都跟着它。
    bool    webOnly() const { return m_webOnly; }
    void    setWebOnly(bool on) { m_webOnly = on; }
    // 网页版的标题（浏览器标签 + 页面大标题）。空 = 默认「服务门户」。
    QString webTitle() const { return m_webTitle; }
    void    setWebTitle(const QString &t) { m_webTitle = t.trimmed().left(60); }
    bool    webEnabled() const { return m_webEnabled; }
    quint16 webPort() const { return m_webPort; }
    // 对外地址：空 = 自动挑一个非回环 IPv4。多网卡（WiFi / 隧道 / 有线）时 自动挑的可能不是你能访问的那张，所以要能指定。
    QString host() const { return m_host; }
    void    setHost(const QString &h) { m_host = h.trimmed(); }
    void    setWeb(bool enabled, quint16 port) { m_webEnabled = enabled; m_webPort = port ? port : 8088; }
    // 解锁 token 用哪个"当前用户"的登录密码（默认 cody）。密码本身不存这里， 校验走宿主 /etc/shadow。
    QString gateUser() const { return m_gateUser; }
    void setGateUser(const QString &u) { m_gateUser = u.trimmed().isEmpty() ? QStringLiteral("cody") : u.trimmed(); }
    // 需要 token 解锁的卡片端口（配置里的 [gate] port）。没配返回 0，由 PortalData::gatePort() 认扫出来的 DSH。
    quint16 gatePort() const { return m_gatePort; }
    void    setGatePort(quint16 p) { m_gatePort = p; }
    // 卡片顺序（拖动排序的结果）。空 = 用默认顺序（在监听的在前面，按端口号）。
    const QStringList &order() const { return m_order; }
    void setOrder(const QStringList &order) { m_order = order; }
    const PortalCardEdit *find(quint16 port, Ports::Proto proto) const;
    const PortalCardEdit *findKind(const QString &kind) const;
    const PortalCardEdit *findVm(const QString &vmName) const;
    void upsert(const PortalCardEdit &edit);
    void remove(quint16 port, Ports::Proto proto);
    void removeKind(const QString &kind);
    void removeVm(const QString &vmName);
private:
    QString m_path;
    QVector<PortalCardEdit> m_edits;
    bool    m_webOnly = true;
    bool    m_webEnabled = true;
    quint16 m_webPort = 8088;
    QString m_host;
    QString m_webTitle;
    QString m_gateUser = QStringLiteral("cody");
    quint16 m_gatePort = 0;
    QStringList m_order;
};
#endif // PORTALCONFIG_H
