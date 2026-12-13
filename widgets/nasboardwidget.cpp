#include "nasboardwidget.h"
#include "theme.h"
#include <QPainter>
#include <QPainterPath>
#include <QLinearGradient>
#include <QRadialGradient>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QMouseEvent>
#include <QTimer>
#include <QToolTip>
#include <QFont>
#include <QFontMetricsF>
#include <QtMath>
// 与 doc/demos/30-nas-2u-panel.html 对应的尺寸比例。数值是相对盘位的分数，这样缩窗口时比例不变。
namespace {
constexpr qreal kHandleTop   = 0.06;
constexpr qreal kHandleH     = 0.30;
constexpr qreal kVentTop     = 0.42;
constexpr qreal kVentH       = 0.34;
constexpr qreal kSidePad     = 0.06;
constexpr qreal kEarW        = 40.0;
constexpr qreal kCtrlW       = 54.0;
constexpr qreal kGap         = 7.0;
constexpr qreal kAspect      = 482.6 / 88.9;
// 机箱金属色：故意不用 Theme 的色板。Theme 是"UI 表面"的颜色，机箱要的是"金属"的颜色 —— 比 UI 更暗、 描边更深，才有"这是个铁盒子"的层次。
QColor metalHi()   { return QColor(0x1b, 0x23, 0x2d); }
QColor metalMid()  { return QColor(0x15, 0x1c, 0x25); }
QColor metalLo()   { return QColor(0x11, 0x18, 0x20); }
QColor chassisHi() { return QColor(0x16, 0x1d, 0x26); }
QColor chassisLo() { return QColor(0x0c, 0x11, 0x17); }
QColor seam()      { return QColor(0x05, 0x08, 0x0b); }
} // namespace
// 每行几个盘位：宽的 2U 面板排 6 个最像真机；盘少时自动收窄。
int NasBoardWidget::columnsFor(int count)
{
    if (count <= 0)  return 0;
    if (count <= 6)  return count;
    if (count <= 10) return 5;
    if (count <= 12) return 6;
    if (count <= 16) return 8;
    return (count + 1) / 2;
}
NasBoardWidget::NasBoardWidget(QWidget *parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setAcceptDrops(false);
    setToolTipDuration(8000);
    m_blinkTimer = new QTimer(this);
    m_blinkTimer->setInterval(520);
    connect(m_blinkTimer, &QTimer::timeout, this, [this]() {
        m_blinkOn = !m_blinkOn;
        update();
    });
    m_blinkTimer->start();
}
// 高度上限。sizeHint 只是建议，布局有余量时仍会拉伸控件， 所以必须同时压住 maximumHeight，机箱才不会随窗口长高。
void NasBoardWidget::applyHeightLimit()
{
    const int ref = width() > 0 ? width() : 760;
    setMaximumHeight(static_cast<int>(idealHeight(ref)));
}
void NasBoardWidget::setDisks(const QVector<Disk> &disks)
{
    m_disks = disks;
    relayout();
    applyHeightLimit();
    update();
}
void NasBoardWidget::setEngine(Nas::Engine e)
{
    if (m_engine == e) return;
    m_engine = e;
    update();
}
void NasBoardWidget::setEngineLabel(const QString &text)
{
    m_engineLabel = text;
    update();
}
void NasBoardWidget::setMembers(const QVector<QString> &ordered)
{
    m_members = ordered;
    update();
}
void NasBoardWidget::setSlotMarks(const QHash<QString, SlotMark> &marks)
{
    m_slotMarks = marks;
    update();
}
void NasBoardWidget::setBlink(bool on)
{
    if (on && !m_blinkTimer->isActive()) m_blinkTimer->start();
    if (!on) m_blinkTimer->stop();
}
int NasBoardWidget::diskIndexByDevice(const QString &device) const
{
    for (int i = 0; i < m_disks.size(); ++i)
        if (m_disks[i].device == device) return i;
    return -1;
}
int NasBoardWidget::memberOrderOf(const QString &device) const
{
    return m_members.indexOf(device);
}
QRectF NasBoardWidget::slotRectAt(int i) const
{
    return (i >= 0 && i < m_slotRects.size()) ? m_slotRects[i] : QRectF();
}
int NasBoardWidget::slotIndexAt(const QPointF &pos) const
{
    for (int i = 0; i < m_slotRects.size(); ++i)
        if (m_slotRects[i].contains(pos)) return i;
    return -1;
}
QRectF NasBoardWidget::chassisRect() const
{
    const qreal w = width() - 2;
    qreal h = w / kAspect;
    const int cols = columnsFor(m_disks.size());
    const int rows = cols > 0 ? (m_disks.size() + cols - 1) / cols : 1;
    if (rows > 2) h = qMax(h, rows * 52.0 + 24);
    h = qMin(h, static_cast<qreal>(height()) - 2.0);
    h = qMax(h, 96.0);
    return QRectF(1, 1, width() - 2, h - 2);
}
void NasBoardWidget::relayout()
{
    m_slotRects.clear();
    const int n = m_disks.size();
    if (n == 0) return;
    const QRectF c = chassisRect();
    const int cols = columnsFor(n);
    const int rows = (n + cols - 1) / cols;
    const qreal inner = c.left() + kEarW + kCtrlW + kGap;
    const qreal right = c.right() - kEarW;
    const qreal top   = c.top() + 12;
    const qreal bot   = c.bottom() - 12;
    const qreal w     = right - inner;
    const qreal h     = bot - top;
    const qreal bw = (w - (cols - 1) * kGap) / cols;
    qreal bh = (h - (rows - 1) * kGap) / rows;
    const qreal minBayH = 46.0;
    if (bh < minBayH) bh = minBayH;
    const qreal maxBayH = bw * 1.05;
    if (bh > maxBayH) bh = maxBayH;
    const qreal vpad = (h - (rows * bh + (rows - 1) * kGap)) / 2.0;
    for (int i = 0; i < n; ++i) {
        const int row = i / cols, col = i % cols;
        m_slotRects.append(QRectF(inner + col * (bw + kGap),
                                  top + vpad + row * (bh + kGap),
                                  bw, bh));
    }
}
void NasBoardWidget::resizeEvent(QResizeEvent *e)
{
    QWidget::resizeEvent(e);
    relayout();
    applyHeightLimit();
}
// 画板高度自己说了算：机箱高度按 kAspect 由宽度算出， 于是 sizeHint / minimumSizeHint 口径一致，布局无从拉伸它。
QSize NasBoardWidget::sizeHint() const
{
    return QSize(760, static_cast<int>(idealHeight(760)));
}
QSize NasBoardWidget::minimumSizeHint() const
{
    return QSize(360, static_cast<int>(idealHeight(360)));
}
qreal NasBoardWidget::idealHeight(int forWidth) const
{
    qreal h = (forWidth - 2) / kAspect;
    const int cols = columnsFor(m_disks.size());
    const int rows = cols > 0 ? (m_disks.size() + cols - 1) / cols : 1;
    if (rows > 2) h = qMax(h, rows * 52.0 + 24.0);
    return qMax(96.0, h) + 2.0;
}
void NasBoardWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    const QRectF c = chassisRect();
    drawChassis(p, c);
    drawControlColumn(p, QRectF(c.left() + kEarW, c.top() + 10,
                                kCtrlW, c.height() - 20));
    for (int i = 0; i < m_disks.size() && i < m_slotRects.size(); ++i)
        drawBay(p, m_disks[i], i, m_slotRects[i]);
}
void NasBoardWidget::drawChassis(QPainter &p, const QRectF &c)
{
    // 机箱本体：上亮下暗，模拟顶盖受光。
    QLinearGradient g(c.topLeft(), c.bottomLeft());
    g.setColorAt(0.00, chassisHi());
    g.setColorAt(0.18, QColor(0x0f, 0x15, 0x1c));
    g.setColorAt(1.00, chassisLo());
    p.setPen(QPen(seam(), 1));
    p.setBrush(g);
    p.drawRoundedRect(c, 5, 5);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255, 255, 255, 11));
    p.drawRect(QRectF(c.left() + 5, c.top() + 1, c.width() - 10, 1));
    for (int side = 0; side < 2; ++side) {
        const qreal x = side ? c.right() - kEarW : c.left();
        QRectF ear(x, c.top(), kEarW, c.height());
        QLinearGradient eg(side ? ear.right() : ear.left(), 0,
                           side ? ear.left()  : ear.right(), 0);
        eg.setColorAt(0, QColor(0x11, 0x17, 0x1e));
        eg.setColorAt(1, QColor(0x0c, 0x12, 0x18));
        p.setBrush(eg);
        p.setPen(QPen(seam(), 1));
        p.drawRect(ear);
        for (int k = 0; k < 2; ++k) {
            const QPointF ctr(x + kEarW / 2.0,
                              k ? c.bottom() - 20 : c.top() + 20);
            QRadialGradient rg(ctr, 7, ctr + QPointF(-2.5, -3));
            rg.setColorAt(0.0, QColor(0x4a, 0x5a, 0x6b));
            rg.setColorAt(0.7, QColor(0x1a, 0x23, 0x2c));
            p.setBrush(rg);
            p.setPen(QPen(seam(), 1));
            p.drawEllipse(ctr, 6.5, 6.5);
            p.setPen(QPen(QColor(0x0a, 0x0e, 0x12), 1.4));
            p.drawLine(ctr + QPointF(0, -4), ctr + QPointF(0, 4));
            p.drawLine(ctr + QPointF(-4, 0), ctr + QPointF(4, 0));
        }
    }
}
void NasBoardWidget::drawControlColumn(QPainter &p, const QRectF &area)
{
    const qreal d = 30;
    QRectF pwr(area.center().x() - d / 2, area.top(), d, d);
    QRadialGradient pg(pwr.center(), d / 2, pwr.center() + QPointF(-3, -4));
    pg.setColorAt(0, QColor(0x24, 0x30, 0x40));
    pg.setColorAt(1, QColor(0x14, 0x1c, 0x26));
    p.setBrush(pg);
    p.setPen(QPen(seam(), 1));
    p.drawEllipse(pwr);
    p.setPen(QPen(Theme::accent(), 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawArc(pwr.adjusted(8, 8, -8, -8), 70 * 16, 320 * 16);
    p.drawLine(pwr.center() + QPointF(0, -8), pwr.center() + QPointF(0, -1));
    // 三颗指示灯。
    struct { const char *name; QColor col; bool blink; } leds[] = {
        { "PWR", Theme::ok(),   false },
        { "HDD", Theme::warn(), true  },
        { "UID", Theme::accent2(), false },
    };
    QFont mono = font();
    mono.setFamily(QStringLiteral("DejaVu Sans Mono"));
    mono.setPointSizeF(7.0);
    mono.setStyleHint(QFont::Monospace);
    p.setFont(mono);
    qreal y = pwr.bottom() + 10;
    for (const auto &L : leds) {
        const bool lit = L.blink ? m_blinkOn : true;
        QRectF bulb(area.left() + 6, y, 7, 7);
        if (lit) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(L.col.red(), L.col.green(), L.col.blue(), 55));
            p.drawEllipse(bulb.adjusted(-2.5, -2.5, 2.5, 2.5));
        }
        p.setBrush(lit ? L.col : QColor(0x1c, 0x25, 0x30));
        p.setPen(QPen(seam(), 1));
        p.drawEllipse(bulb);
        p.setPen(lit ? Theme::textDim() : Theme::textMute());
        p.drawText(bulb.adjusted(12, -3, 40, 3),
                   Qt::AlignLeft | Qt::AlignVCenter, QString::fromLatin1(L.name));
        y += 15;
    }
    // UID 按钮。
    QRectF btn(area.left() + 4, y + 5, 34, 14);
    p.setBrush(QColor(0x1b, 0x25, 0x32));
    p.setPen(QPen(seam(), 1));
    p.drawRoundedRect(btn, 3, 3);
    p.setPen(Theme::accent2());
    p.drawText(btn, Qt::AlignCenter, QStringLiteral("UID"));
    p.setPen(QPen(seam(), 1));
    p.drawLine(QPointF(area.right() + 6, area.top() - 4),
               QPointF(area.right() + 6, area.bottom() + 4));
}
void NasBoardWidget::drawBay(QPainter &p, const Disk &d, int slot, const QRectF &r)
{
    const int order = memberOrderOf(d.device);
    const bool member = order >= 0;
    const bool hovered = (slot == m_hover);
    const bool empty = d.bytes <= 0;
    p.save();
    if (empty)                     p.setOpacity(0.50);
    else if (!d.selectable && !d.faulty) p.setOpacity(0.66);
    // 面板本体。
    QLinearGradient bg(r.topLeft(), r.bottomLeft());
    bg.setColorAt(0.00, metalHi());
    bg.setColorAt(0.55, metalMid());
    bg.setColorAt(1.00, metalLo());
    QColor edge = seam();
    qreal edgeW = 1.0;
    if (member)          { edge = Theme::accent();        edgeW = 1.6; }
    else if (d.inOtherArray) edge = Theme::accent2().darker(140);
    else if (!d.selectable)  edge = Theme::bad().darker(150);
    if (member) {
        p.setPen(QPen(QColor(Theme::accent().red(), Theme::accent().green(),
                             Theme::accent().blue(), hovered ? 110 : 70), 3.5));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r.adjusted(-1.5, -1.5, 1.5, 1.5), 4, 4);
    }
    p.setPen(QPen(edge, edgeW));
    p.setBrush(bg);
    p.drawRoundedRect(r, 3, 3);
    drawHandle(p, r);
    drawVent(p, r);
    drawBayLeds(p, r, d, order);
    if (!d.selectable && !empty) {
        if (d.faulty) {
            drawDiagonalHatch(p, r, QColor(Theme::bad().red(), Theme::bad().green(),
                                           Theme::bad().blue(), 30));
        }
    }
    QFont mono = font();
    mono.setFamily(QStringLiteral("DejaVu Sans Mono"));
    mono.setStyleHint(QFont::Monospace);
    mono.setBold(true);
    mono.setPointSizeF(qMax(6.5, r.height() * 0.075));
    p.setFont(mono);
    QColor slotCol = Theme::textMute();
    if (member)              slotCol = Theme::accent();
    else if (d.inOtherArray) slotCol = Theme::accent2();
    else if (!d.selectable)  slotCol = Theme::bad();
    p.setPen(slotCol);
    {
        const QString slotTxt = QStringLiteral("%1").arg(slot + 1, 2, 10, QChar('0'));
        // 同行左右两端，中间留空：可用宽度接近整块盘位， 而不是被对半切开后两边都放不下。
        const QRectF box(r.left() + r.width() * kSidePad,
                         r.bottom() - r.height() * 0.155,
                         r.width() * (1.0 - 2 * kSidePad), r.height() * 0.135);
        QFontMetricsF fm(mono);
        p.drawText(box, Qt::AlignLeft | Qt::AlignVCenter,
                   fm.elidedText(slotTxt, Qt::ElideRight, box.width()));
    }
    mono.setBold(false);
    p.setPen(Theme::textMute());
    const QString capTxt = d.bytes > 0 ? Nas::humanSize(d.bytes)
                                       : QStringLiteral("--");
    {
        const QRectF box(r.left() + r.width() * kSidePad,
                         r.bottom() - r.height() * 0.155,
                         r.width() * (1.0 - 2 * kSidePad), r.height() * 0.135);
        qreal pt = qMax(6.0, r.height() * 0.065);
        QFont probe = mono;
        probe.setPointSizeF(pt);
        while (pt > 6.0) {
            QFontMetricsF fm(probe);
            if (fm.horizontalAdvance(capTxt) <= box.width()) break;
            pt -= 0.5;
            probe.setPointSizeF(pt);
        }
        p.setFont(probe);
        QFontMetricsF fm(probe);
        p.drawText(box, Qt::AlignRight | Qt::AlignVCenter,
                   fm.elidedText(capTxt, Qt::ElideRight, box.width()));
    }
    if (!d.selectable && d.systemDisk && !empty) {
        QFont lk = font();
        lk.setPointSizeF(qMax(9.0, r.height() * 0.11));
        p.setFont(lk);
        p.setPen(Theme::textDim());
        p.drawText(QRectF(r.right() - r.width() * 0.30,
                          r.top() + r.height() * 0.33,
                          r.width() * 0.24, r.height() * 0.16),
                   Qt::AlignCenter, QString::fromUtf8("\xf0\x9f\x94\x92"));
    }
    if (r.height() > 84) {
        QFont tiny = mono;
        tiny.setPointSizeF(6.5);
        p.setFont(tiny);
        p.setPen(Theme::textMute());
        p.drawText(QRectF(r.left() + r.width() * kSidePad,
                          r.bottom() - r.height() * 0.28,
                          r.width() * (1.0 - 2 * kSidePad), r.height() * 0.11),
                   Qt::AlignLeft | Qt::AlignVCenter, d.label);
    }
    p.restore();
    {
        const auto mk = m_slotMarks.constFind(d.device);
        if (mk != m_slotMarks.constEnd()) {
            const QRectF bar(r.left() + r.width() * kSidePad,
                             r.bottom() + 2.0,
                             r.width() * (1.0 - 2.0 * kSidePad), 3.0);
            p.setPen(Qt::NoPen);
            p.setBrush(mk->color);
            p.drawRoundedRect(bar, 1.5, 1.5);
        }
    }
    if (member) drawStripeBadge(p, r, order);
}
void NasBoardWidget::drawHandle(QPainter &p, const QRectF &bay)
{
    QRectF h(bay.left() + bay.width() * 0.05,
             bay.top()  + bay.height() * kHandleTop,
             bay.width() * 0.90,
             bay.height() * kHandleH);
    QLinearGradient hg(h.topLeft(), h.bottomLeft());
    hg.setColorAt(0, QColor(0x2b, 0x3a, 0x4a));
    hg.setColorAt(1, QColor(0x1c, 0x27, 0x32));
    p.setBrush(hg);
    p.setPen(QPen(seam(), 1));
    p.drawRoundedRect(h, 2, 2);
    // 握持凹槽。
    QRectF grip(h.left() + h.width() * 0.16,
                h.top()  + h.height() * 0.34,
                h.width() * 0.68,
                h.height() * 0.32);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0x0d, 0x13, 0x19));
    p.drawRoundedRect(grip, 2, 2);
    for (int s = 0; s < 2; ++s) {
        QPointF pc(s ? bay.right()  - bay.width() * 0.03 - 2.5
                     : bay.left()   + bay.width() * 0.03 + 2.5,
                   bay.top() + bay.height() * (kHandleTop + kHandleH + 0.01));
        p.setBrush(QColor(0x3a, 0x4a, 0x5a));
        p.setPen(QPen(seam(), 1));
        p.drawEllipse(pc, 2.5, 2.5);
    }
}
void NasBoardWidget::drawVent(QPainter &p, const QRectF &bay)
{
    QRectF v(bay.left()  + bay.width() * 0.09,
             bay.top()   + bay.height() * kVentTop,
             bay.width() * 0.82,
             bay.height() * kVentH);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0x0b, 0x10, 0x16));
    p.drawRoundedRect(v, 2, 2);
    const qreal step = qMax(4.5, bay.height() * 0.085);
    p.setBrush(QColor(0, 0, 0, 168));
    for (qreal y = v.top() + step * 0.5; y < v.bottom() - 1.5; y += step)
        p.drawRect(QRectF(v.left() + 2, y, v.width() - 4, qMax(1.5, step * 0.42)));
}
void NasBoardWidget::drawBayLeds(QPainter &p, const QRectF &bay,
                                 const Disk &d, int order)
{
    const qreal s = qMax(5.5, bay.height() * 0.075);
    qreal lx = bay.right() - bay.width() * 0.06 - s;
    qreal ly = bay.top()  + bay.height() * 0.34;
    auto led = [&](const QColor &col) {
        if (col.isValid()) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(col.red(), col.green(), col.blue(), 58));
            p.drawRect(QRectF(lx - 2, ly - 2, s + 4, s + 4));
        }
        p.setBrush(col.isValid() ? col : QColor(0x15, 0x1d, 0x26));
        p.setPen(QPen(QColor(0x04, 0x07, 0x0a), 1));
        p.drawRect(QRectF(lx, ly, s, s));
        ly += s + 3.5;
    };
    const bool empty = d.bytes <= 0;
    if (empty)                          { led(QColor()); led(QColor()); }
    else if (!d.selectable)             { led(Theme::bad()); led(QColor()); }
    else if (d.inOtherArray)            { led(Theme::warn()); led(m_blinkOn ? Theme::warn() : QColor()); }
    else if (order >= 0)                { led(Theme::ok());   led(m_blinkOn ? Theme::warn() : QColor()); }
    else                                { led(QColor());      led(QColor()); }
}
void NasBoardWidget::drawStripeBadge(QPainter &p, const QRectF &bay, int order)
{
    const qreal s = qMax(14.0, bay.height() * 0.15);
    QRectF badge(bay.right() - bay.width() * 0.06 - s,
                 bay.top()  + bay.height() * 0.335,
                 s, s);
    p.setPen(QPen(QColor(Theme::accent().red(), Theme::accent().green(),
                         Theme::accent().blue(), 90), 2.5));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(badge.adjusted(-1, -1, 1, 1), 4, 4);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::accent());
    p.drawRoundedRect(badge, 3, 3);
    QFont mono = font();
    mono.setFamily(QStringLiteral("DejaVu Sans Mono"));
    mono.setBold(true);
    mono.setStyleHint(QFont::Monospace);
    mono.setPointSizeF(s * 0.58);
    p.setFont(mono);
    p.setPen(Theme::onAccent());
    p.drawText(badge, Qt::AlignCenter, QString::number(order));
}
void NasBoardWidget::drawDiagonalHatch(QPainter &p, const QRectF &r, const QColor &c)
{
    p.save();
    p.setClipRect(r);
    p.setPen(QPen(c, 5));
    for (qreal d = -r.height(); d < r.width(); d += 16)
        p.drawLine(QPointF(r.left() + d, r.bottom()),
                   QPointF(r.left() + d + r.height(), r.top()));
    p.restore();
}
QString NasBoardWidget::tipForSlot(int i) const
{
    if (i < 0 || i >= m_disks.size()) return QString();
    const Disk &d = m_disks[i];
    QString t = d.label;
    if (!d.fstype.isEmpty()) t += QStringLiteral("  ·  %1").arg(d.fstype);
    if (!d.mountpoint.isEmpty()) t += QStringLiteral("  ·  %1").arg(d.mountpoint);
    t += QStringLiteral("\n%1").arg(Nas::humanSize(d.bytes));
    if (d.freeBytes > 0)
        t += QStringLiteral("  （可用 %1）").arg(Nas::humanSize(d.freeBytes));
    if (!d.selectable && !d.blockReason.isEmpty())
        t += QStringLiteral("\n\n不可用：%1").arg(d.blockReason);
    else if (d.inOtherArray)
        t += QStringLiteral("\n\n已在其它阵列中");
    else if (memberOrderOf(d.device) >= 0)
        t += QStringLiteral("\n\n条带序号 %1，点击移出阵列").arg(memberOrderOf(d.device));
    else
        t += QStringLiteral("\n\n点击加入阵列");
    const auto mk = m_slotMarks.constFind(d.device);
    if (mk != m_slotMarks.constEnd())
        t += QStringLiteral("\n\n已在 %1 里（盘位下面的彩线）").arg(mk->note);
    return t;
}
void NasBoardWidget::mouseMoveEvent(QMouseEvent *e)
{
    const int i = slotIndexAt(e->position());
    if (i == m_hover) return;
    m_hover = i;
    setCursor(i >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (i >= 0) QToolTip::showText(e->globalPosition().toPoint(), tipForSlot(i), this);
    else        QToolTip::hideText();
    update();
}
void NasBoardWidget::leaveEvent(QEvent *)
{
    if (m_hover == -1) return;
    m_hover = -1;
    QToolTip::hideText();
    update();
}
void NasBoardWidget::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton) return;
    const int i = slotIndexAt(e->position());
    if (i < 0 || i >= m_disks.size()) return;
    const Disk &d = m_disks[i];
    if (!d.selectable) {
        emit slotRejected(d.device, i,
                          d.blockReason.isEmpty()
                              ? QStringLiteral("该设备不可用") : d.blockReason);
        return;
    }
    emit slotClicked(d.device, i);
}
