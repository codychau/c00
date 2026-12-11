#include "portalconfig.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <toml++/toml.h>

#include <fstream>

namespace {

QString protoToText(Ports::Proto p)
{
    return p == Ports::Proto::Udp ? QStringLiteral("udp") : QStringLiteral("tcp");
}

Ports::Proto protoFromText(const QString &s)
{
    return s.compare("udp", Qt::CaseInsensitive) == 0 ? Ports::Proto::Udp : Ports::Proto::Tcp;
}

} // namespace

QString PortalCardStore::defaultPath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir + "/portal.toml";
}

PortalCardStore::PortalCardStore(const QString &configPath)
    : m_path(configPath.isEmpty() ? defaultPath() : configPath)
{
}

bool PortalCardStore::load()
{
    // 全部先回到默认值再读：load() 可能被"重新读一遍"调用（改完配置、网页版
    // 保存顺序后都会），字段只在文件里有时才赋值 —— 不重置的话，删掉的那一项
    // 会一直留着上一次的值（实测：把 host 从配置里删了，"自动"却还显示旧 IP）。
    m_edits.clear();
    m_order.clear();
    m_host.clear();
    m_webTitle.clear();
    m_webOnly = true;
    m_webEnabled = true;
    m_webPort = 8088;
    m_gateUser = QStringLiteral("cody");
    m_gatePort = 0;
    if (!QFileInfo::exists(m_path)) return true;

    try {
        const toml::table tbl = toml::parse_file(m_path.toStdString());

        // [web]：网页版的开关与端口。放在 card 数组的判空之前 ——
        // 只写了 [web]、还没写过任何卡片时，配置文件里没有 [[card]]，
        // 早退会把端口设置一起吞掉。
        if (const toml::table *web = tbl.get_as<toml::table>("web")) {
            if (auto *v = web->get("host"))
                m_host = QString::fromStdString(v->value_or("")).trimmed();
            if (auto *v = web->get("title"))
                m_webTitle = QString::fromStdString(v->value_or("")).trimmed().left(60);
            if (auto *v = web->get("web_only")) m_webOnly = v->value_or(true);
            if (auto *v = web->get("enabled")) m_webEnabled = v->value_or(true);
            if (auto *v = web->get("port")) {
                const int p = int(v->value_or(int64_t(8088)));
                if (p > 0 && p <= 65535) m_webPort = static_cast<quint16>(p);
            }
        }

        // 顺序：一层字符串数组，键是 "tcp/8088"
        m_order.clear();
        if (const toml::array *ord = tbl.get_as<toml::array>("order")) {
            for (const auto &el : *ord) {
                const QString key = QString::fromStdString(el.value_or(""));
                if (!key.isEmpty() && !m_order.contains(key)) m_order << key;
            }
        }

        // [gate]：解锁 token 用的"当前用户"
        if (const toml::table *gate = tbl.get_as<toml::table>("gate")) {
            if (auto *v = gate->get("user")) {
                const QString u = QString::fromStdString(v->value_or("cody")).trimmed();
                if (!u.isEmpty()) m_gateUser = u;
            }
            // 端口不写默认值：0 表示"没配，跟端口表里的 DSH Web GUI 走"
            if (auto *v = gate->get("port")) {
                const int p = int(v->value_or(int64_t(0)));
                if (p > 0 && p <= 65535) m_gatePort = static_cast<quint16>(p);
            }
        }

        const toml::node *arrNode = tbl.get("card");
        if (!arrNode || !arrNode->is_array()) return true;

        for (const auto &elem : *arrNode->as_array()) {
            const toml::table *t = elem.as_table();
            if (!t) continue;

            PortalCardEdit e;
            if (auto *v = t->get("kind"))
                e.kind = QString::fromStdString(v->value_or("port"));
            if (e.kind != "port" && e.kind != "ipmi" && e.kind != "fans"
                && e.kind != "power" && e.kind != "poweroff" && e.kind != "reboot"
                && e.kind != "vm")
                e.kind = QStringLiteral("port");
            if (auto *v = t->get("port"))
                e.port = static_cast<quint16>(v->value_or(int64_t(0)));
            if (e.kind == "port" && e.port == 0) continue;   // 端口卡片没端口就废
            if (auto *v = t->get("vm"))
                e.vmName = QString::fromStdString(v->value_or("")).trimmed();
            if (e.kind == "vm" && e.vmName.isEmpty()) continue;  // 虚机卡片没名字就废
            if (e.kind == "vm") {
                if (const toml::array *args = t->get_as<toml::array>("args")) {
                    for (const auto &el : *args) {
                        const QString a = QString::fromStdString(el.value_or(""));
                        if (!a.isEmpty()) e.vmArgs << a;
                    }
                }
            }
            if (auto *v = t->get("proto"))
                e.proto = protoFromText(QString::fromStdString(v->value_or("tcp")));
            if (auto *v = t->get("name"))
                e.name = QString::fromStdString(v->value_or(""));
            if (auto *v = t->get("note"))
                e.note = QString::fromStdString(v->value_or(""));
            if (auto *v = t->get("hidden"))
                e.hidden = v->value_or(false);
            if (auto *v = t->get("manual"))
                e.manual = v->value_or(false);
            if (auto *v = t->get("url"))
                e.url = QString::fromStdString(v->value_or(""));
            m_edits.append(e);
        }
    } catch (const toml::parse_error &) {
        m_order.clear();
        // 文件坏了就当没有覆盖项：卡片退回自动扫描，不能让一个手滑的字符
        // 把整页变成"读不出配置"。
        m_edits.clear();
        return false;
    }
    return true;
}

bool PortalCardStore::save() const
{
    toml::table root;
    toml::array cards;

    for (const PortalCardEdit &e : m_edits) {
        toml::table t;
        if (e.kind != "port") t.emplace("kind", e.kind.toStdString());
        t.emplace("port", int64_t(e.port));
        t.emplace("proto", protoToText(e.proto).toStdString());
        if (!e.name.isEmpty()) t.emplace("name", e.name.toStdString());
        if (!e.note.isEmpty()) t.emplace("note", e.note.toStdString());
        t.emplace("hidden", e.hidden);
        t.emplace("manual", e.manual);
        if (!e.url.isEmpty()) t.emplace("url", e.url.toStdString());
        if (e.kind == "vm") {
            t.emplace("vm", e.vmName.toStdString());
            toml::array args;
            for (const QString &a : e.vmArgs) args.push_back(a.toStdString());
            t.emplace("args", std::move(args));
        }
        cards.push_back(std::move(t));
    }
    if (!m_order.isEmpty()) {
        toml::array ord;
        for (const QString &k : m_order) ord.push_back(k.toStdString());
        root.emplace("order", std::move(ord));
    }

    toml::table gate;
    gate.emplace("user", m_gateUser.toStdString());
    // 只在真的配过端口时写回去：没配就留空，跟着端口表里的 DSH 走，
    // 否则"默认值"会被固化进配置，以后端口表改了也跟不过去。
    if (m_gatePort) gate.emplace("port", int64_t(m_gatePort));
    root.emplace("gate", std::move(gate));

    toml::table web;
    web.emplace("web_only", m_webOnly);
    web.emplace("enabled", m_webEnabled);
    web.emplace("port", int64_t(m_webPort));
    if (!m_host.isEmpty()) web.emplace("host", m_host.toStdString());
    if (!m_webTitle.isEmpty()) web.emplace("title", m_webTitle.toStdString());
    root.emplace("web", std::move(web));

    root.emplace("card", std::move(cards));

    QDir().mkpath(QFileInfo(m_path).absolutePath());
    std::ofstream ofs(m_path.toStdString());
    if (!ofs) return false;
    ofs << root << "\n";
    return true;
}

const PortalCardEdit *PortalCardStore::find(quint16 port, Ports::Proto proto) const
{
    for (const PortalCardEdit &e : m_edits)
        if (e.kind == "port" && e.port == port && e.proto == proto) return &e;
    return nullptr;
}

const PortalCardEdit *PortalCardStore::findKind(const QString &kind) const
{
    for (const PortalCardEdit &e : m_edits)
        if (e.kind == kind) return &e;
    return nullptr;
}

void PortalCardStore::upsert(const PortalCardEdit &edit)
{
    for (PortalCardEdit &e : m_edits) {
        const bool sameKind = e.kind == edit.kind;
        const bool samePort = e.kind == "port" && e.port == edit.port && e.proto == edit.proto;
        // 虚机卡片同 kind 还不够 —— 一台机器可以有很多台虚机，按虚机名区分
        const bool sameVm = e.kind == "vm" && e.vmName == edit.vmName;
        if (sameKind && (e.kind == "vm" ? sameVm
                                        : (e.kind != "port" || samePort))) {
            e = edit;
            return;
        }
    }
    m_edits.append(edit);
}

const PortalCardEdit *PortalCardStore::findVm(const QString &vmName) const
{
    for (const PortalCardEdit &e : m_edits)
        if (e.kind == "vm" && e.vmName == vmName) return &e;
    return nullptr;
}

void PortalCardStore::removeVm(const QString &vmName)
{
    for (int i = 0; i < m_edits.size(); ++i) {
        if (m_edits.at(i).kind == "vm" && m_edits.at(i).vmName == vmName) {
            m_edits.removeAt(i);
            return;
        }
    }
}

void PortalCardStore::removeKind(const QString &kind)
{
    for (int i = 0; i < m_edits.size(); ++i) {
        if (m_edits.at(i).kind == kind) {
            m_edits.removeAt(i);
            return;
        }
    }
}

void PortalCardStore::remove(quint16 port, Ports::Proto proto)
{
    for (int i = 0; i < m_edits.size(); ++i) {
        if (m_edits.at(i).port == port && m_edits.at(i).proto == proto) {
            m_edits.removeAt(i);
            return;
        }
    }
}
