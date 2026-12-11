#ifndef PORTALCONFIG_H
#define PORTALCONFIG_H

#include <QString>
#include <QVector>

#include "portscan.h"

// ─────────────────────────────────────────────────────────────
//  服务门户卡片的手工覆盖项
//
//  扫描出来的卡片是"机器说了算"，但机器不知道你想叫它什么。所以这层只干
//  三件事：改名/补一句话、隐藏不想看的、以及加一条扫描不到的手动卡片
//  （服务停了、或者干脆是外链）。
//
//  存成 toml，与 scenes.toml 同一个目录（容器里是 /root/.config/ServerToolbox，
//  宿主上是 ~/c00-app/config，重建容器不丢）：
//      [[card]]
//      port = 63569
//      proto = "tcp"
//      name = "DSH 控制台"
//      note = "自己的会话"
//      hidden = false
//      manual = false
//      url = ""
//
//  网页版拖动卡片后的顺序也记在这里（顶层 `order`，键是 "tcp/8088" 这种）：
//      order = ["tcp/63569", "tcp/8088"]
//
//  同一份文件里还有网页版的设置（`[web]`）：
//      [web]
//      enabled = true
//      port = 8088
//      title = "家里的服务门户"   # 可选：浏览器标签 + 页面大标题
//
//  以及"要 token 的那张卡片"（`[gate]`，目前是 DSH Web GUI）：
//      [gate]
//      user = "cody"    # 解锁时校验谁的登录密码（宿主 /etc/shadow）
//      port = 3080      # 可选：DSH 的端口。不写 = 跟端口表里的 DSH Web GUI 走
// ─────────────────────────────────────────────────────────────
struct PortalCardEdit
{
    // "port" = 普通端口卡片；"ipmi" / "poweroff" / "reboot" = 特殊动作卡片
    // （没有端口，port 为 0，键就是 kind 本身）；"vm" = QEMU 虚机卡片
    //（键是 "vm/<虚机名>"，vmArgs 记着整条开机命令，虚机停了也能再开）
    QString kind = QStringLiteral("port");
    quint16 port = 0;
    Ports::Proto proto = Ports::Proto::Tcp;
    QString name;          // 空 = 用默认（已知端口名 / 进程名 / 虚机名）
    QString note;          // 空 = 用默认（已知用途 / 命令行）
    bool hidden = false;
    bool manual = false;   // 端口没在监听也要出卡片
    QString url;           // 手动卡片的外链；空 = http://<本机>:<端口>
    QString vmName;        // kind=="vm"：QEMU 的 -name 值
    QStringList vmArgs;    // kind=="vm"：整条开机命令（argv，第一项是程序）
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

    // 网页版（工具箱自己起的那个）。默认开、8088。
    // 只看网页服务：默认开。桌面页那个勾选框与网页版都跟着它
    bool    webOnly() const { return m_webOnly; }
    void    setWebOnly(bool on) { m_webOnly = on; }

    // 网页版的标题（浏览器标签 + 页面大标题）。空 = 默认「服务门户」。
    QString webTitle() const { return m_webTitle; }
    void    setWebTitle(const QString &t) { m_webTitle = t.trimmed().left(60); }

    bool    webEnabled() const { return m_webEnabled; }
    quint16 webPort() const { return m_webPort; }
    // 对外地址：空 = 自动挑一个非回环 IPv4。多网卡（WiFi / 隧道 / 有线）时
    // 自动挑的可能不是你能访问的那张，所以要能指定。
    QString host() const { return m_host; }
    void    setHost(const QString &h) { m_host = h.trimmed(); }
    void    setWeb(bool enabled, quint16 port) { m_webEnabled = enabled; m_webPort = port ? port : 8088; }

    // 解锁 token 用哪个"当前用户"的登录密码（默认 cody）。密码本身不存这里，
    // 校验走宿主 /etc/shadow。
    QString gateUser() const { return m_gateUser; }
    void setGateUser(const QString &u) { m_gateUser = u.trimmed().isEmpty() ? QStringLiteral("cody") : u.trimmed(); }

    // 需要 token 解锁的卡片端口（DSH Web GUI）。端口不写死在代码里：
    // 配置里给了 [gate] port 就用它，没给就跟端口表里 DSH Web GUI 那一条走。
    quint16 gatePort() const { return m_gatePort ? m_gatePort : Ports::dshPort(); }
    void    setGatePort(quint16 p) { m_gatePort = p; }

    // 卡片顺序（拖动排序的结果）。空 = 用默认顺序（在监听的在前面，按端口号）。
    const QStringList &order() const { return m_order; }
    void setOrder(const QStringList &order) { m_order = order; }

    const PortalCardEdit *find(quint16 port, Ports::Proto proto) const;
    const PortalCardEdit *findKind(const QString &kind) const;
    const PortalCardEdit *findVm(const QString &vmName) const;   // kind=="vm" 按虚机名找
    void upsert(const PortalCardEdit &edit);      // 同一个 key 覆盖，否则追加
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
    quint16 m_gatePort = 0;      // 0 = 没配，跟端口表里的 DSH Web GUI 走
    QStringList m_order;
};

#endif // PORTALCONFIG_H
