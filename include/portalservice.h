#ifndef PORTALSERVICE_H
#define PORTALSERVICE_H

#include <QString>
#include <QVector>

#include "portscan.h"
#include "portalconfig.h"

// ─────────────────────────────────────────────────────────────
//  服务门户的数据层：扫描端口 → 卡片模型，外加一次资源采样。
//
//  桌面页与网页版**必须**看同一份判断（名字怎么起、哪些算 web、隐藏了谁），
//  否则同一个端口在两处显示不同的名字，用户会以为是两个服务。所以两边都
//  用这一层，页面只负责画。
//
//  单纯读 /proc，不发命令、不碰服务。
// ─────────────────────────────────────────────────────────────
struct PortalCard
{
    // "port" = 普通端口卡片；"ipmi" / "poweroff" / "reboot" = 动作卡片；
    // "vm" = QEMU 虚机卡片（可开关机）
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
    bool web = false;        // 已知是 HTTP/Web（决定「打开」给不给）
    bool known = false;      // 命中内置端口表；vm 卡 = 来自虚机管理的配置
    bool listening = false;  // 现在真在监听（vm 卡 = 真在运行）
    bool manual = false;
    bool hidden = false;
    // 地址指向别的机器 / 域名（外部网址）：本机当然不会监听它，
    // 界面上别当成"掉线的服务"报红，正常给「打开」就行。
    bool external = false;

    // kind=="vm" 专用：虚机名 / 状态行 / 来源行 / 控制台地址
    QString vmName;
    QString vmState;
    QString vmSource;
    QString consoleUrl;

    QString protoText() const { return Ports::protoLabel(proto); }
    // 排序用的稳定键（与 portal.toml 里的 order 一致）：端口卡 "tcp/8088"，
    // 动作卡就是 kind 本身（同一类只允许一张），虚机卡 "vm/<虚机名>"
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
    QVector<Vol> vols;      // 按占用从高到低；同一块设备只留一条

    QString error;          // 采样失败的一句话（正常为空）
};

class PortalData
{
public:
    explicit PortalData(const QString &configPath = QString());

    void reloadConfig();
    void refresh(bool includeUdp);        // 扫描端口并重建卡片
    PortalMetrics sampleMetrics();        // CPU 需要两次采样，第一次 cpuValid=false

    const QVector<PortalCard> &cards() const { return m_cards; }
    const QVector<Ports::Listener> &listeners() const { return m_listeners; }
    const PortalCardStore &store() const { return m_store; }
    PortalCardStore &store() { return m_store; }

    // 对外地址：配置指定了用它，否则自动挑一个非回环 IPv4
    QString host() const;
    static QString detectHost();          // 自动：第一个非回环 IPv4（找不到就 127.0.0.1）
    static QStringList detectAddresses(); // 下拉框候选：本机所有 IPv4（回环排最后）

    // 端口速查表的行：内置表 + 按本机环境现算的行（带内 IPMI 有没有、
    // 什么机型、QEMU 虚机的控制台/转发口）。桌面页和网页版都从这里取，
    // 两处不会各写一份。
    QVector<Ports::PortNote> notes();

    // QEMU 虚机卡片的动作：verb = "start" / "stop"（优雅，走 monitor）/
    // "force"（SIGTERM→SIGKILL）。会改变机器状态：调用方必须先确认，
    // 网页版还要输密码。桌面页与网页版共用这一个入口（行为一致）。
    bool vmAction(const QString &vmName, const QString &verb, QString *error);

    // 动作卡片的默认名字/说明（没在配置里覆盖时用）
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
