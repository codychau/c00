#ifndef PORTSCAN_H
#define PORTSCAN_H

#include <QString>
#include <QStringList>
#include <QVector>
#include <QHash>
#include <QSet>
#include <QtGlobal>

// ─────────────────────────────────────────────────────────────
//  本机监听端口探测（本文件只做数据，不碰界面）
//
//  为什么不用 ss / netstat / lsof：这个镜像里三个都没有（实测 command -v
//  全空），装一个就要动镜像。而端口本来就有内核账本可读：
//    /proc/net/tcp{,6}    TCP 监听 socket（st=0A）
//    /proc/net/udp{,6}    已绑定的 UDP socket
//    /proc/<pid>/fd       "socket:[inode]" 反查归属
//  这条路不依赖任何外部命令，也没有"发行版改输出格式"这件事。
//
//  解析函数（parseProcNet）是纯的，可以离线喂一段文本验证；
//  scan() 才真的去读文件。
// ─────────────────────────────────────────────────────────────
namespace Ports {

enum class Proto { Tcp, Udp };

// 一条监听记录。同一端口如果同时绑在 0.0.0.0 与 :: 上（很常见），
// scan() 会合成一条，地址收在 binds 里。
struct Listener
{
    Proto    proto = Proto::Tcp;
    quint16  port = 0;
    QStringList binds;      // 0.0.0.0 / 127.0.0.1 / :: / 10.126.126.2
    quint64  inode = 0;
    int      uid = -1;
    int      pid = -1;      // -1 = 看不到归属（非 root 时别人的 socket 就看不到）
    QString  process;       // /proc/<pid>/comm，如 nginx、python3
    QString  cmdline;       // 截断后的命令行，用于 tooltip

    // 已知端口表命中的名字 / 用途（没命中为空）
    QString  knownName;
    QString  purpose;
    bool     known = false;   // 命中已知表
    bool     web = false;     // 已知是 HTTP/Web（决定「打开」给不给）
    QString  path;            // 已知的落地路径（如 noVNC 的 /vnc.html?...）
    QString  scheme = QStringLiteral("http");

    QString bindText() const { return binds.join(QStringLiteral(" / ")); }
    QString key() const { return QString("%1/%2").arg(proto == Proto::Tcp ? "tcp" : "udp")
                                                    .arg(port); }
};

// /proc/net/tcp、tcp6、udp、udp6 的文本 → 监听项。
// TCP 只收 st=0A（LISTEN）；UDP 没有"监听"状态，已绑定的都收。
QVector<Listener> parseProcNet(const QString &text, Proto proto);

// 全机扫描（TCP 必查，UDP 可选），已按端口合并。
QVector<Listener> scan(bool includeUdp);

// 只把 wanted 里的 inode 反查成 pid（全量走一遍 /proc/*/fd 太贵，没必要）
QHash<quint64, int> socketOwners(const QSet<quint64> &wanted);

// ── 已知端口（门户那套名字与用途）──────────────────────────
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

// 端口表里 DSH Web GUI 那一条的端口（表里没有 = 0）。门户那张"要 token 的
// 卡片"默认认这个端口，配置里的 [gate] port 可以覆盖它 —— 端口只有这一处
// 算"知道"，别的地方不再重复写数字。
quint16 dshPort();

// 端口速查表：门户里那张表，界面上单独一节。
struct PortNote
{
    QString portLabel;   // "6090 / 6091 / 6092"（区间就写区间）
    QString name;
    QString detail;
};

QVector<PortNote> portNotes();

QString protoLabel(Proto p);
// 卡片上的地址：web 端口给 http(s)://host:port+path，其余只给 host:port
QString urlFor(const Listener &l, const QString &host);

} // namespace Ports

#endif // PORTSCAN_H
