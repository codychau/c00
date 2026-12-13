#ifndef GLASSPANEL_H
#define GLASSPANEL_H
#include <QWidget>
// 毛玻璃面板。
class GlassPanel : public QWidget
{
    Q_OBJECT
public:
    explicit GlassPanel(QWidget *parent = nullptr);
    // 内容顶部留白：页面从 y=0 铺起（这样玻璃背后才有真实内容可采样）， 正文则通过 inset 推到顶栏下方。滚动时内容会从玻璃底下穿过。
    void setBackdropSource(QWidget *source)
    {
        if (m_source == source) return;
        if (m_source) m_source->removeEventFilter(this);
        m_source = source;
        if (m_source) m_source->installEventFilter(this);
        revalidate();
    }
    void setBlurRadius(int px) { m_radius = px; revalidate(); }
    void setTint(const QColor &tint) { m_tint = tint; update(); }
    QColor tint() const { return m_tint; }
    // 背景内容发生变化时丢弃缓存（比如页面切换、滚动、窗口尺寸变化）。
    void revalidate() { m_dirty = true; update(); }
protected:
    void paintEvent(QPaintEvent *event) override;
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    void rebuild();
    QWidget *m_source = nullptr;
    int      m_radius = 16;
    int      m_passes = 3;
    QColor   m_tint;
    QPixmap  m_blurred;
    bool     m_dirty = true;
};
#endif // GLASSPANEL_H
