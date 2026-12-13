#include "glasspanel.h"
#include <QPainter>
#include <QLinearGradient>
#include <QImage>
#include <QPixmap>
#include <QEvent>
#include <QtMath>
// 用 QImage::format_RGB32 直接操作 QRgb。对每个像素取以它为中心、 半径 r 的正方形窗口内均值。三次叠加后逼近高斯核（中心极限定理）。
static void boxBlurImage(QImage &img, int r)
{
    if (r < 1 || img.isNull()) return;
    const int w = img.width();
    const int h = img.height();
    QImage tmp = img;
    for (int y = 0; y < h; ++y) {
        const QRgb *src = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        QRgb      *dst = reinterpret_cast<QRgb *>(tmp.scanLine(y));
        qint64 sumR = 0, sumG = 0, sumB = 0;
        for (int k = -r; k <= r; ++k) {
            const QRgb p = src[qBound(0, k, w - 1)];
            sumR += qRed(p); sumG += qGreen(p); sumB += qBlue(p);
        }
        const qint64 n = 2 * r + 1;
        for (int x = 0; x < w; ++x) {
            dst[x] = qRgb(int(sumR / n), int(sumG / n), int(sumB / n));
            const QRgb add = src[qBound(0, x + r + 1, w - 1)];
            const QRgb sub = src[qBound(0, x - r, w - 1)];
            sumR += qRed(add) - qRed(sub);
            sumG += qGreen(add) - qGreen(sub);
            sumB += qBlue(add) - qBlue(sub);
        }
    }
    // 垂直方向（tmp -> img）。
    QVector<qint64> accR(w, 0), accG(w, 0), accB(w, 0);
    for (int k = -r; k <= r; ++k) {
        const QRgb *row = reinterpret_cast<const QRgb *>(tmp.constScanLine(qBound(0, k, h - 1)));
        for (int x = 0; x < w; ++x) {
            accR[x] += qRed(row[x]); accG[x] += qGreen(row[x]); accB[x] += qBlue(row[x]);
        }
    }
    const qint64 n = 2 * r + 1;
    for (int y = 0; y < h; ++y) {
        QRgb *dst = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < w; ++x)
            dst[x] = qRgb(int(accR[x] / n), int(accG[x] / n), int(accB[x] / n));
        if (y + r + 1 >= h && y - r < 0) continue;
        const QRgb *add = reinterpret_cast<const QRgb *>(tmp.constScanLine(qBound(0, y + r + 1, h - 1)));
        const QRgb *sub = reinterpret_cast<const QRgb *>(tmp.constScanLine(qBound(0, y - r, h - 1)));
        for (int x = 0; x < w; ++x) {
            accR[x] += qRed(add[x]) - qRed(sub[x]);
            accG[x] += qGreen(add[x]) - qGreen(sub[x]);
            accB[x] += qBlue(add[x]) - qBlue(sub[x]);
        }
    }
}
GlassPanel::GlassPanel(QWidget *parent)
    : QWidget(parent)
{
    m_tint = QColor(255, 255, 255, 22);
    // 面板浮在内容之上，背景由 paintEvent 自己画，不需要 Qt 再清一遍。
    setAttribute(Qt::WA_NoSystemBackground, true);
}
bool GlassPanel::event(QEvent *ev)
{
    if (ev->type() == QEvent::Resize)
        m_dirty = true;
    return QWidget::event(ev);
}
bool GlassPanel::eventFilter(QObject *watched, QEvent *ev)
{
    switch (ev->type()) {
    case QEvent::UpdateRequest:
    case QEvent::Scroll:
    case QEvent::Resize:
    case QEvent::Show:
    case QEvent::WindowStateChange:
        if (!m_dirty) { m_dirty = true; update(); }
        break;
    default:
        break;
    }
    return QWidget::eventFilter(watched, ev);
}
void GlassPanel::rebuild()
{
    const QSize sz = size();
    if (sz.isEmpty()) { m_blurred = QPixmap(); m_dirty = false; return; }
    QWidget *src = m_source;
    if (!src) { m_blurred = QPixmap(); m_dirty = false; return; }
    const QPoint topLeftInSrc = this->pos() - src->pos();
    const QPixmap shot = src->grab();
    QImage img = shot.copy(QRect(topLeftInSrc, sz)).toImage()
                    .convertToFormat(QImage::Format_RGB32);
    if (img.isNull() || img.size() != sz) {
        m_blurred = QPixmap();
        m_dirty = false;
        return;
    }
    const double scale = 0.5;
    QImage small = img.scaled(int(img.width() * scale), int(img.height() * scale),
                              Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const int r = qMax(1, int(m_radius * scale / 2.0));
    for (int i = 0; i < m_passes; ++i)
        boxBlurImage(small, r);
    m_blurred = QPixmap::fromImage(
        small.scaled(sz, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    m_dirty = false;
}
void GlassPanel::paintEvent(QPaintEvent *)
{
    if (m_dirty)
        rebuild();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = rect();
    if (!m_blurred.isNull())
        p.drawPixmap(r.toRect(), m_blurred);
    else
        p.fillRect(r, QColor("#0b0f14"));
    p.fillRect(r, QColor(15, 21, 28, 120));
    p.fillRect(r, m_tint);
    {
        QLinearGradient g(r.topLeft(), r.bottomLeft());
        g.setColorAt(0.0, QColor(255, 255, 255, 40));
        g.setColorAt(0.45, QColor(255, 255, 255, 0));
        p.fillRect(r, g);
    }
    p.setPen(QColor(255, 255, 255, 28));
    p.setPen(QColor(255, 255, 255, 34));
    p.drawLine(QPointF(r.left(), r.bottom() - 0.5), QPointF(r.right(), r.bottom() - 0.5));
}
