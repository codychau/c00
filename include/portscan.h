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
struct KnownPort
{
    quint16 port = 0;
    QString name;
    QString purpose;
    bool    web = false;
    QString path;
    QString scheme = QStringLiteral("http");
};
QVector<KnownPort> knownPorts();
KnownPort knownPort(quint16 port);
// 端口表里 DSH Web GUI 那一条的端口（表里没有 = 0）。
quint16 dshPort();
// 端口速查表：门户里那张表，界面上单独一节。
struct PortNote
{
    QString portLabel;
    QString name;
    QString detail;
};
QVector<PortNote> portNotes();
QString protoLabel(Proto p);
// 卡片上的地址：web 端口给 http(s)://host:port+path，其余只给 host:port。
QString urlFor(const Listener &l, const QString &host);
} // namespace Ports
#endif // PORTSCAN_H
