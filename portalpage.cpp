#include "portalpage.h"

#include "nasmodel.h"
#include "theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QAbstractSocket>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHostAddress>
#include <QLayout>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QShowEvent>
#include <QTableWidget>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

static constexpr int kTopbarInset = 52;
static constexpr int kCardWidth = 300;

// ── 流式布局（Qt 官方 FlowLayout 的简化版）─────────────────────
// 卡片数量随扫描结果变，固定列数在窄窗口下会把卡片挤成一条，
// 所以按可用宽度排：放不下就换行。只实现这页用得上的部分。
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
    m_store.load();

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, kTopbarInset, 0, 0);
    root->setSpacing(0);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // 与 NAS 页同一个决定：只给竖条。内容最小宽度都落在 800 以内，
    // 而窗口最小宽度 1208 —— 横条永远不会需要，留着只会白占高度。
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *content = new QWidget();
    auto *v = new QVBoxLayout(content);
    v->setContentsMargins(10, 8, 10, 10);
    v->setSpacing(10);
    scroll->setWidget(content);
    root->addWidget(scroll, 1);

    // 卡片外观（颜色只从 Theme 取，不在页面里写死十六进制）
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
    m_webOnly->setToolTip("只留下已知是 HTTP 的端口（以及手动卡片）。");
    connect(m_webOnly, &QCheckBox::toggled, this, [this]() { rebuildCards(); });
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
    auto *flow = new FlowLayout(m_cardHost, 0, 10, 10);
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

    // 定时刷新只在页面可见时跑（看不见的页面还在每 10 秒扫一遍 /proc 是浪费）
    m_timer = new QTimer(this);
    m_timer->setInterval(10000);
    connect(m_timer, &QTimer::timeout, this, &PortalPage::refreshAll);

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
    scanPorts();
    rebuildCards();
    refreshResources();
    refreshHint();

    int noOwner = 0;
    for (const Ports::Listener &l : m_listeners)
        if (l.pid <= 0) ++noOwner;
    setStatus(QString("扫描到 %1 个监听端口 · %2 张卡片%3")
                  .arg(m_listeners.size())
                  .arg(m_cardViews.size())
                  .arg(noOwner > 0 ? QString("（%1 个看不到归属进程）").arg(noOwner)
                                   : QString()));
}

void PortalPage::scanPorts()
{
    m_listeners = Ports::scan(m_udp && m_udp->isChecked());
}

void PortalPage::rebuildCards()
{
    const QString host = localHost();

    // 先算"所有的"（含隐藏），编辑对话框要用；再筛出显示的。
    m_rows.clear();
    for (const Ports::Listener &l : m_listeners) {
        const PortalCardEdit *e = m_store.find(l.port, l.proto);

        CardView c;
        c.port = l.port;
        c.proto = l.proto;
        c.listening = true;
        c.known = l.known;
        c.web = l.web;
        c.process = l.process;
        c.binds = l.bindText();
        c.cmdline = l.cmdline;
        c.uid = l.uid;
        c.name = (e && !e->name.isEmpty()) ? e->name
                                          : (l.known ? l.knownName
                                                     : (l.process.isEmpty() ? QString("端口 %1").arg(l.port)
                                                                            : l.process));
        if (e && !e->note.isEmpty())
            c.note = e->note;
        else if (l.known)
            c.note = l.purpose;
        else
            c.note = l.cmdline.isEmpty() ? QString("端口表里没有这个端口，按 HTTP 试打开")
                                         : l.cmdline;
        c.url = (e && !e->url.isEmpty()) ? e->url : Ports::urlFor(l, host);
        c.hidden = e && e->hidden;
        c.manual = e && e->manual;
        m_rows << c;
    }

    // 手动卡片：扫描不到（服务停了、或者干脆是外链）也要在
    for (const PortalCardEdit &e : m_store.edits()) {
        if (!e.manual) continue;
        bool exists = false;
        for (const CardView &c : m_rows)
            if (c.port == e.port && c.proto == e.proto) { exists = true; break; }
        if (exists) continue;

        CardView c;
        c.port = e.port;
        c.proto = e.proto;
        c.manual = true;
        c.listening = false;
        c.hidden = e.hidden;
        c.name = e.name.isEmpty() ? QString("手动卡片 %1").arg(e.port) : e.name;
        c.note = e.note;
        c.url = e.url.isEmpty() ? QString("http://%1:%2").arg(host).arg(e.port) : e.url;
        m_rows << c;
    }

    std::sort(m_rows.begin(), m_rows.end(), [](const CardView &a, const CardView &b) {
        if (a.listening != b.listening) return a.listening;   // 在跑的排前面
        if (a.proto != b.proto) return int(a.proto) < int(b.proto);
        return a.port < b.port;
    });

    m_cardViews.clear();
    for (const CardView &c : m_rows) {
        if (c.hidden) continue;
        if (m_webOnly && m_webOnly->isChecked() && !c.web && !c.manual) continue;
        m_cardViews << c;
    }

    // 重建卡片控件
    if (m_cardHost) {
        if (auto *old = m_cardHost->layout()) {
            while (QLayoutItem *item = old->takeAt(0)) {
                if (QWidget *w = item->widget()) w->deleteLater();
                delete item;
            }
            delete old;
        }
        auto *flow = new FlowLayout(m_cardHost, 0, 10, 10);
        for (const CardView &c : m_cardViews)
            flow->addWidget(makeCard(c));
        if (m_cardViews.isEmpty()) {
            auto *empty = new QLabel("没有匹配的端口：换一下过滤条件，或者点「刷新」。");
            empty->setProperty("role", "mute");
            flow->addWidget(empty);
        }
    }
}

QWidget *PortalPage::makeCard(const CardView &v)
{
    auto *card = new QFrame();
    card->setObjectName("portalCard");
    card->setFixedWidth(kCardWidth);
    card->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);

    auto *lay = new QVBoxLayout(card);
    lay->setContentsMargins(12, 10, 12, 10);
    lay->setSpacing(6);

    // 标题行：名字 + 端口药丸
    auto *top = new QHBoxLayout();
    top->setSpacing(6);
    auto *name = new QLabel();
    QFont nf = name->font();
    nf.setBold(true);
    name->setFont(nf);
    const QString title = v.name;
    name->setText(elide(name, title, kCardWidth - 110));
    name->setToolTip(title);
    top->addWidget(name, 1);

    auto *pill = new QLabel(QString("%1 %2").arg(Ports::protoLabel(v.proto))
                               .arg(int(v.port)));
    pill->setProperty("role", v.listening ? "pill" : "pill-warn");
    top->addWidget(pill, 0, Qt::AlignTop);
    lay->addLayout(top);

    // 进程 / 绑定地址
    auto *proc = new QLabel();
    proc->setProperty("role", "mute");
    QString procText = v.listening
                           ? QString("%1 · %2").arg(v.process.isEmpty() ? "归属未知" : v.process,
                                                    v.binds.isEmpty() ? "-" : v.binds)
                           : QString("没有在监听（手动卡片）");
    proc->setText(elide(proc, procText, kCardWidth - 26));
    proc->setToolTip(procText + (v.cmdline.isEmpty() ? QString()
                                                     : QString("\n\n命令行：%1").arg(v.cmdline)));
    lay->addWidget(proc);

    // 地址
    auto *url = new QLabel();
    url->setProperty("role", "mute");
    url->setText(elide(url, v.url, kCardWidth - 26));
    url->setToolTip(v.url);
    url->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(url);

    // 按钮
    auto *btns = new QHBoxLayout();
    btns->setSpacing(6);
    auto *copy = new QPushButton("复制");
    copy->setProperty("role", "tool");
    copy->setToolTip("复制这个地址，粘到你自己电脑的浏览器里");
    connect(copy, &QPushButton::clicked, this, [this, u = v.url]() { copyToClipboard(u); });
    btns->addWidget(copy);

    auto *open = new QPushButton("打开");
    open->setProperty("role", "tool");
    const bool canOpen = v.web || v.manual;
    open->setEnabled(canOpen);
    open->setToolTip(canOpen ? QString("交给本机浏览器打开；本机没有浏览器时会明确报错")
                             : QString("端口表里这个端口不是网页服务，打开也没意义"));
    if (canOpen)
        connect(open, &QPushButton::clicked, this, [this, u = v.url]() { openUrl(u); });
    btns->addWidget(open);

    auto *edit = new QPushButton("改卡片");
    edit->setProperty("role", "tool");
    edit->setToolTip("改名、加说明、隐藏，或者加手动卡片");
    connect(edit, &QPushButton::clicked, this, &PortalPage::editCards);
    btns->addWidget(edit);
    btns->addStretch(1);
    lay->addLayout(btns);

    QString tip = QString("%1\n%2").arg(title, v.note);
    if (!v.binds.isEmpty()) tip += QString("\n\n绑定：%1").arg(v.binds);
    if (v.uid >= 0) tip += QString("\nuid：%1").arg(v.uid);
    if (!v.cmdline.isEmpty()) tip += QString("\n命令行：%1").arg(v.cmdline);
    tip += QString("\n\n%1").arg(v.url);
    card->setToolTip(tip);
    return card;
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
    parts << QString("配置文件：%1").arg(QDir::toNativeSeparators(m_store.path()));
    m_hint->setText(parts.join(QString("　·　")));
}

void PortalPage::refreshResources()
{
    // ── CPU：读两次 /proc/stat 才有百分比，第一次只能当基准 ──
    {
        QFile stat("/proc/stat");
        if (stat.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QStringList p = QString::fromUtf8(stat.readLine()).split(' ', Qt::SkipEmptyParts);
            if (p.size() >= 5) {
                quint64 total = 0;
                for (int i = 1; i < p.size(); ++i) total += p.at(i).toULongLong();
                const quint64 idle = p.at(4).toULongLong()
                                     + (p.size() > 5 ? p.at(5).toULongLong() : 0);
                if (m_havePrevCpu && total > m_prevTotal) {
                    const double busy =
                        100.0 * double((total - m_prevTotal) - (idle - m_prevIdle))
                        / double(total - m_prevTotal);
                    const int pct = qBound(0, int(qRound(busy)), 100);
                    m_cpuVal->setText(QString("%1%").arg(pct));
                    m_cpuBar->setValue(pct);
                }
                m_prevTotal = total;
                m_prevIdle = idle;
                if (!m_havePrevCpu) {
                    // 第一次只有基准，百分比要等下一个采样点。这里补一个 300ms 后的
                    // 短采样，别让用户盯着 "--" 等满 10 秒的定时器。
                    m_havePrevCpu = true;
                    QTimer::singleShot(300, this, &PortalPage::refreshResources);
                }
            }
        }
        QString load = "--";
        QFile la("/proc/loadavg");
        if (la.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QStringList p = QString::fromUtf8(la.readLine()).split(' ', Qt::SkipEmptyParts);
            if (p.size() >= 3) load = QString("%1 / %2 / %3").arg(p.at(0), p.at(1), p.at(2));
        }
        m_cpuDetail->setText(QString("%1 核　负载 %2").arg(QThread::idealThreadCount()).arg(load));
    }

    // ── 内存：MemAvailable 才是"现在还能拿多少"，MemFree 会骗人 ──
    {
        qint64 total = 0, available = 0;
        QFile mi("/proc/meminfo");
        // 必须一次 readAll 再切行：/proc 里的伪文件 size 报 0，QFile::atEnd()
        // 一上来就是 true，while(!atEnd()) 循环一次都不进（实测）。
        if (mi.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QStringList lines = QString::fromUtf8(mi.readAll()).split('\n');
            for (const QString &line : lines) {
                if (line.startsWith("MemTotal:"))
                    total = line.split(' ', Qt::SkipEmptyParts).value(1).toLongLong() * 1024;
                else if (line.startsWith("MemAvailable:"))
                    available = line.split(' ', Qt::SkipEmptyParts).value(1).toLongLong() * 1024;
            }
        }
        if (total > 0) {
            const qint64 used = total - available;
            const int pct = qBound(0, int(qRound(100.0 * double(used) / double(total))), 100);
            m_memVal->setText(QString("%1%").arg(pct));
            m_memBar->setValue(pct);
            m_memDetail->setText(QString("已用 %1 / %2　可用 %3")
                                     .arg(Nas::humanSize(used), Nas::humanSize(total),
                                          Nas::humanSize(available)));
        }
    }

    // ── 磁盘：只看块设备挂载点（不碰网络挂载，stat 一下可能把界面卡住）──
    {
        struct Vol { QString mp; int pct; };
        QVector<Vol> vols;
        QSet<QString> seenDev;      // 同一个块设备只留一条（bind mount 会重复出现）
        QFile ms("/proc/mounts");
        if (ms.open(QIODevice::ReadOnly | QIODevice::Text)) {
            // 同上：/proc 伪文件 size = 0，不能拿 atEnd() 当循环条件
            const QStringList lines = QString::fromUtf8(ms.readAll()).split('\n');
            for (const QString &line : lines) {
                const QStringList f = line.split(' ', Qt::SkipEmptyParts);
                if (f.size() < 3) continue;
                if (!f.at(0).startsWith("/dev/")) continue;
                if (f.at(2) == "squashfs") continue;
                if (seenDev.contains(f.at(0))) continue;
                seenDev.insert(f.at(0));
                QStorageInfo si(f.at(1));
                if (!si.isValid() || si.bytesTotal() <= 0) continue;
                const int pct = qBound(0, int(qRound(
                                            100.0 * double(si.bytesTotal() - si.bytesAvailable())
                                            / double(si.bytesTotal()))), 100);
                vols.append({ f.at(1), pct });
            }
        }
        std::sort(vols.begin(), vols.end(), [](const Vol &a, const Vol &b) {
            return a.pct > b.pct;
        });
        if (!vols.isEmpty()) {
            m_diskVal->setText(QString("%1%").arg(vols.first().pct));
            m_diskBar->setValue(vols.first().pct);
            QStringList lines;
            for (int i = 0; i < qMin(3, vols.size()); ++i)
                lines << QString("%1  %2%").arg(vols.at(i).mp).arg(vols.at(i).pct);
            m_diskDetail->setText(lines.join("\n"));
        } else {
            m_diskVal->setText("--");
            m_diskDetail->setText("没有找到块设备挂载点");
        }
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

    // 默认值（用来判断"这一行到底改没改"）连同当前值一起填进表里
    struct RowDefaults { QString name, note, url; };
    QVector<RowDefaults> defaults;

    auto fill = [&](const QVector<CardView> &rows) {
        table->setRowCount(rows.size());
        defaults.clear();
        for (int i = 0; i < rows.size(); ++i) {
            const CardView &c = rows.at(i);
            // 取"没有被覆盖时"的默认值
            const Ports::KnownPort kp = Ports::knownPort(c.port);
            RowDefaults d;
            d.name = c.listening
                         ? (kp.port != 0 ? kp.name
                                         : (c.process.isEmpty() ? QString("端口 %1").arg(c.port)
                                                                : c.process))
                         : QString("手动卡片 %1").arg(c.port);
            d.note = c.listening
                         ? (kp.port != 0 ? kp.purpose
                                         : (c.cmdline.isEmpty() ? QString("端口表里没有这个端口")
                                                                : c.cmdline))
                         : QString();
            d.url = QString("http://%1:%2").arg(localHost()).arg(int(c.port));
            for (const Ports::Listener &l : m_listeners)
                if (l.port == c.port && l.proto == c.proto) {
                    d.url = Ports::urlFor(l, localHost());
                    break;
                }
            defaults << d;

            auto *pItem = new QTableWidgetItem(QString::number(int(c.port)));
            auto *protoItem = new QTableWidgetItem(Ports::protoLabel(c.proto).toLower());
            auto *nameItem = new QTableWidgetItem(c.name == d.name ? QString() : c.name);
            nameItem->setData(Qt::UserRole, d.name);
            nameItem->setToolTip("留空 = " + d.name);
            auto *urlItem = new QTableWidgetItem(c.url == d.url ? QString() : c.url);
            urlItem->setData(Qt::UserRole, d.url);
            urlItem->setToolTip("留空 = " + d.url);
            auto *noteItem = new QTableWidgetItem(c.note == d.note ? QString() : c.note);
            noteItem->setData(Qt::UserRole, d.note);
            noteItem->setToolTip("留空 = " + d.note);
            auto *hiddenItem = new QTableWidgetItem();
            hiddenItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            hiddenItem->setCheckState(c.hidden ? Qt::Checked : Qt::Unchecked);
            auto *manualItem = new QTableWidgetItem();
            manualItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            manualItem->setCheckState(c.manual ? Qt::Checked : Qt::Unchecked);
            // 扫描到的端口不能"删"，但可以隐藏；表格里用只读端口列表达这一点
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
        auto mk = [&](const QString &text) {
            return new QTableWidgetItem(text);
        };
        table->setItem(r, 0, mk(""));
        table->setItem(r, 1, mk("tcp"));
        auto *n = mk("");
        n->setData(Qt::UserRole, QString());
        table->setItem(r, 2, n);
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
        m_store.setEdits({});
        m_store.save();
        this->rebuildCards();
        fill(m_rows);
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
            const QString protoText = table->item(r, 1) ? table->item(r, 1)->text().trimmed().toLower()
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

            // 什么都没改就不落配置：不然配置文件里会冻住一整张默认值，
            // 以后改了内置端口表也带不动它。
            const bool changed = e.manual || e.hidden || !e.name.isEmpty()
                                 || !e.note.isEmpty() || !e.url.isEmpty();
            if (changed) edits << e;
        }
        m_store.setEdits(edits);
        if (!m_store.save()) {
            QMessageBox::warning(&dlg, "保存失败",
                                 QString("写不进 %1。").arg(m_store.path()));
        }
        dlg.accept();
    });
    btnRow->addWidget(okBtn);
    v->addLayout(btnRow);

    if (dlg.exec() == QDialog::Accepted) {
        m_store.load();
        refreshAll();
        setStatus(QString("卡片配置已保存到 %1").arg(m_store.path()));
    }
}

// ── 动作 ─────────────────────────────────────────────────────
void PortalPage::copyToClipboard(const QString &text)
{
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
    // ① 有浏览器就直接起它，不经过 mime 数据库（xdg-open/exo-open 都可能配歪）
    const QString browser = browserExecutable();
    if (!browser.isEmpty()) {
        if (QProcess::startDetached(browser, { url })) {
            setStatus(QString("已用 %1 打开：%2").arg(QFileInfo(browser).fileName(), url));
            return;
        }
    }

    // ② 退到 xdg-open，并且真的收它的 stderr —— 失败必须说出来，不能静默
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

    // ③ 什么都没有：把事实说全，别让"点了没反应"再发生一次
    QMessageBox::warning(
        this, "这台机器没有浏览器",
        QString("这个容器里找不到任何浏览器，也没有 xdg-open：\n"
                "  · 常见浏览器：firefox / chromium / epiphany …（都没有）\n"
                "  · xdg-open：没有\n"
                "  · exo-open：%1\n\n"
                "要用「打开」，先给镜像装一个（例：dnf install firefox），再重建容器。\n"
                "不想装就用「复制」，把 %2 粘到你自己电脑的浏览器里。")
            .arg(QStandardPaths::findExecutable("exo-open").isEmpty() ? QString("也没有")
                                                                     : QString("有，但它没有可启动的浏览器"),
                 url));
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
    for (const CardView &c : m_cardViews) out << c.name;
    return out;
}

QString PortalPage::localHost()
{
    const QList<QHostAddress> addrs = QNetworkInterface::allAddresses();
    for (const QHostAddress &a : addrs)
        if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback())
            return a.toString();
    return QStringLiteral("127.0.0.1");
}

void PortalPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    // 切回这一页就重新扫一次：端口是随时会变的
    refreshAll();
    if (m_timer) m_timer->start();
}

void PortalPage::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    if (m_timer) m_timer->stop();
}
