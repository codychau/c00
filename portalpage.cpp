#include "portalpage.h"

#include "nasmodel.h"
#include "portalgate.h"
#include "portalactions.h"
#include "portalwebserver.h"
#include "qemudetect.h"
#include "theme.h"
#include "vmconfig.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLayout>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QShowEvent>
#include <QSpinBox>
#include <QStandardItemModel>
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

PortalPage::PortalPage(const QString &configPath, QWidget *parent)
    : QWidget(parent), m_data(configPath)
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

    m_addBtn = new QPushButton("新增卡片");
    m_addBtn->setToolTip("加一张手动卡片（端口 / 外链），或者 IPMI、关机、重启这些动作卡片");
    connect(m_addBtn, &QPushButton::clicked, this, &PortalPage::addCard);
    tools->addWidget(m_addBtn);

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
                             "表里没有的用进程名。卡片可以改名、隐藏、删除（真在监听的端口"
                             "删除 = 不显示，不会停服务），也可以加手动项（「新增卡片」）。");
    hint2->setProperty("role", "mute");
    hint2->setWordWrap(true);
    v->addWidget(hint2);

    m_restoreBtn = new QPushButton();
    m_restoreBtn->setProperty("role", "tool");
    m_restoreBtn->setToolTip("隐藏的卡片不在网格里显示（包括「编辑」里勾了隐藏的）。"
                             "点一下把这些卡片全部恢复出来。");
    connect(m_restoreBtn, &QPushButton::clicked, this, &PortalPage::restoreHiddenCards);
    m_restoreBtn->hide();
    v->addWidget(m_restoreBtn, 0, Qt::AlignLeft);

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
    // 右键按这一行建卡片：速查表里的端口本来就是「点了想用」的入口，
    // 还要先去别处手填一遍端口号就太绕了。
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    m_table->setToolTip("右键任意一行：直接按这一行的端口创建卡片"
                        "（一行多个端口时会列出来）");
    connect(m_table, &QWidget::customContextMenuRequested,
            this, &PortalPage::portTableMenu);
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
    // 行来自 PortalData::notes()：内置表 + 按本机环境现算的「带内 IPMI」
    const QVector<Ports::PortNote> notes = m_data.notes();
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

// 「6080 / 6081」「33901-33903」这种端口标签 → 具体的端口列表。
// 速查表一行可能是好几个端口（虚机的三个控制台、RDP 的转发段），右键建卡片
// 得知道到底建哪几个。
static QVector<quint16> portsInLabel(const QString &label)
{
    QVector<quint16> out;
    static const QRegularExpression re(QStringLiteral("(\\d{1,5})(?:\\s*[-~]\\s*(\\d{1,5}))?"));
    QRegularExpressionMatchIterator it = re.globalMatch(label);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        int a = m.captured(1).toInt();
        int b = m.captured(2).isEmpty() ? a : m.captured(2).toInt();
        if (b < a) std::swap(a, b);
        if (b - a > 64) b = a;         // 手写的标签别一次展开成上千张卡片
        for (int p = qMax(a, 1); p <= b && p <= 65535; ++p) out << quint16(p);
    }
    return out;
}

// 按速查表的一行建卡片：名字与说明都用表里的，manual=true 保证服务没在跑
// 的时候卡片也还在（表里有些端口本来就是「备用 / 临时」的）。
bool PortalPage::createCardFromNote(quint16 port, const QString &name,
                                    const QString &note, bool quiet)
{
    if (port == 0) return false;
    PortalCardEdit e;
    e.kind = QStringLiteral("port");
    e.port = port;
    e.proto = Ports::Proto::Tcp;
    e.manual = true;
    e.name = name;
    e.note = note;
    m_data.store().upsert(e);
    if (!m_data.store().save()) {
        QMessageBox::warning(this, "保存失败",
                             QString("写不进 %1。").arg(m_data.store().path()));
        return false;
    }
    if (quiet) return true;
    refreshAll();
    setStatus(QString("已从速查表创建卡片：%1（%2/TCP）").arg(name).arg(port));
    return true;
}

// 速查表右键菜单：一行一个端口就直接建，一行多个端口就列出来（可单选也可全部）
void PortalPage::portTableMenu(const QPoint &pos)
{
    // 卡片已经有了（不管是扫出来的还是手动加的）就只给「编辑」，别再建一张同键的
    auto existing = [this](quint16 port) -> const PortalCard * {
        for (const PortalCard &c : m_rows)
            if (!c.isSpecial() && c.port == port) return &c;
        return nullptr;
    };

    QMenu menu(this);
    const QVector<Ports::PortNote> notes = m_data.notes();
    const QModelIndex idx = m_table->indexAt(pos);
    const bool onRow = idx.isValid() && idx.row() >= 0 && idx.row() < notes.size();

    QString noteName, noteDetail;
    QVector<quint16> ports;

    if (onRow) {
        const Ports::PortNote note = notes.at(idx.row());
        noteName = note.name;
        noteDetail = note.detail;
        ports = portsInLabel(note.portLabel);

        QAction *head = menu.addAction(QString("%1 · %2").arg(note.portLabel, note.name));
        head->setEnabled(false);
        menu.addSeparator();

        if (ports.size() <= 1) {
            const quint16 port = ports.isEmpty() ? 0 : ports.first();
            if (const PortalCard *have = port ? existing(port) : nullptr) {
                QAction *a = menu.addAction(QString("编辑卡片「%1」…").arg(have->name));
                a->setData(QString("edit:%1").arg(port));
            } else if (port) {
                QAction *a = menu.addAction(QString("创建卡片（%1/TCP）").arg(port));
                a->setData(QString("create:%1").arg(port));
            }
        } else {
            QMenu *sub = menu.addMenu(QString("创建卡片（这一行 %1 个端口）").arg(ports.size()));
            for (const quint16 port : ports) {
                if (const PortalCard *have = existing(port))
                    sub->addAction(QString("端口 %1 — 已有卡片「%2」…")
                                       .arg(port).arg(have->name))
                        ->setData(QString("edit:%1").arg(port));
                else
                    sub->addAction(QString("端口 %1").arg(port))
                        ->setData(QString("create:%1").arg(port));
            }
            sub->addSeparator();
            sub->addAction(QString("全部创建（%1 张）").arg(ports.size()))->setData(QString("all"));
        }
    } else {
        menu.addAction("新增卡片…")->setData(QString("add"));
        menu.addSeparator();
        menu.addAction("刷新")->setData(QString("refresh"));
    }

    // QAbstractScrollArea 上自定义菜单的坐标是 viewport 的
    QAction *chosen = menu.exec(m_table->viewport()->mapToGlobal(pos));
    if (!chosen) return;

    // 菜单先关掉再干活：这里会弹「编辑」对话框 / 消息框，塞在 menu.exec() 的
    // 嵌套事件循环里既别扭又容易出焦点问题。
    const QString cmd = chosen->data().toString();
    if (cmd == "refresh") {
        refreshAll();
        return;
    }
    if (cmd == "add") {
        addCard();
        return;
    }
    if (cmd == "all") {
        int made = 0;
        for (const quint16 port : ports)
            if (!existing(port) && createCardFromNote(port, noteName, noteDetail, true)) ++made;
        refreshAll();
        setStatus(made ? QString("已从速查表创建 %1 张卡片：%2").arg(made).arg(noteName)
                       : QString("这一行的端口都已经有卡片了"));
        return;
    }
    const QStringList parts = cmd.split(':');
    const quint16 port = parts.size() == 2 ? parts.at(1).toUShort() : 0;
    if (port == 0) return;
    if (parts.first() == "edit") {
        if (const PortalCard *have = existing(port)) editCard(*have);
    } else if (parts.first() == "create") {
        createCardFromNote(port, noteName, noteDetail);
    }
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
    if (m_restoreBtn) {
        const int n = hiddenCardCount();
        m_restoreBtn->setText(QString("已隐藏 %1 张（点此恢复）").arg(n));
        m_restoreBtn->setVisible(n > 0);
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

    auto *pill = new QLabel(v.isSpecial()
                                ? (v.kind == "vm" ? QString("虚机") : QString("动作"))
                                : QString("%1 %2").arg(v.protoText()).arg(int(v.port)));
    // 外部地址本来就不该在本机监听，别报成"掉线"；动作 / 虚机卡片没有端口，
    // 中性色就行（虚机停着是常态，不是故障）
    pill->setProperty("role",
        (!v.isSpecial() && !v.listening && !v.external) ? QStringLiteral("pill-warn")
                                                        : QStringLiteral("pill"));
    top->addWidget(pill, 0, Qt::AlignTop);
    lay->addLayout(top);

    auto *proc = new QLabel();
    proc->setProperty("role", "mute");
    const QString procText =
        v.kind == "vm" ? v.vmSource
        : v.kind == "ipmi" || v.kind == "fans" || v.kind == "power"
            ? (PortalAct::ipmiEnv().ok ? PortalAct::ipmiEnv().name
                                       : QString("动作卡片：点下面的按钮才会执行"))
            : (v.kind == "poweroff" || v.kind == "reboot")
                ? QString("动作卡片：点下面的按钮才会执行")
        : v.listening ? QString("%1 · %2").arg(v.process.isEmpty() ? "归属未知" : v.process,
                                             v.binds.isEmpty() ? "-" : v.binds)
        : v.external ? QString("外部地址（本机不检查监听）")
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
    // 动作卡片没有地址：不给「复制 / 打开」，只留「编辑」
    if (!v.isSpecial()) {
        auto *copy = new QPushButton("复制");
        copy->setProperty("role", "tool");
        copy->setToolTip("复制这个地址，粘到你自己电脑的浏览器里");
        connect(copy, &QPushButton::clicked, this, [this, u = v.url]() { copyToClipboard(u); });
        btns->addWidget(copy);
    }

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
        const bool canOpen = !v.isSpecial() && (v.web || v.manual);
        open->setEnabled(canOpen);
        open->setToolTip(canOpen ? QString("交给本机浏览器打开；本机没有浏览器时会明确报错")
                                 : QString("端口表里这个端口不是网页服务，打开也没意义"));
        if (canOpen)
            connect(open, &QPushButton::clicked, this, [this, u = v.url]() { openUrl(u); });
        btns->addWidget(open);
    }

    auto *edit = new QPushButton("编辑");
    edit->setProperty("role", "tool");
    edit->setToolTip("改名、加说明、地址、隐藏；动作卡片还能删掉");
    connect(edit, &QPushButton::clicked, this, [this, v]() { editCard(v); });
    btns->addWidget(edit);

    // 删除：每张卡片都有。配置里的卡片是从 portal.toml 里删掉；扫出来的
    // （真在监听）只能隐藏 —— 那个服务不是工具箱起的，停不了。
    // 虚机管理里建的虚机例外：卡片跟着 vms.toml 走，删不了也不用删。
    if (!(v.kind == "vm" && v.known)) {
        auto *del = new QPushButton("删除");
        del->setProperty("role", "danger");
        del->setToolTip(v.listening
                            ? QString("本机正在监听的端口：删除只是隐藏这张卡片，"
                                      "不会停服务（「已隐藏 N 张」可以恢复）")
                            : QString("从 portal.toml 里删掉这张卡片"
                                      "（端口扫描本身不受影响）"));
        connect(del, &QPushButton::clicked, this, [this, v]() { deleteCard(v); });
        btns->addWidget(del);
    }
    btns->addStretch(1);
    lay->addLayout(btns);

    // ── 动作卡片：IPMI 电源 / 关机 / 重启 ──
    if ((v.kind == "ipmi" || v.kind == "fans" || v.kind == "power")
        && !PortalAct::ipmiEnv().ok) {
        auto *why = new QLabel(QString("不可用：%1").arg(PortalAct::ipmiEnv().reason));
        why->setProperty("role", "mute");
        why->setWordWrap(true);
        why->setText(elide(why, why->text(), kCardWidth - 26));
        why->setToolTip(PortalAct::ipmiEnv().reason);
        lay->addWidget(why);
        return card;
    }
    if (v.kind == "ipmi") {
        auto *st = new QLabel(m_ipmiSummary.isEmpty() ? QString("状态：还没查过")
                                                      : m_ipmiSummary);
        st->setProperty("role", "mute");
        st->setText(elide(st, st->text(), kCardWidth - 26));
        st->setToolTip(m_ipmiSummary);
        lay->addWidget(st);

        auto *acts = new QHBoxLayout();
        acts->setSpacing(6);
        auto addAct = [this, acts](const QString &label, const QString &verb) {
            auto *b = new QPushButton(label);
            b->setProperty("role", "tool");
            connect(b, &QPushButton::clicked, this,
                    [this, verb, label]() { runIpmiAction(verb, label); });
            acts->addWidget(b);
        };
        addAct("开机", "on");
        addAct("关机", "off");
        addAct("重启", "cycle");
        addAct("定位灯", "identify-on");
        acts->addStretch(1);
        lay->addLayout(acts);

        auto *q = new QPushButton("查状态");
        q->setProperty("role", "tool");
        connect(q, &QPushButton::clicked, this, &PortalPage::queryIpmiStatus);
        lay->addWidget(q, 0, Qt::AlignLeft);
    } else if (v.kind == "fans") {
        auto *st = new QLabel(m_fansSummary.isEmpty() ? QString("状态：还没查过") : m_fansSummary);
        st->setProperty("role", "mute");
        st->setText(elide(st, st->text(), kCardWidth - 26));
        st->setToolTip(m_fansSummary);
        lay->addWidget(st);

        auto *acts = new QHBoxLayout();
        acts->setSpacing(6);
        auto addMode = [this, acts](const QString &text, int mode) {
            auto *b = new QPushButton(text);
            b->setProperty("role", "tool");
            connect(b, &QPushButton::clicked, this,
                    [this, mode, text]() { runFansMode(mode, text); });
            acts->addWidget(b);
        };
        addMode("自动", 0);
        addMode("低", 1);
        addMode("中", 2);
        addMode("高", 3);
        acts->addStretch(1);
        lay->addLayout(acts);

        auto *minRow = new QHBoxLayout();
        minRow->setSpacing(6);
        auto *pct = new QSpinBox();
        pct->setRange(25, 100);
        pct->setValue(30);
        pct->setSuffix(" %");
        pct->setToolTip("自定义最低风扇转速（iDRAC CustomMinimumFanSpeed）");
        minRow->addWidget(pct);
        auto *setMin = new QPushButton("设最低转速");
        setMin->setProperty("role", "tool");
        connect(setMin, &QPushButton::clicked, this, [this, pct]() { runMinFan(pct->value()); });
        minRow->addWidget(setMin);
        minRow->addStretch(1);
        lay->addLayout(minRow);

        auto *q = new QPushButton("查状态");
        q->setProperty("role", "tool");
        connect(q, &QPushButton::clicked, this, &PortalPage::queryIpmiStatus);
        lay->addWidget(q, 0, Qt::AlignLeft);
    } else if (v.kind == "power") {
        auto *st = new QLabel(m_powerSummary.isEmpty() ? QString("状态：还没查过") : m_powerSummary);
        st->setProperty("role", "mute");
        st->setText(elide(st, st->text(), kCardWidth - 26));
        st->setToolTip(m_powerSummary);
        lay->addWidget(st);

        auto *acts = new QHBoxLayout();
        acts->setSpacing(6);
        auto addMode = [this, acts](const QString &text, int mode) {
            auto *b = new QPushButton(text);
            b->setProperty("role", "tool");
            connect(b, &QPushButton::clicked, this,
                    [this, mode, text]() { runProfile(mode, text); });
            acts->addWidget(b);
        };
        addMode("默认", 0);
        addMode("最大性能", 1);
        addMode("最小功耗", 2);
        acts->addStretch(1);
        lay->addLayout(acts);

        auto *q = new QPushButton("查状态");
        q->setProperty("role", "tool");
        connect(q, &QPushButton::clicked, this, &PortalPage::queryIpmiStatus);
        lay->addWidget(q, 0, Qt::AlignLeft);
    } else if (v.kind == "vm") {
        auto *st = new QLabel(v.vmState);
        st->setProperty("role", "mute");
        st->setText(elide(st, st->text(), kCardWidth - 26));
        st->setToolTip(v.vmSource + (v.cmdline.isEmpty() ? QString()
                                                         : QString("\n\n命令行：%1").arg(v.cmdline)));
        lay->addWidget(st);

        auto *acts = new QHBoxLayout();
        acts->setSpacing(6);
        auto addAct = [&](const QString &label, const QString &verb, const QString &role) {
            auto *b = new QPushButton(label);
            b->setProperty("role", role);
            connect(b, &QPushButton::clicked, this, [this, name = v.vmName, verb, label]() {
                runVmAction(name, verb, label);
            });
            acts->addWidget(b);
        };
        if (v.listening) {
            addAct(QString("优雅关机"), "stop", "tool");
            addAct(QString("强制停止"), "force", "danger");
        } else {
            addAct(QString("开机"), "start", "primary");
        }
        if (!v.consoleUrl.isEmpty()) {
            auto *con = new QPushButton("打开控制台");
            con->setProperty("role", "tool");
            con->setEnabled(v.listening);
            con->setToolTip(v.listening
                                ? QString("交给本机浏览器打开：%1").arg(v.consoleUrl)
                                : QString("虚机没在运行，控制台现在连不上"));
            if (v.listening)
                connect(con, &QPushButton::clicked, this,
                        [this, u = v.consoleUrl]() { openUrl(u); });
            acts->addWidget(con);
        }
        acts->addStretch(1);
        lay->addLayout(acts);
    } else if (v.kind == "poweroff" || v.kind == "reboot") {
        const QString label = v.kind == "poweroff" ? QString("关机") : QString("重启");
        auto *b = new QPushButton(label);
        b->setProperty("role", "danger");
        b->setToolTip(QString("执行 systemctl %1；会先确认").arg(v.kind));
        connect(b, &QPushButton::clicked, this,
                [this, kind = v.kind]() { runHostAction(kind); });
        lay->addWidget(b, 0, Qt::AlignLeft);
    }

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

// ── 单张卡片：编辑 / 删除 ─────────────────────────────────────
void PortalPage::editCard(const PortalCard &v)
{
    // 默认值：用来判断"这一项到底改没改"，没改就不落配置（不然默认值会被冻在
    // 配置文件里，以后改内置端口表就带不动了）。
    QString defName, defNote, defUrl;
    if (v.kind == "vm") {
        defName = v.vmName;
        // 默认的说明 / 开机命令以"现扫"为准：用户填回一样的内容 = 没改，不落配置
        defNote = v.note;
        for (const PortalVM &p : QemuVm::scan(VMConfigManager::defaultConfigPath()))
            if (p.name == v.vmName) { defNote = p.noteText(); break; }
        defUrl = v.consoleUrl;
    } else if (v.isSpecial()) {
        defName = PortalData::defaultSpecialName(v.kind);
        defNote = PortalData::defaultSpecialNote(v.kind);
    } else {
        const Ports::KnownPort kp = Ports::knownPort(v.port);
        const Ports::Listener *l = nullptr;
        for (const Ports::Listener &x : m_data.listeners())
            if (x.port == v.port && x.proto == v.proto) { l = &x; break; }
        defName = kp.port != 0 ? kp.name
                 : (l && !l->process.isEmpty() ? l->process
                                               : QString("端口 %1").arg(int(v.port)));
        defNote = kp.port != 0 ? kp.purpose
                 : (l && !l->cmdline.isEmpty() ? l->cmdline
                                               : QString("端口表里没有这个端口"));
        defUrl = l ? Ports::urlFor(*l, m_data.host())
                   : QString("http://%1:%2").arg(m_data.host()).arg(int(v.port));
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QString("编辑「%1」").arg(v.name));
    auto *lay = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout();
    auto *name = new QLineEdit(v.name);
    name->setPlaceholderText(defName);
    auto *note = new QLineEdit(v.note);
    note->setPlaceholderText(defNote);
    form->addRow("名称", name);
    form->addRow("说明", note);
    QLineEdit *url = nullptr;
    if (!v.isSpecial() || v.kind == "vm") {
        url = new QLineEdit(v.url);
        url->setPlaceholderText(defUrl);
        form->addRow(v.kind == "vm" ? "控制台地址" : "地址", url);
    }
    QLineEdit *cmd = nullptr;
    const PortalCardEdit *cur = v.kind == "vm" ? m_data.store().findVm(v.vmName) : nullptr;
    if (v.kind == "vm") {
        cmd = new QLineEdit(v.cmdline);
        cmd->setPlaceholderText(QString("现扫到的命令行（-name 要和「%1」一致）").arg(v.vmName));
        form->addRow("开机命令", cmd);
    }
    auto *hidden = new QCheckBox("隐藏这张卡片（扫描还在，只是不显示）");
    hidden->setChecked(v.hidden);
    if (v.kind == "vm" && v.known) {
        // 虚机管理里建的虚机：卡片跟着 vms.toml 走，一直在，不提供隐藏
        hidden->setChecked(false);
        hidden->setEnabled(false);
        hidden->setText("虚机管理里建的虚机，卡片一直在（停着就显示「开机」）");
    }
    form->addRow(QString(), hidden);
    lay->addLayout(form);

    auto *btns = new QHBoxLayout();
    QPushButton *del = nullptr;
    // 虚机管理里建的虚机：卡片跟着 vms.toml 走，不给「删除卡片」（点了也只能告诉你删不了）
    if ((v.isSpecial() || v.manual) && !(v.kind == "vm" && v.known)) {
        del = new QPushButton("删除卡片");
        del->setProperty("role", "danger");
        btns->addWidget(del);
    }
    btns->addStretch(1);
    auto *cancel = new QPushButton("取消");
    auto *ok = new QPushButton("保存");
    ok->setProperty("role", "primary");
    btns->addWidget(cancel);
    btns->addWidget(ok);
    lay->addLayout(btns);

    bool doDelete = false;
    if (del) {
        connect(del, &QPushButton::clicked, &dlg, [&]() {
            if (QMessageBox::question(&dlg, "删除卡片",
                    "这张卡片会从配置里删掉（端口扫描本身不受影响）。继续？",
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
                return;
            doDelete = true;
            dlg.accept();
        });
    }
    connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(ok, &QPushButton::clicked, &dlg, &QDialog::accept);
    if (dlg.exec() != QDialog::Accepted) return;

    if (doDelete) {
        if (v.kind == "vm") {
            // 走卡片「删除」同一套：运行中的 / 虚机管理来的 → 只能隐藏
            deleteCard(v);
            return;
        }
        if (v.isSpecial()) m_data.store().removeKind(v.kind);
        else m_data.store().remove(v.port, v.proto);
        m_data.store().save();
        m_data.reloadConfig();
        m_data.refresh(m_udp && m_udp->isChecked());
        refreshAll();
        setStatus(QString("已删除卡片：%1").arg(v.name));
        return;
    }

    PortalCardEdit e;
    e.kind = v.kind;
    e.port = v.port;
    e.proto = v.proto;
    e.manual = v.manual || v.isSpecial();
    if (v.kind == "vm") e.vmName = v.vmName;
    const QString nm = name->text().trimmed();
    const QString nt = note->text().trimmed();
    e.name = (nm == defName) ? QString() : nm;
    e.note = (nt == defNote) ? QString() : nt;
    e.hidden = hidden->isChecked();
    if (url) {
        const QString u = url->text().trimmed();
        e.url = (u == defUrl) ? QString() : u;
    }
    if (v.kind == "vm") {
        e.manual = false;                       // 虚机卡片不走 manual 那条路（走 scan）
        const QString c = cmd->text();
        if (c == v.cmdline) {
            // 一个字没改：沿用原状（配置里记的 args；虚机管理来的没有 args，
            // 开机命令本来就从 vms.toml 现拼，不在这里冻一份）
            e.vmArgs = cur ? cur->vmArgs : QStringList();
        } else {
            e.vmArgs = QemuVm::splitArgs(c.trimmed());
            if (e.vmArgs.isEmpty()) {
                QMessageBox::warning(this, "开机命令看不懂", "没有解析出任何参数。");
                return;
            }
        }
        const bool hasOverride = !e.name.isEmpty() || !e.note.isEmpty()
                              || !e.url.isEmpty() || e.hidden || !e.vmArgs.isEmpty();
        if (hasOverride) m_data.store().upsert(e);
        else m_data.store().removeVm(v.vmName);   // 全默认 → 不留覆盖项
    } else if (!e.manual && e.name.isEmpty() && e.note.isEmpty()
               && e.url.isEmpty() && !e.hidden) {
        m_data.store().remove(v.port, v.proto);   // 全默认 → 不留覆盖项
    } else {
        m_data.store().upsert(e);
    }
    m_data.store().save();
    m_data.reloadConfig();
    m_data.refresh(m_udp && m_udp->isChecked());
    refreshAll();
    setStatus(QString("已保存卡片：%1").arg(nm.isEmpty() ? v.name : nm));
}

int PortalPage::hiddenCardCount() const
{
    int n = 0;
    for (const PortalCardEdit &e : m_data.store().edits())
        if (e.hidden) ++n;
    return n;
}

// 卡片上的「删除」：
//  · 配置里的卡片（手动卡片 / 动作卡片）→ 从 portal.toml 删掉那一条
//  · 扫出来的端口卡片（真在监听）→ 只能隐藏：那是别人正在跑的服务，
//    工具箱只读，删不掉它。隐藏后可以用「已隐藏 N 张」恢复。
void PortalPage::deleteCard(const PortalCard &v)
{
    // 虚机管理里建的虚机（vms.toml）：卡片跟着配置走，门户这边不删也不隐藏 ——
    // 它本来就一直在，停了卡片还在、给一个「开机」。要删虚机本身去虚机管理页。
    if (v.kind == "vm" && v.known) {
        QMessageBox::information(this, "这台虚机由虚机管理维护",
                                 QString("「%1」是虚机管理里建的虚机，门户卡片跟着 "
                                         "vms.toml 走：不用删、也不用隐藏 —— 它停着的"
                                         "时候卡片还在，点「开机」就能起来。\n\n"
                                         "要删虚机本身，请到「虚机管理」页。").arg(v.name));
        return;
    }
    const PortalCardEdit *entry = v.kind == "vm"
        ? m_data.store().findVm(v.vmName)
        : v.isSpecial() ? m_data.store().findKind(v.kind)
                        : m_data.store().find(v.port, v.proto);
    // 虚机卡片：运行中的脚本虚机（隐藏，别把开机命令弄丢）；停着的 → 真删，
    // 连记的开机命令一起删。
    const bool hideOnly = v.kind == "vm" ? v.listening
                                         : (!v.isSpecial() && v.listening);

    QString question;
    if (v.kind == "vm")
        question = hideOnly
            ? QString("「%1」是一台正在运行的虚机。\n\n"
                      "删除只是把卡片藏起来，不会动虚机本身；开机命令还记着，"
                      "虚机停了以后点「已隐藏 %1 张（点此恢复）」恢复出来还能开机。继续？")
                  .arg(v.name)
            : QString("删除虚机卡片「%1」？\n\n"
                      "portal.toml 里记的开机命令会一起删掉 —— 这台虚机要是再被跑起来，"
                      "门户会当新虚机重新认一次。").arg(v.name);
    else
        question = hideOnly
            ? QString("「%1」是本机正在监听的端口卡片。\n\n"
                      "删掉只会把它从这一页和网页版隐藏，不会停掉那个服务 —— "
                      "工具箱只读。之后可以点「已隐藏 %2 张（点此恢复）」把它弄回来。继续？")
                  .arg(v.name).arg(hiddenCardCount() + 1)
            : QString("从配置里删掉卡片「%1」？\n\n"
                      "删的只是这张卡片，端口扫描本身不受影响。").arg(v.name);
    if (QMessageBox::question(this, hideOnly ? "隐藏卡片" : "删除卡片", question,
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes)
        return;

    if (hideOnly) {
        PortalCardEdit e = entry ? *entry : PortalCardEdit{};
        e.kind = v.kind;
        e.port = v.port;
        e.proto = v.proto;
        if (v.kind == "vm") e.vmName = v.vmName;   // 开机命令（vmArgs）原样留着
        e.manual = v.manual || e.manual;
        e.hidden = true;            // 名字 / 说明 / 地址都留着，恢复时原样回来
        m_data.store().upsert(e);
    } else if (v.kind == "vm") {
        m_data.store().removeVm(v.vmName);
    } else if (v.isSpecial()) {
        m_data.store().removeKind(v.kind);
    } else {
        m_data.store().remove(v.port, v.proto);
    }
    if (!m_data.store().save()) {
        QMessageBox::warning(this, "保存失败",
                             QString("写不进 %1。").arg(m_data.store().path()));
        return;
    }
    m_data.reloadConfig();
    m_data.refresh(m_udp && m_udp->isChecked());
    refreshAll();
    setStatus(hideOnly ? QString("已隐藏卡片：%1（点「已隐藏」可以恢复）").arg(v.name)
                       : QString("已删除卡片：%1").arg(v.name));
}

void PortalPage::restoreHiddenCards()
{
    const int n = hiddenCardCount();
    if (n == 0) return;
    if (QMessageBox::question(this, "恢复隐藏的卡片",
                              QString("把 %1 张隐藏的卡片全部恢复显示？").arg(n),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes)
        != QMessageBox::Yes)
        return;

    QVector<PortalCardEdit> keep;
    for (const PortalCardEdit &e : m_data.store().edits()) {
        if (!e.hidden) { keep << e; continue; }
        PortalCardEdit un = e;
        un.hidden = false;
        // 只为隐藏而建的空覆盖项：恢复后没信息了，别留在配置里
        if (un.kind == "port" && !un.manual && un.name.isEmpty()
            && un.note.isEmpty() && un.url.isEmpty())
            continue;
        keep << un;
    }
    m_data.store().setEdits(keep);
    if (!m_data.store().save()) {
        QMessageBox::warning(this, "保存失败",
                             QString("写不进 %1。").arg(m_data.store().path()));
        return;
    }
    m_data.reloadConfig();
    m_data.refresh(m_udp && m_udp->isChecked());
    refreshAll();
    setStatus(QString("已恢复 %1 张隐藏的卡片").arg(n));
}

// ── 新增卡片：端口卡片 / IPMI / 关机 / 重启 ──────────────────
void PortalPage::addCard()
{
    QDialog dlg(this);
    dlg.setWindowTitle("新增卡片");
    dlg.setMinimumWidth(420);
    auto *lay = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout();

    auto *type = new QComboBox();
    auto *typeModel = new QStandardItemModel(type);
    auto addType = [&](const QString &text, const QString &kind, bool enabled,
                       const QString &tip) {
        auto *item = new QStandardItem(text);
        item->setData(kind, Qt::UserRole);
        item->setEnabled(enabled);
        item->setToolTip(tip);
        typeModel->appendRow(item);
    };
    // IPMI 卡片只在这台机器真有 IPMI（助手 + 权限）时才让选：公开分发的版本
    // 不能假设对方是服务器，没有 IPMI 就干脆禁用，别让人选完再报错。
    const PortalAct::IpmiEnv &ipmi = PortalAct::ipmiEnv();
    const QString ipmiTip = ipmi.ok
                                ? QString("本机检测到 %1").arg(ipmi.name)
                                : QString("%1；这类卡片已禁用").arg(ipmi.reason);
    addType("端口卡片（手写端口 / 外链）", "port", true, QString());
    addType(QString("IPMI 电源管理（%1）").arg(ipmi.ok ? ipmi.name : QString("未检测到")),
            "ipmi", ipmi.ok, ipmiTip);
    addType("IPMI 风扇管理（档位 / 最低转速）", "fans", ipmi.ok, ipmiTip);
    addType("IPMI 功耗管理（ThermalProfile）", "power", ipmi.ok, ipmiTip);
    addType("主机关机（systemctl poweroff）", "poweroff", true, QString());
    addType("主机重启（systemctl reboot）", "reboot", true, QString());
    addType("QEMU 虚机（手写开机命令）", "vm", true,
            "手动登记一台虚机：填 -name 和整条开机命令。运行中的 qemu 一般会自动扫到，"
            "这个用于想在开机命令上做特殊修改、或想提前登记的情况。");
    type->setModel(typeModel);
    form->addRow("类型", type);

    auto *port = new QSpinBox();
    port->setRange(1, 65535);
    port->setValue(8080);
    auto *proto = new QComboBox();
    proto->addItem("TCP", "tcp");
    proto->addItem("UDP", "udp");
    auto *url = new QLineEdit();
    url->setPlaceholderText("留空 = http://<对外地址>:<端口>");
    auto *name = new QLineEdit();
    name->setPlaceholderText("留空 = IPMI 电源管理 / 主机关机 / 主机重启");
    auto *note = new QLineEdit();
    note->setPlaceholderText("留空 = 用默认说明");
    auto *vmName = new QLineEdit();
    vmName->setPlaceholderText("和开机命令里的 -name 一致（卡片就认这个名字）");
    auto *vmCmd = new QLineEdit();
    vmCmd->setPlaceholderText("/usr/libexec/qemu-kvm -name demo -m 512 …（整条，会自动记进配置）");
    form->addRow("端口", port);
    form->addRow("协议", proto);
    form->addRow("地址", url);
    form->addRow("虚机名", vmName);
    form->addRow("开机命令", vmCmd);
    form->addRow("名称", name);
    form->addRow("说明", note);
    lay->addLayout(form);

    auto *hint = new QLabel("动作卡片（IPMI / 关机 / 重启）不需要端口："
                            "点卡片上的按钮才会执行，执行前会再确认一次。");
    hint->setWordWrap(true);
    hint->setProperty("role", "mute");
    lay->addWidget(hint);

    auto applyType = [&]() {
        const QString k = type->currentData().toString();
        const bool isPort = k == "port";
        const bool isVm = k == "vm";
        port->setEnabled(isPort);
        proto->setEnabled(isPort);
        url->setEnabled(isPort || isVm);       // 虚机：这里是控制台地址（可空）
        vmName->setEnabled(isVm);
        vmCmd->setEnabled(isVm);
        url->setPlaceholderText(isVm
            ? "留空 = 从 websockify / -vnc 自动认（没网控制台就留空）"
            : "留空 = http://<对外地址>:<端口>");
        name->setPlaceholderText(isVm ? "留空 = 用虚机名"
                                      : "留空 = IPMI 电源管理 / 主机关机 / 主机重启");
    };
    connect(type, &QComboBox::currentIndexChanged, &dlg, [&](int) { applyType(); });
    applyType();

    auto *btns = new QHBoxLayout();
    btns->addStretch(1);
    auto *cancel = new QPushButton("取消");
    auto *okBtn = new QPushButton("添加");
    okBtn->setProperty("role", "primary");
    btns->addWidget(cancel);
    btns->addWidget(okBtn);
    lay->addLayout(btns);
    connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    if (dlg.exec() != QDialog::Accepted) return;

    const QString kind = type->currentData().toString();
    PortalCardEdit e;
    e.kind = kind;
    e.manual = true;
    e.name = name->text().trimmed();
    e.note = note->text().trimmed();
    if (kind == "port") {
        e.port = static_cast<quint16>(port->value());
        e.proto = proto->currentData().toString() == "udp" ? Ports::Proto::Udp
                                                           : Ports::Proto::Tcp;
        e.url = url->text().trimmed();
    }
    if (kind == "vm") {
        e.manual = false;                       // 虚机卡片靠 scan 认，不走 manual
        e.vmName = vmName->text().trimmed();
        e.vmArgs = QemuVm::splitArgs(vmCmd->text().trimmed());
        e.url = url->text().trimmed();
        if (e.vmName.isEmpty() || e.vmArgs.size() < 2) {
            QMessageBox::warning(this, "还差点东西",
                "虚机卡片要填虚机名（和命令里的 -name 一致），"
                "开机命令至少要有程序和一条参数。");
            return;
        }
    }
    m_data.store().upsert(e);
    if (!m_data.store().save()) {
        QMessageBox::warning(this, "保存失败",
                             QString("写不进 %1。").arg(m_data.store().path()));
        return;
    }
    m_data.reloadConfig();
    m_data.refresh(m_udp && m_udp->isChecked());
    refreshAll();
    setStatus(kind == "port"
                  ? QString("已添加端口卡片：%1").arg(int(e.port))
                  : kind == "vm"
                        ? QString("已添加虚机卡片：%1").arg(e.vmName)
                        : QString("已添加动作卡片：%1")
                              .arg(PortalData::defaultSpecialName(kind)));
}

// ── 动作卡片的执行 ───────────────────────────────────────────
void PortalPage::queryIpmiStatus()
{
    QString summary, err, fans, power, cfgErr;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = PortalAct::ipmiStatus(&summary, &err);
    const bool cfgOk = PortalAct::ipmiCfg(&fans, &power, &cfgErr);
    QApplication::restoreOverrideCursor();

    m_ipmiSummary = ok ? summary : QString("状态读不到：%1").arg(err);
    m_fansSummary = cfgOk ? fans : QString("状态读不到：%1").arg(cfgErr);
    m_powerSummary = cfgOk ? power : QString("状态读不到：%1").arg(cfgErr);
    rebuildCards();
    setStatus(ok || cfgOk ? QString("%1　·　%2　·　%3").arg(m_ipmiSummary, m_fansSummary, m_powerSummary)
                          : m_ipmiSummary, !ok && !cfgOk);
}

void PortalPage::runFansMode(int mode, const QString &label)
{
    if (QMessageBox::question(this, QString("把风扇档切成「%1」？").arg(label),
            QString("会通过 iDRAC 把 FanSpeedOffset 设成「%1」（散热与噪音会跟着变）。\n\n确认吗？")
                .arg(label),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    QString err;
    if (!PortalAct::ipmiSetFans(mode, &err)) {
        QMessageBox::warning(this, "设风扇档失败", err);
        return;
    }
    setStatus(QString("已发出：风扇档 → %1").arg(label));
    QTimer::singleShot(2000, this, &PortalPage::queryIpmiStatus);
}

void PortalPage::runMinFan(int pct)
{
    if (QMessageBox::question(this, "设置最低风扇转速",
            QString("把 CustomMinimumFanSpeed 设成 %1%？\n\n确认吗？").arg(pct),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    QString err;
    if (!PortalAct::ipmiSetMinFan(pct, &err)) {
        QMessageBox::warning(this, "设最低转速失败", err);
        return;
    }
    setStatus(QString("已发出：最低转速 → %1%").arg(pct));
    QTimer::singleShot(2000, this, &PortalPage::queryIpmiStatus);
}

void PortalPage::runProfile(int mode, const QString &label)
{
    if (QMessageBox::question(this, QString("把 ThermalProfile 切成「%1」？").arg(label),
            QString("会通过 %1 把功耗/散热策略设成「%2」。\n\n确认吗？")
                .arg(PortalAct::ipmiEnv().name, label),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    QString err;
    if (!PortalAct::ipmiSetProfile(mode, &err)) {
        QMessageBox::warning(this, "设 ThermalProfile 失败", err);
        return;
    }
    setStatus(QString("已发出：ThermalProfile → %1").arg(label));
    QTimer::singleShot(2000, this, &PortalPage::queryIpmiStatus);
}

void PortalPage::runIpmiAction(const QString &verb, const QString &label)
{
    QString detail;
    if (verb == "on") detail = "给这台机器上电";
    else if (verb == "off") detail = QString("立刻断电（%1 直接切电源，不是优雅关机）")
                                         .arg(PortalAct::ipmiEnv().name);
    else if (verb == "cycle") detail = "冷重启：先断电，再上电";
    else detail = "点亮机箱定位灯（10 秒后自动灭）";

    if (QMessageBox::question(this, QString("执行「%1」？").arg(label),
            QString("会通过 %1（bmc-ctl）%2。\n\n确认继续吗？")
                .arg(PortalAct::ipmiEnv().name, detail),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;

    QString err;
    if (!PortalAct::ipmiAction(verb, &err)) {
        QMessageBox::warning(this, QString("%1 失败").arg(label), err);
        return;
    }
    setStatus(QString("已发出：%1").arg(label));
    QTimer::singleShot(1500, this, &PortalPage::queryIpmiStatus);
}

void PortalPage::runHostAction(const QString &kind)
{
    const QString label = kind == "poweroff" ? "关机" : "重启";
    QString text = QString("会把整台机器%1（systemctl %1）。\n"
                           "这个会话、网页版、所有虚机都会一起断。\n\n确认吗？").arg(label);
    if (QMessageBox::warning(this, QString("确认%1？").arg(label), text,
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    QString err;
    if (!PortalAct::hostAction(kind, &err)) {
        QMessageBox::warning(this, QString("%1 失败").arg(label), err);
        return;
    }
    setStatus(QString("已发出%1请求").arg(label));
}

// ── QEMU 虚机：开机 / 优雅关机 / 强制停止 ─────────────────────
void PortalPage::runVmAction(const QString &vmName, const QString &verb, const QString &label)
{
    const PortalCard *row = nullptr;
    for (const PortalCard &c : m_rows)
        if (c.kind == "vm" && c.vmName == vmName) { row = &c; break; }

    if (verb == "start") {
        const QString cmd = row ? row->cmdline : QString();
        if (QMessageBox::question(this, QString("虚机「%1」开机？").arg(vmName),
                QString("会按下面这条命令行执行（启动后脱离工具箱的会话，\n"
                        "关掉工具箱不会把虚机一起带走）：\n\n%1\n\n确认继续吗？")
                    .arg(cmd.left(700)),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
    } else if (verb == "stop") {
        if (QMessageBox::question(this, QString("优雅关机虚机「%1」？").arg(vmName),
                QString("给客户机发一次电源键（system_powerdown），客户机操作系统\n"
                        "自己走关机流程。等一会儿还没关干净，再用「强制停止」。\n\n确认继续吗？")
                    .arg(vmName),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
    } else {
        if (QMessageBox::warning(this, QString("强制停止虚机「%1」？").arg(vmName),
                QString("相当于拔电源：先发 SIGTERM，5 秒不走再 SIGKILL。\n"
                        "客户机里没保存的东西会丢。确认吗？")
                    .arg(vmName),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString err;
    const bool ok = m_data.vmAction(vmName, verb, &err);
    QApplication::restoreOverrideCursor();
    refreshAll();                       // 内部已重扫（动作成功会绕开 5 秒缓存）
    if (!ok) {
        QMessageBox::warning(this, QString("%1 失败").arg(label), err);
        return;
    }
    setStatus(verb == QLatin1String("stop")
                  ? QString("已给「%1」发电源键，等客户机自己关干净").arg(vmName)
                  : QString("已完成：%1").arg(label));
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
