#ifndef PORTSCAN_H
#define PORTSCAN_H
#include <QString>
#include <QStringList>
#include <QVector>
#include <QHash>
#include <QSet>
#include <QtGlobal>
// 本机监听端口探测（本文件只做数据，不碰界面） 为什么不用 ss / netstat / lsof：这个镜像里三个都没有，装一个就要动镜像。
namespace Ports {
enum class Proto { Tcp, Udp };
// 一条监听记录。同一端口如果同时绑在 0.0.0.0 与 :: 上， scan() 会合成一条，地址收在 binds 里。
struct Listener
{
    Proto    proto = Proto::Tcp;
    quint16  port = 0;
    QStringList binds;
    quint64  inode = 0;
    int      uid = -1;
    int      pid = -1;
    QString  process;
    QString  cmdline;
    QString  knownName;
    QString  purpose;
    bool     known = false;
    bool     web = false;
    QString  path;
    QString  scheme = QStringLiteral("http");
    int      rule = -1;   // 命中的规则下标（-1 = 没命中），速查表按它合并行
    QString bindText() const { return binds.join(QStringLiteral(" / ")); }
    QString key() const { return QString("%1/%2").arg(proto == Proto::Tcp ? "tcp" : "udp")
                                                    .arg(port); }
};
// /proc/net/tcp、tcp6、udp、udp6 的文本 → 监听项。TCP 只收 st=0A（LISTEN）；UDP 没有"监听"状态，已绑定的都收。
QVector<Listener> parseProcNet(const QString &text, Proto proto);
// 全机扫描（TCP 必查，UDP 可选），已按端口合并。
QVector<Listener> scan(bool includeUdp);
// 只把 wanted 里的 inode 反查成 pid（全量走一遍 /proc/*/fd 太贵，没必要）。
QHash<quint64, int> socketOwners(const QSet<quint64> &wanted);
// 进程识别规则：认的是进程（comm + 命令行），不是端口号 —— 写死端口号只能认出某一台机器。
struct PortRule
{
    QString name;
    QString purpose;
    QString processRe;
    QString cmdlineRe;
    quint16 portMin = 0;
    quint16 portMax = 0;
    bool    portOnly = false;
    bool    protoAny = true;
    Proto   proto = Proto::Tcp;
    bool    web = false;
    QString path;
    QString scheme = QStringLiteral("http");
};
// 规则库（进程规则在前，标准端口在后）。
const QVector<PortRule> &rules();
// 用进程名 / 命令行 / 端口认一条监听，认不出返回 nullptr。
const PortRule *matchRule(const QString &process, const QString &cmdline,
                          quint16 port, Proto proto);
// 扫出来的监听里 DSH Web GUI / bmc-ctl 的端口（没有 = 0），端口号不写死在别处。
quint16 dshPort(const QVector<Listener> &listeners);
quint16 bmcPort(const QVector<Listener> &listeners);
// 端口速查表的一行：由扫描结果生成，只列本机真在监听的端口。
struct PortNote
{
    QString portLabel;
    QString name;
    QString detail;
    QVector<quint16> ports;
    Proto   proto = Proto::Tcp;
    bool    matched = false;
    bool    loopbackOnly = false;
    QString process;
    int     pid = -1;
};
// 扫描结果 → 速查表的行（按规则合并，再按协议 + 端口排序）。
QVector<PortNote> tableFromScan(const QVector<Listener> &listeners);
QString protoLabel(Proto p);
// 卡片上的地址：web 端口给 http(s)://host:port+path，其余只给 host:port。
QString urlFor(const Listener &l, const QString &host);
} // namespace Ports
#endif // PORTSCAN_H
