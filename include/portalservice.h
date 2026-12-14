#ifndef PORTALSERVICE_H
#define PORTALSERVICE_H
#include <QString>
#include <QVector>
#include "portscan.h"
#include "portalconfig.h"
// 服务门户的数据层：扫描端口 → 卡片模型，外加一次资源采样。
struct PortalCard
{
    QString kind = QStringLiteral("port");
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
    bool external = false;
    QString vmName;
    QString vmState;
    QString vmSource;
    QString consoleUrl;
    QString protoText() const { return Ports::protoLabel(proto); }
    // 排序用的稳定键（与 portal.toml 里的 order 一致）：端口卡 "tcp/8088"， 动作卡就是 kind 本身（同一类只允许一张）。
    QString key() const
    {
        if (kind == "vm") return QStringLiteral("vm/") + vmName;
        if (kind != "port") return kind;
        return QString("%1/%2").arg(protoText().toLower()).arg(int(port));
    }
    bool isSpecial() const { return kind != "port"; }
};
struct PortalMetrics
{
    bool cpuValid = false;
    int  cpuPct = 0;
    int  cores = 0;
    QString load;
    qint64 memTotal = 0;
    qint64 memAvailable = 0;
    int    memPct = 0;
    struct Vol { QString mount; int pct = 0; qint64 total = 0, free = 0; };
    QVector<Vol> vols;
    QString error;
};
class PortalData
{
public:
    explicit PortalData(const QString &configPath = QString());
    void reloadConfig();
    void refresh(bool includeUdp);
    PortalMetrics sampleMetrics();
    const QVector<PortalCard> &cards() const { return m_cards; }
    const QVector<Ports::Listener> &listeners() const { return m_listeners; }
    const PortalCardStore &store() const { return m_store; }
    PortalCardStore &store() { return m_store; }
    // 对外地址：配置指定了用它，否则自动挑一个非回环 IPv4。
    QString host() const;
    static QString detectHost();
    static QStringList detectAddresses();
    // 端口速查表的行：由扫描生成，只列本机真在监听的端口；IPMI 机型与虚机归属按机器现算。
    QVector<Ports::PortNote> notes();
    // 要 token 的卡片端口：配置里的 [gate] port 优先，没配就认扫出来的 DSH。
    quint16 gatePort() const;
    // QEMU 虚机卡片的动作：verb = "start" / "stop"（优雅，走 monitor）/ "force"（SIGTERM→SIGKILL）。
    bool vmAction(const QString &vmName, const QString &verb, QString *error);
    // 动作卡片的默认名字/说明（没在配置里覆盖时用）。
    static QString defaultSpecialName(const QString &kind);
    static QString defaultSpecialNote(const QString &kind);
    static QString humanBytes(qint64 bytes);
private:
    PortalCardStore m_store;
    QVector<Ports::Listener> m_listeners;
    QVector<PortalCard> m_cards;
    quint64 m_prevTotal = 0;
    quint64 m_prevIdle = 0;
    bool    m_havePrevCpu = false;
};
#endif // PORTALSERVICE_H
