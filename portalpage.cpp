#include "portalpage.h"

#include "nasmodel.h"
#include "portalgate.h"
#include "portalwebserver.h"
#include "theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLayout>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QStandardPaths>
#include <QTableWidget>
#include <QUrl>
#include <QUrlQuery>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

static constexpr int kTopbarInset = 52;
static constexpr int kCardWidth = 300;
// 对外地址下拉框里的「自动」项
static constexpr const char *kAutoHost = "自动（每次启动重新挑）";

// ── 流式布局（Qt 官方 FlowLayout 的简化版）─────────────────────
// 卡片数量随扫描结果变，固定列数在窄窗口下会把卡片挤成一条，
// 所以按可用宽度排：放不下就换行。
class FlowLayout : public QLayout
{
public:
    explicit FlowLayout(QWidget *parent = nullptr, int margin = 0, int hSpacing = 10,
                        int vSpacing = 10)
        : QLayout(parent), m_hSpace(hSpacing), m_vSpace(vSpacing)
    {
        setContentsMargins(margin, margin, margin, margin);
    }
    ~FlowLayout() override
    {
        while (QLayoutItem *item = takeAt(0)) delete item;
    }

    void addItem(QLayoutItem *item) override { m_items.append(item); }
    int count() const override { return m_items.size(); }
    QLayoutItem *itemAt(int index) const override { return m_items.value(index); }
    QLayoutItem *takeAt(int index) override
    {
        return (index >= 0 && index < m_items.size()) ? m_items.takeAt(index) : nullptr;
    }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return doLayout(QRect(0, 0, width, 0), true); }
    void setGeometry(const QRect &rect) override
    {
        QLayout::setGeometry(rect);
        doLayout(rect, false);
    }
    QSize sizeHint() const override { return minimumSize(); }
    QSize minimumSize() const override
    {
        QSize s;
        for (const QLayoutItem *item : m_items)
            s = s.expandedTo(item->minimumSize());
        const QMargins m = contentsMargins();
        return s + QSize(m.left() + m.right(), m.top() + m.bottom());
    }

private:
    int doLayout(const QRect &rect, bool testOnly) const
    {
        const QMargins m = contentsMargins();
        const QRect eff = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
        int x = eff.x();
        int y = eff.y();
        int lineHeight = 0;
        for (QLayoutItem *item : m_items) {
            const QSize sz = item->sizeHint();
            if (x + sz.width() > eff.right() + 1 && lineHeight > 0) {
                x = eff.x();
                y += lineHeight + m_vSpace;
                lineHeight = 0;
            }
            if (!testOnly) item->setGeometry(QRect(QPoint(x, y), sz));
            x += sz.width() + m_hSpace;
            lineHeight = qMax(lineHeight, sz.height());
        }
        return y + lineHeight - rect.y() + m.bottom();
    }

    QList<QLayoutItem *> m_items;
    int m_hSpace;
    int m_vSpace;
};

// ─────────────────────────────────────────────────────────────

namespace {

QString elide(const QLabel *label, const QString &text, int width)
{
    return QFontMetrics(label->font()).elidedText(text, Qt::ElideRight, width);
}

QWidget *sectionTitle(const QString &text)
{
    auto *l = new QLabel(text);
    QFont f = l->font();
    f.setBold(true);
    l->setFont(f);
    return l;
}

} // namespace

PortalPage::PortalPage(QWidget *parent)
    : QWidget(parent)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, kTopbarInset, 0, 0);
    root->setSpacing(0);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // 与 NAS 页同一个决定：只给竖条（窗口最小宽度 1208，内容放得下）
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *content = new QWidget();
    auto *v = new QVBoxLayout(content);
    v->setContentsMargins(10, 8, 10, 10);
    v->setSpacing(10);
    scroll->setWidget(content);
    root->addWidget(scroll, 1);

    // 卡片外观（颜色只从 Theme 取）
    setStyleSheet(QString(
        "QFrame#portalCard, QFrame#metricCard {"
        "  background: %1; border: 1px solid %2; border-radius: 10px; }"
        "QFrame#portalCard:hover, QFrame#metricCard:hover { border-color: %3; }")
        .arg(Theme::surface().name(), Theme::border().name(), Theme::borderHi().name()));

    // ── 工具行 ──
    auto *tools = new QHBoxLayout();
    tools->setSpacing(8);
    auto *refresh = new QPushButton("刷新");
    refresh->setToolTip("重新扫描监听端口与资源（页面开着时每 10 秒也会自动刷新一次）");
    connect(refresh, &QPushButton::clicked, this, &PortalPage::refreshAll);
    tools->addWidget(refresh);

    m_udp = new QCheckBox("含 UDP");
    m_udp->setToolTip("默认只列 TCP 监听端口（服务入口基本都是 TCP）。"
                      "勾上后把已绑定的 UDP socket 也列出来，用 UDP 标签区分。");
    connect(m_udp, &QCheckBox::toggled, this, [this]() { refreshAll(); });
    tools->addWidget(m_udp);

    m_webOnly = new QCheckBox("只看网页服务");
    m_webOnly->setToolTip("只留下已知是 HTTP 的端口（以及手动卡片）。\n"
                          "网页版跟着这个设置走 —— 关掉它两边一起多出卡片。");
    // 默认开（配置里 [web] web_only，默认 true）。先设状态再接信号，
    // 否则构造期的 setChecked 会立刻写一次配置。
    m_webOnly->setChecked(m_data.store().webOnly());
    connect(m_webOnly, &QCheckBox::toggled, this, [this](bool on) {
        m_data.store().setWebOnly(on);
        m_data.store().save();
        rebuildCards();
    });
    tools->addWidget(m_webOnly);

    m_editBtn = new QPushButton("编辑卡片");
    m_editBtn->setToolTip("改名、加说明、隐藏不关心的端口，或者手写一张扫描不到的卡片");
    connect(m_editBtn, &QPushButton::clicked, this, &PortalPage::editCards);
    tools->addWidget(m_editBtn);

    tools->addStretch(1);
    m_status = new QLabel("扫描中…");
    m_status->setProperty("role", "mute");
    tools->addWidget(m_status);
    v->addLayout(tools);

    // ── 网页版：状态 + 复制地址 + 停掉 nginx 门户 ──
    auto *webRow = new QHBoxLayout();
    webRow->setSpacing(8);
    auto *hostLbl = new QLabel("对外地址");
    hostLbl->setProperty("role", "mute");
    webRow->addWidget(hostLbl);
    m_hostBox = new QComboBox();
    m_hostBox->setEditable(true);
    m_hostBox->setInsertPolicy(QComboBox::NoInsert);
    m_hostBox->setMinimumWidth(150);
    m_hostBox->setToolTip("卡片和网页版地址里用的 IP。多网卡（WiFi / 隧道 / 有线）时，"
                          "自动挑的那个可能不是你访问的那张 —— 在这里选对，或者直接输入。"
                          "\n选「自动」= 每次启动重新挑一个非回环 IPv4。");
    connect(m_hostBox, &QComboBox::currentTextChanged, this, [this](const QString &text) {
        if (m_hostUpdating) return;
        const QString h = text.trimmed();
        if (h.isEmpty()) return;
        m_data.store().setHost(h == QString::fromUtf8(kAutoHost) ? QString() : h);
        m_data.store().save();
        refreshAll();          // 卡片里的地址、网页版地址都跟着变
    });
    webRow->addWidget(m_hostBox);

    m_webStatus = new QLabel("网页版：启动中…");
    m_webStatus->setProperty("role", "mute");
    m_webStatus->setWordWrap(true);
    webRow->addWidget(m_webStatus, 1);

    m_webCopy = new QPushButton("复制网页版地址");
    m_webCopy->setProperty("role", "tool");
    connect(m_webCopy, &QPushButton::clicked, this, [this]() {
        copyToClipboard(m_web ? m_web->url() : QString());
    });
    webRow->addWidget(m_webCopy);

    m_webTakeover = new QPushButton("停掉 nginx 门户");
    m_webTakeover->setProperty("role", "tool");
    m_webTakeover->setToolTip("8088 被宿主上的 nginx 门户 pod（portal）占着时，"
                              "把它停掉并删除，8088 交给工具箱的网页版");
    connect(m_webTakeover, &QPushButton::clicked, this, &PortalPage::retireNginxPortal);
    webRow->addWidget(m_webTakeover);
    v->addLayout(webRow);

    m_hint = new QLabel();
    m_hint->setProperty("role", "mute");
    m_hint->setWordWrap(true);
    v->addWidget(m_hint);

    // ── 资源卡 ──
    auto *metrics = new QHBoxLayout();
    metrics->setSpacing(10);
    metrics->addWidget(makeMetricCard("CPU 占用", "采样区间内的平均占用",
                                      &m_cpuVal, &m_cpuDetail, &m_cpuBar));
    metrics->addWidget(makeMetricCard("内存", "已用 / 总量",
                                      &m_memVal, &m_memDetail, &m_memBar));
    metrics->addWidget(makeMetricCard("磁盘（最满的卷）", "本机的块设备挂载点",
                                      &m_diskVal, &m_diskDetail, &m_diskBar));
    v->addLayout(metrics);

    // ── 服务卡片 ──
    v->addWidget(sectionTitle("服务入口"));
    auto *hint2 = new QLabel("扫描的是本机正在监听的端口；名字与用途来自门户那份端口表，"
                             "表里没有的用进程名。卡片可以改名、隐藏、加手动项（「编辑卡片」）。");
    hint2->setProperty("role", "mute");
    hint2->setWordWrap(true);
    v->addWidget(hint2);

    m_cardHost = new QWidget();
    v->addWidget(m_cardHost);

    // ── 端口速查表 ──
    v->addWidget(sectionTitle("端口速查表"));
    m_table = new QTableWidget(0, 3);
    m_table->setHorizontalHeaderLabels({"端口", "用途", "说明"});
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
    m_table->verticalHeader()->hide();
    m_table->setAlternatingRowColors(true);
    v->addWidget(m_table);
    refreshPortTable();

    v->addStretch(1);

    // 定时刷新只在页面可见时跑
    m_timer = new QTimer(this);
    m_timer->setInterval(10000);
    connect(m_timer, &QTimer::timeout, this, &PortalPage::refreshAll);

    // 网页版：数据与这一页同源（同一个 PortalData），端口来自 portal.toml
    m_web = new PortalWebServer(&m_data, this);
    // 网页版上拖动排序会写进 portal.toml：这一页跟着重排，别让两处顺序不一样
    connect(m_web, &PortalWebServer::orderChanged, this, &PortalPage::refreshAll);
    if (m_data.store().webEnabled())
        m_web->start(m_data.store().webPort());   // 失败会自己重试，状态在 refreshWebUi 里说

    refreshAll();
}

QWidget *PortalPage::makeMetricCard(const QString &title, const QString &detailHint,
                                    QLabel **value, QLabel **detail, QProgressBar **bar)
{
    auto *card = new QFrame();
    card->setObjectName("metricCard");
    auto *lay = new QVBoxLayout(card);
    lay->setContentsMargins(12, 10, 12, 10);
    lay->setSpacing(6);

    auto *t = new QLabel(title);
    t->setProperty("role", "mute");
    lay->addWidget(t);

    auto *val = new QLabel("--");
    QFont vf = val->font();
    vf.setBold(true);
    vf.setPointSizeF(vf.pointSizeF() + 7.0);
    val->setFont(vf);
    lay->addWidget(val);

    auto *progress = new QProgressBar();
    progress->setRange(0, 100);
    progress->setValue(0);
    progress->setTextVisible(false);
    lay->addWidget(progress);

    auto *d = new QLabel(detailHint);
    d->setProperty("role", "mute");
    d->setWordWrap(true);
    lay->addWidget(d);

    *value = val;
    *detail = d;
    *bar = progress;
    return card;
}

void PortalPage::refreshPortTable()
{
    const QVector<Ports::PortNote> notes = Ports::portNotes();
    m_table->setRowCount(notes.size());
    for (int i = 0; i < notes.size(); ++i) {
        auto *p = new QTableWidgetItem(notes.at(i).portLabel);
        auto *n = new QTableWidgetItem(notes.at(i).name);
        auto *d = new QTableWidgetItem(notes.at(i).detail);
        p->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_table->setItem(i, 0, p);
        m_table->setItem(i, 1, n);
        m_table->setItem(i, 2, d);
    }
    m_table->verticalHeader()->setDefaultSectionSize(24);
}

void PortalPage::refreshAll()
{
    m_data.refresh(m_udp && m_udp->isChecked());
    // 打码 token / 是否可用：每次刷新重读（DSH 重启换 token 时这里能跟上）
    for (const Gate::Spec &spec : Gate::specs())
        m_gateInfo.insert(spec.port, Gate::tokenFor(spec.port));
    rebuildCards();
    refreshResources();
    refreshHint();
    refreshHostBox();
    refreshWebUi();

    int noOwner = 0;
    for (const Ports::Listener &l : m_data.listeners())
        if (l.pid <= 0) ++noOwner;
    setStatus(QString("扫描到 %1 个监听端口 · %2 张卡片%3")
                  .arg(m_data.listeners().size())
                  .arg(m_cardViews.size())
                  .arg(noOwner > 0 ? QString("（%1 个看不到归属进程）").arg(noOwner)
                                   : QString()));
}

void PortalPage::rebuildCards()
{
    m_rows = m_data.cards();
    // 已解锁的卡片：把 token 拼进地址（每次重建都重新拼，token 变了也不会用旧的）
    for (PortalCard &c : m_rows) {
        const QString tok = m_tokens.value(c.port);
        Gate::Spec spec;
        if (tok.isEmpty() || !Gate::specFor(c.port, &spec)) continue;
        QUrl u(c.url);
        QUrlQuery q(u);
        q.removeAllQueryItems(spec.query);
        q.addQueryItem(spec.query, tok);
        u.setQuery(q);
        c.url = u.toString();
    }

    m_cardViews.clear();
    for (const PortalCard &c : m_rows) {
        if (c.hidden) continue;
        if (m_webOnly && m_webOnly->isChecked() && !c.web && !c.manual) continue;
        m_cardViews << c;
    }

    if (m_cardHost) {
        if (auto *old = m_cardHost->layout()) {
            while (QLayoutItem *item = old->takeAt(0)) {
                if (QWidget *w = item->widget()) w->deleteLater();
                delete item;
            }
            delete old;
        }
        auto *flow = new FlowLayout(m_cardHost, 0, 10, 10);
        for (const PortalCard &c : m_cardViews)
            flow->addWidget(makeCard(c));
        if (m_cardViews.isEmpty()) {
            auto *empty = new QLabel("没有匹配的端口：换一下过滤条件，或者点「刷新」。");
            empty->setProperty("role", "mute");
            flow->addWidget(empty);
        }
    }
}

QWidget *PortalPage::makeCard(const PortalCard &v)
{
    auto *card = new QFrame();
    card->setObjectName("portalCard");
    card->setFixedWidth(kCardWidth);
    card->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);

    auto *lay = new QVBoxLayout(card);
    lay->setContentsMargins(12, 10, 12, 10);
    lay->setSpacing(6);

    auto *top = new QHBoxLayout();
    top->setSpacing(6);
    auto *name = new QLabel();
    QFont nf = name->font();
    nf.setBold(true);
    name->setFont(nf);
    name->setText(elide(name, v.name, kCardWidth - 110));
    name->setToolTip(v.name);
    top->addWidget(name, 1);

    auto *pill = new QLabel(QString("%1 %2").arg(v.protoText()).arg(int(v.port)));
    pill->setProperty("role", v.listening ? "pill" : "pill-warn");
    top->addWidget(pill, 0, Qt::AlignTop);
    lay->addLayout(top);

    auto *proc = new QLabel();
    proc->setProperty("role", "mute");
    const QString procText =
        v.listening ? QString("%1 · %2").arg(v.process.isEmpty() ? "归属未知" : v.process,
                                             v.binds.isEmpty() ? "-" : v.binds)
                    : QString("没有在监听（手动卡片）");
    proc->setText(elide(proc, procText, kCardWidth - 26));
    proc->setToolTip(procText + (v.cmdline.isEmpty() ? QString()
                                                     : QString("\n\n命令行：%1").arg(v.cmdline)));
    lay->addWidget(proc);

    auto *url = new QLabel();
    url->setProperty("role", "mute");
    url->setText(elide(url, v.url, kCardWidth - 26));
    url->setToolTip(v.url);
    url->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(url);

    // 需要 token 的卡片（DSH）：打码显示，锁着时给「解锁」
    Gate::Spec gateSpec;
    const bool gated = Gate::specFor(v.port, &gateSpec);
    const bool unlocked = gated && m_tokens.contains(v.port);
    if (gated) {
        const Gate::TokenInfo ti = m_gateInfo.value(v.port);
        auto *tk = new QLabel();
        tk->setProperty("role", "mute");
        QString text;
        if (unlocked)
            text = QString("token：%1").arg(m_tokens.value(v.port));
        else if (ti.ok)
            text = QString("token %1　输密码解锁").arg(ti.mask);
        else
            text = QString("token 不可用：%1").arg(ti.error);
        tk->setText(elide(tk, text, kCardWidth - 26));
        tk->setToolTip(text);
        tk->setTextInteractionFlags(Qt::TextSelectableByMouse);
        lay->addWidget(tk);
    }

    auto *btns = new QHBoxLayout();
    btns->setSpacing(6);
    auto *copy = new QPushButton("复制");
    copy->setProperty("role", "tool");
    copy->setToolTip("复制这个地址，粘到你自己电脑的浏览器里");
    connect(copy, &QPushButton::clicked, this, [this, u = v.url]() { copyToClipboard(u); });
    btns->addWidget(copy);

    if (gated && !unlocked) {
        // 锁着：不给「打开」（地址里还没有 token，打开只会看到 DSH 的拒绝页）
        auto *unlock = new QPushButton("解锁 token");
        unlock->setProperty("role", "tool");
        unlock->setToolTip(QString("输入当前用户（%1）的登录密码，拿回完整 token 后再打开")
                               .arg(m_data.store().gateUser()));
        connect(unlock, &QPushButton::clicked, this,
                [this, port = v.port]() { unlockToken(port); });
        btns->addWidget(unlock);
    } else {
        auto *open = new QPushButton("打开");
        open->setProperty("role", "tool");
        const bool canOpen = v.web || v.manual;
        open->setEnabled(canOpen);
        open->setToolTip(canOpen ? QString("交给本机浏览器打开；本机没有浏览器时会明确报错")
                                 : QString("端口表里这个端口不是网页服务，打开也没意义"));
        if (canOpen)
            connect(open, &QPushButton::clicked, this, [this, u = v.url]() { openUrl(u); });
        btns->addWidget(open);
    }

    auto *edit = new QPushButton("改卡片");
    edit->setProperty("role", "tool");
    edit->setToolTip("改名、加说明、隐藏，或者加手动卡片");
    connect(edit, &QPushButton::clicked, this, &PortalPage::editCards);
    btns->addWidget(edit);
    btns->addStretch(1);
    lay->addLayout(btns);

    QString tip = QString("%1\n%2").arg(v.name, v.note);
    if (!v.binds.isEmpty()) tip += QString("\n\n绑定：%1").arg(v.binds);
    if (v.uid >= 0) tip += QString("\nuid：%1").arg(v.uid);
    if (!v.cmdline.isEmpty()) tip += QString("\n命令行：%1").arg(v.cmdline);
    tip += QString("\n\n%1").arg(v.url);
    card->setToolTip(tip);
    return card;
}

void PortalPage::refreshWebUi()
{
    if (!m_webStatus) return;
    if (!m_web || !m_data.store().webEnabled()) {
        m_webStatus->setText("网页版：关掉了（portal.toml 里 [web] enabled = false）");
        m_webStatus->setStyleSheet("color:" + Theme::textMute().name());
        if (m_webCopy) m_webCopy->setEnabled(false);
        if (m_webTakeover) m_webTakeover->setVisible(false);
        return;
    }
    if (m_web->isListening()) {
        m_webStatus->setText(QString("网页版：%1 　（工具箱自带，不需要 nginx）")
                                 .arg(m_web->url()));
        m_webStatus->setStyleSheet("color:" + Theme::ok().name());
        if (m_webCopy) m_webCopy->setEnabled(true);
        if (m_webTakeover) m_webTakeover->setVisible(false);
    } else {
        m_webStatus->setText(QString("网页版没起来：%1 —— 端口 %2 大概被本机的 nginx 门户"
                                     "占着；每 5 秒自动重试，对方一停就接管。")
                                 .arg(m_web->lastError())
                                 .arg(m_web->port()));
        m_webStatus->setStyleSheet("color:" + Theme::warn().name());
        if (m_webCopy) m_webCopy->setEnabled(true);   // 地址先给出来，方便复制备用
        if (m_webTakeover) m_webTakeover->setVisible(true);
    }
}

// 对外地址下拉框：本机所有 IPv4 + 「自动」。可编辑，所以也能直接写域名/别名。
// 只在候选列表变了（插拔网卡、连上隧道）且用户没在编辑时重建，避免打字打到一半被清掉。
void PortalPage::refreshHostBox()
{
    if (!m_hostBox) return;
    const QStringList addrs = PortalData::detectAddresses();
    if (addrs != m_hostItems) {
        m_hostItems = addrs;
        m_hostUpdating = true;
        m_hostBox->clear();
        m_hostBox->addItem(QString::fromUtf8(kAutoHost));
        m_hostBox->addItems(addrs);
        m_hostUpdating = false;
    }
    m_hostUpdating = true;
    const QString configured = m_data.store().host();
    m_hostBox->setCurrentText(configured.isEmpty() ? QString::fromUtf8(kAutoHost) : configured);
    m_hostUpdating = false;
}

void PortalPage::refreshHint()
{
    if (!m_hint) return;
    QStringList parts;
    const QString browser = browserExecutable();
    if (!browser.isEmpty())
        parts << QString("本机浏览器：%1（「打开」能用）").arg(QFileInfo(browser).fileName());
    else if (!QStandardPaths::findExecutable("xdg-open").isEmpty())
        parts << "本机没有已知浏览器，但有 xdg-open（能不能打开要看它的配置）";
    else
        parts << "本机没有浏览器（也没有 xdg-open）：「打开」会明确报错，"
                 "用「复制」把地址粘到你自己电脑上";
    parts << QString("配置：%1").arg(QDir::toNativeSeparators(m_data.store().path()));
    m_hint->setText(parts.join(QString("　·　")));
}

void PortalPage::refreshResources()
{
    const PortalMetrics m = m_data.sampleMetrics();

    if (m.cpuValid) {
        m_cpuVal->setText(QString("%1%").arg(m.cpuPct));
        m_cpuBar->setValue(m.cpuPct);
    } else if (!m_cpuPending) {
        // 第一次只有基准，百分比要等下一个采样点：补一个 300ms 后的短采样，
        // 别让人盯着 "--" 等满 10 秒的定时器。
        m_cpuPending = true;
        QTimer::singleShot(300, this, &PortalPage::refreshResources);
    }
    m_cpuDetail->setText(QString("%1 核　负载 %2")
                             .arg(m.cores > 0 ? QString::number(m.cores) : QString("?"))
                             .arg(m.load.isEmpty() ? QString("--") : m.load));

    if (m.memTotal > 0) {
        m_memVal->setText(QString("%1%").arg(m.memPct));
        m_memBar->setValue(m.memPct);
        m_memDetail->setText(QString("已用 %1 / %2　可用 %3")
                                 .arg(PortalData::humanBytes(m.memTotal - m.memAvailable),
                                      PortalData::humanBytes(m.memTotal),
                                      PortalData::humanBytes(m.memAvailable)));
    }

    if (!m.vols.isEmpty()) {
        m_diskVal->setText(QString("%1%").arg(m.vols.first().pct));
        m_diskBar->setValue(m.vols.first().pct);
        QStringList lines;
        for (int i = 0; i < qMin(3, m.vols.size()); ++i)
            lines << QString("%1  %2%").arg(m.vols.at(i).mount).arg(m.vols.at(i).pct);
        m_diskDetail->setText(lines.join("\n"));
    } else {
        m_diskVal->setText("--");
        m_diskDetail->setText("没有找到块设备挂载点");
    }
}

// ── 编辑卡片 ─────────────────────────────────────────────────
void PortalPage::editCards()
{
    QDialog dlg(this);
    dlg.setWindowTitle("编辑服务卡片");
    dlg.resize(880, 520);
    auto *v = new QVBoxLayout(&dlg);

    auto *hint = new QLabel("名称/说明留空 = 用默认（已知端口名或进程名）。"
                            "「隐藏」只是不显示这张卡，端口还在扫；"
                            "「手动」= 端口没在监听也留着这张卡（服务停了或本来就只是外链）。");
    hint->setWordWrap(true);
    hint->setProperty("role", "mute");
    v->addWidget(hint);

    auto *table = new QTableWidget(0, 7);
    table->setHorizontalHeaderLabels({"端口", "协议", "名称", "地址", "说明", "隐藏", "手动"});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    table->verticalHeader()->hide();
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setColumnWidth(2, 170);
    v->addWidget(table, 1);

    auto fill = [&](const QVector<PortalCard> &rows) {
        table->setRowCount(rows.size());
        for (int i = 0; i < rows.size(); ++i) {
            const PortalCard &c = rows.at(i);

            // "没有被覆盖时"的默认值：用来判断这一行到底改没改
            const Ports::KnownPort kp = Ports::knownPort(c.port);
            const QString defName =
                c.listening ? (kp.port != 0 ? kp.name
                                            : (c.process.isEmpty() ? QString("端口 %1").arg(int(c.port))
                                                                   : c.process))
                            : QString("手动卡片 %1").arg(int(c.port));
            QString defNote;
            if (c.listening)
                defNote = kp.port != 0 ? kp.purpose
                                       : (c.cmdline.isEmpty() ? QString("端口表里没有这个端口")
                                                              : c.cmdline);
            QString defUrl = QString("http://%1:%2").arg(m_data.host()).arg(int(c.port));
            for (const Ports::Listener &l : m_data.listeners())
                if (l.port == c.port && l.proto == c.proto) {
                    defUrl = Ports::urlFor(l, m_data.host());
                    break;
                }

            auto *pItem = new QTableWidgetItem(QString::number(int(c.port)));
            auto *protoItem = new QTableWidgetItem(c.protoText().toLower());
            auto *nameItem = new QTableWidgetItem(c.name == defName ? QString() : c.name);
            nameItem->setToolTip("留空 = " + defName);
            auto *urlItem = new QTableWidgetItem(c.url == defUrl ? QString() : c.url);
            urlItem->setToolTip("留空 = " + defUrl);
            auto *noteItem = new QTableWidgetItem(c.note == defNote ? QString() : c.note);
            noteItem->setToolTip("留空 = " + defNote);
            auto *hiddenItem = new QTableWidgetItem();
            hiddenItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            hiddenItem->setCheckState(c.hidden ? Qt::Checked : Qt::Unchecked);
            auto *manualItem = new QTableWidgetItem();
            manualItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            manualItem->setCheckState(c.manual ? Qt::Checked : Qt::Unchecked);

            table->setItem(i, 0, pItem);
            table->setItem(i, 1, protoItem);
            table->setItem(i, 2, nameItem);
            table->setItem(i, 3, urlItem);
            table->setItem(i, 4, noteItem);
            table->setItem(i, 5, hiddenItem);
            table->setItem(i, 6, manualItem);
        }
    };
    fill(m_rows);

    auto *btnRow = new QHBoxLayout();
    auto *addBtn = new QPushButton("新增手动卡片");
    connect(addBtn, &QPushButton::clicked, &dlg, [table]() {
        const int r = table->rowCount();
        table->insertRow(r);
        auto mk = [](const QString &text) { return new QTableWidgetItem(text); };
        table->setItem(r, 0, mk(""));
        table->setItem(r, 1, mk("tcp"));
        table->setItem(r, 2, mk(""));
        table->setItem(r, 3, mk(""));
        table->setItem(r, 4, mk(""));
        auto *h = new QTableWidgetItem();
        h->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
        h->setCheckState(Qt::Unchecked);
        table->setItem(r, 5, h);
        auto *mi = new QTableWidgetItem();
        mi->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
        mi->setCheckState(Qt::Checked);
        table->setItem(r, 6, mi);
        table->editItem(table->item(r, 0));
    });
    btnRow->addWidget(addBtn);

    auto *delBtn = new QPushButton("删除/隐藏选中");
    delBtn->setToolTip("手动的行直接删掉；扫描到的行改成「隐藏」（下次扫描还会回来）");
    connect(delBtn, &QPushButton::clicked, &dlg, [table]() {
        const QModelIndexList sel = table->selectionModel()->selectedRows();
        QList<int> rows;
        for (const QModelIndex &m : sel) rows << m.row();
        std::sort(rows.begin(), rows.end(), std::greater<int>());
        for (int r : rows) {
            auto *manualItem = table->item(r, 6);
            if (manualItem && manualItem->checkState() == Qt::Checked) {
                table->removeRow(r);
            } else if (auto *hiddenItem = table->item(r, 5)) {
                hiddenItem->setCheckState(Qt::Checked);
            }
        }
    });
    btnRow->addWidget(delBtn);

    auto *resetBtn = new QPushButton("全部恢复默认");
    connect(resetBtn, &QPushButton::clicked, &dlg, [this, &fill]() {
        m_data.store().setEdits({});
        m_data.store().save();
        m_data.refresh(false);
        rebuildCards();
        fill(m_data.cards());
    });
    btnRow->addWidget(resetBtn);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton("取消");
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto *okBtn = new QPushButton("保存");
    okBtn->setProperty("role", "primary");
    connect(okBtn, &QPushButton::clicked, &dlg, [this, table, &dlg]() {
        QVector<PortalCardEdit> edits;
        for (int r = 0; r < table->rowCount(); ++r) {
            bool ok = false;
            const uint port = table->item(r, 0) ? table->item(r, 0)->text().toUInt(&ok) : 0;
            if (!ok || port == 0 || port > 65535) {
                QMessageBox::warning(&dlg, "端口不对",
                                     QString("第 %1 行的端口「%2」不是 1-65535 的数字。")
                                         .arg(r + 1)
                                         .arg(table->item(r, 0) ? table->item(r, 0)->text()
                                                                : QString()));
                return;
            }
            const QString protoText = table->item(r, 1)
                                          ? table->item(r, 1)->text().trimmed().toLower()
                                          : QString("tcp");
            if (protoText != "tcp" && protoText != "udp") {
                QMessageBox::warning(&dlg, "协议不对",
                                     QString("第 %1 行的协议只能是 tcp 或 udp。").arg(r + 1));
                return;
            }

            PortalCardEdit e;
            e.port = static_cast<quint16>(port);
            e.proto = protoText == "udp" ? Ports::Proto::Udp : Ports::Proto::Tcp;
            e.name = table->item(r, 2) ? table->item(r, 2)->text().trimmed() : QString();
            e.url = table->item(r, 3) ? table->item(r, 3)->text().trimmed() : QString();
            e.note = table->item(r, 4) ? table->item(r, 4)->text().trimmed() : QString();
            e.hidden = table->item(r, 5) && table->item(r, 5)->checkState() == Qt::Checked;
            e.manual = table->item(r, 6) && table->item(r, 6)->checkState() == Qt::Checked;

            // 什么都没改就不落配置：否则配置文件里会冻住一整张默认值
            const bool changed = e.manual || e.hidden || !e.name.isEmpty()
                                 || !e.note.isEmpty() || !e.url.isEmpty();
            if (changed) edits << e;
        }
        m_data.store().setEdits(edits);
        if (!m_data.store().save()) {
            QMessageBox::warning(&dlg, "保存失败",
                                 QString("写不进 %1。").arg(m_data.store().path()));
        }
        dlg.accept();
    });
    btnRow->addWidget(okBtn);
    v->addLayout(btnRow);

    if (dlg.exec() == QDialog::Accepted) {
        m_data.reloadConfig();
        m_data.refresh(false);
        refreshAll();
        setStatus(QString("卡片配置已保存到 %1").arg(m_data.store().path()));
    }
}

// ── 动作 ─────────────────────────────────────────────────────
void PortalPage::copyToClipboard(const QString &text)
{
    if (text.isEmpty()) { setStatus("没有可复制的地址", true); return; }
    QGuiApplication::clipboard()->setText(text);
    setStatus(QString("已复制：%1").arg(text));
}

QString PortalPage::browserExecutable()
{
    static const char *candidates[] = {
        "firefox", "firefox-esr", "chromium", "chromium-browser", "google-chrome",
        "microsoft-edge", "epiphany", "falkon", "midori", "netsurf-gtk", "qutebrowser",
        "surf", "luakit"
    };
    for (const char *c : candidates) {
        const QString p = QStandardPaths::findExecutable(QString::fromLatin1(c));
        if (!p.isEmpty()) return p;
    }
    return QString();
}

void PortalPage::openUrl(const QString &url)
{
    // ① 有浏览器就直接起它，不经过 mime 数据库
    const QString browser = browserExecutable();
    if (!browser.isEmpty() && QProcess::startDetached(browser, { url })) {
        setStatus(QString("已用 %1 打开：%2").arg(QFileInfo(browser).fileName(), url));
        return;
    }

    // ② 退到 xdg-open，收它的 stderr —— 失败必须说出来
    const QString launcher = QStandardPaths::findExecutable("xdg-open");
    if (!launcher.isEmpty()) {
        auto *p = new QProcess(this);
        p->setProcessChannelMode(QProcess::MergedChannels);
        connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, p, url](int code, QProcess::ExitStatus status) {
                    const QString out = QString::fromUtf8(p->readAll()).trimmed();
                    if (code == 0 && status == QProcess::NormalExit) {
                        setStatus(QString("已交给 xdg-open：%1").arg(url));
                    } else {
                        QMessageBox::warning(
                            this, "打不开",
                            QString("xdg-open 没有成功（退出码 %1）。\n\n%2\n\n"
                                    "地址是：%3\n可以直接「复制」粘到你自己电脑的浏览器里。")
                                .arg(code)
                                .arg(out.isEmpty() ? QString("（它没有输出任何东西）") : out, url));
                    }
                    p->deleteLater();
                });
        p->start(launcher, { url });
        setStatus(QString("正在用 xdg-open 打开：%1").arg(url));
        return;
    }

    // ③ 什么都没有：把事实说全
    QMessageBox::warning(
        this, "这台机器没有浏览器",
        QString("这个容器里找不到任何浏览器，也没有 xdg-open：\n"
                "  · 常见浏览器：firefox / chromium / epiphany …（都没有）\n"
                "  · xdg-open：没有\n"
                "  · exo-open：%1\n\n"
                "要用「打开」，先给镜像装一个（例：dnf install firefox），再重建容器。\n"
                "不想装就用「复制」，把 %2 粘到你自己电脑的浏览器里。")
            .arg(QStandardPaths::findExecutable("exo-open").isEmpty()
                     ? QString("也没有") : QString("有，但它没有可启动的浏览器"),
                 url));
}

// ── 解锁 token（DSH 这类卡片）──────────────────────────────────
void PortalPage::unlockToken(quint16 port)
{
    Gate::Spec spec;
    if (!Gate::specFor(port, &spec)) return;
    const QString user = m_data.store().gateUser();
    bool ok = false;
    const QString pw = QInputDialog::getText(
        this, QString("解锁 %1 的 token").arg(int(port)),
        QString("输入当前用户（%1）的登录密码。\n密码只用于这一次校验，不会保存。").arg(user),
        QLineEdit::Password, QString(), &ok);
    if (!ok || pw.isEmpty()) return;

    QString err;
    if (!Gate::verifyPassword(user, pw, &err)) {
        QMessageBox::warning(this, "解锁失败", err);
        return;
    }
    const Gate::TokenInfo ti = Gate::tokenFor(port);
    if (!ti.ok) {
        QMessageBox::warning(this, "拿不到 token", ti.error);
        return;
    }
    m_tokens.insert(port, ti.token);
    m_gateInfo.insert(port, ti);
    rebuildCards();
    setStatus(QString("端口 %1 的 token 已解锁（本次运行有效）").arg(int(port)));
}

// ── 停掉宿主上的 nginx 门户（8088 让给工具箱）──────────────────
void PortalPage::runHostPodman(const QStringList &args,
                               const std::function<void(bool, const QString &)> &done)
{
    // 工具箱跑在容器里，podman 在宿主上。容器是 --privileged 且与宿主同 pid 命名
    // 空间，所以可以 nsenter 进宿主的 mount 命名空间再执行 —— 这样 podman 看到
    // 的是宿主的 /var/lib/containers 与 /run，而不是容器里那套空的。
    auto *p = new QProcess(this);
    p->setProcessChannelMode(QProcess::MergedChannels);
    p->setProperty("done", false);

    auto finish = [p, done](bool ok, const QString &out) {
        if (p->property("done").toBool()) return;
        p->setProperty("done", true);
        if (done) done(ok, out);
        p->deleteLater();
    };

    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [p, finish](int code, QProcess::ExitStatus st) {
                finish(st == QProcess::NormalExit && code == 0,
                       QString::fromUtf8(p->readAll()).trimmed());
            });
    connect(p, &QProcess::errorOccurred, this, [p, finish](QProcess::ProcessError) {
        const QString out = QString::fromUtf8(p->readAll()).trimmed();
        finish(false, out.isEmpty() ? QString("起不了 nsenter：%1").arg(p->errorString()) : out);
    });

    // 卡住超过 30 秒就掐掉：podman 正常不会这么久
    QTimer::singleShot(30000, p, [p]() {
        if (p->state() != QProcess::NotRunning) p->kill();
    });

    QStringList a{ "-t", "1", "-m", "--", "/usr/bin/podman" };
    a += args;
    p->start("nsenter", a);
}

void PortalPage::retireNginxPortal()
{
    if (m_web && m_web->isListening()) {
        setStatus("网页版已经在跑，不用再停 nginx");
        return;
    }
    const auto ans = QMessageBox::warning(
        this, "停掉 nginx 门户？",
        QString::fromUtf8(
            "8088 现在被本机的 nginx 门户占着（podman pod `portal`）。\n\n"
            "继续会在宿主上执行这两条：\n"
            "  podman pod stop portal\n"
            "  podman pod rm -f portal\n\n"
            "之后 8088 归工具箱的网页版（它每 5 秒重试一次，不用重启工具箱）。\n"
            "门户的文件 /home/cody/portal 不会被删，只是不再有服务在跑。"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (ans != QMessageBox::Yes) return;

    setStatus("正在停掉 nginx 门户…");
    runHostPodman({ "pod", "stop", "portal" },
                  [this](bool ok, const QString &out) {
        if (!ok) {
            QMessageBox::warning(this, "停不掉 nginx 门户",
                                 (out.isEmpty() ? QString("podman 没有输出") : out)
                                     + QString("\n\n可以手动跑：sudo podman pod stop portal"));
            setStatus("停 nginx 门户失败", true);
            return;
        }
        runHostPodman({ "pod", "rm", "-f", "portal" },
                      [this](bool ok2, const QString &out2) {
            QMessageBox::information(
                this, ok2 ? "nginx 门户已经写掉" : "停掉了，但删 pod 时报错",
                ok2 ? QString("pod `portal` 已停止并删除。网页版会在几秒内接管 8088：%1")
                          .arg(m_web ? m_web->url() : QString())
                    : QString("pod 已停，删除时报错：\n%1").arg(out2));
            setStatus(ok2 ? "已停掉 nginx 门户，等网页版接管 8088"
                          : "nginx 门户已停，但 pod 没删掉", !ok2);
            // 端口腾出来了：让服务器再试一次，并把状态刷新几次
            if (m_web) m_web->start(m_web->port());
            QTimer::singleShot(1200, this, &PortalPage::refreshWebUi);
            QTimer::singleShot(6000, this, &PortalPage::refreshWebUi);
        });
    });
}

void PortalPage::setStatus(const QString &text, bool bad)
{
    m_lastStatus = text;
    if (!m_status) return;
    m_status->setText(text);
    m_status->setStyleSheet(bad ? "color:" + Theme::bad().name()
                                : "color:" + Theme::textMute().name());
    m_status->setToolTip(text);
}

QString PortalPage::statusText() const
{
    return m_lastStatus;
}

QStringList PortalPage::cardTitles() const
{
    QStringList out;
    for (const PortalCard &c : m_cardViews) out << c.name;
    return out;
}

void PortalPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    refreshAll();
    if (m_timer) m_timer->start();
}

void PortalPage::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    if (m_timer) m_timer->stop();
}
