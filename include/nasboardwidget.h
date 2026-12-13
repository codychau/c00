#ifndef NASBOARDWIDGET_H
#define NASBOARDWIDGET_H
#include <QWidget>
#include <QVector>
#include <QHash>
#include <QRectF>
#include <QColor>
#include <QString>
#include "nasmodel.h"
class QPaintEvent;
class QResizeEvent;
class QMouseEvent;
class QEvent;
class QTimer;
class QPainter;
// NAS 面板：画成 2U 服务器前面板，点盘位把它"插进"阵列。样式基准见 doc/demos/30-nas-2u-panel.html。
class NasBoardWidget : public QWidget
{
    Q_OBJECT
public:
    struct Disk
    {
        QString device;
        QString label;          // sdb1
        QString fstype;
        QString mountpoint;
        qint64  bytes = 0;
        qint64  freeBytes = 0;
        bool    selectable = true;
        QString blockReason;
        bool    inOtherArray = false;
        bool    systemDisk   = false;
        bool    faulty       = false;
    };
    explicit NasBoardWidget(QWidget *parent = nullptr);
    void setDisks(const QVector<Disk> &disks);
    void setEngine(Nas::Engine engine);
    void setEngineLabel(const QString &text);
    // 成员顺序 = 条带顺序，所以这里存的是**有序**列表而不是集合。
    void setMembers(const QVector<QString> &orderedDevices);
    // 已在某个阵列/合并卷里的分区 → 盘位底下画一条该阵列的横线。
    struct SlotMark
    {
        QColor color;
        QString note;
    };
    void setSlotMarks(const QHash<QString, SlotMark> &marks);
    QVector<QString> members() const { return m_members; }
    // 活动 LED 的闪动（真实硬盘灯就是闪的；静止的黄灯会被读成"故障"）。
    void setBlink(bool on);
    // 高度由宽度按 2U 比例（482.6mm x 88.9mm = 5.43:1）算出， 三个尺寸函数口径一致，布局才拉不高它。
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    // 与 chassisRect 同一算法：给定宽度下机箱应有的高度。
    qreal idealHeight(int forWidth) const;
    // 自检辅助（无 GUI 断言用）。
    int diskCount() const { return m_disks.size(); }
    int slotCount() const { return m_slotRects.size(); }
    int memberCount() const { return m_members.size(); }
    QRectF slotRectAt(int i) const;
    int slotIndexAt(const QPointF &pos) const;
    int memberOrderOf(const QString &device) const;
    QString tipForSlot(int i) const;
signals:
    void slotClicked(const QString &device, int slotIndex);
    // 用户点了不可用的盘位；原因已由 judge 算好。
    void slotRejected(const QString &device, int slotIndex, const QString &why);
protected:
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
private:
    QRectF chassisRect() const;
    void relayout();
    void drawChassis(QPainter &p, const QRectF &c);
    void drawControlColumn(QPainter &p, const QRectF &area);
    void drawBay(QPainter &p, const Disk &d, int slot, const QRectF &r);
    void drawHandle(QPainter &p, const QRectF &bay);
    void drawVent(QPainter &p, const QRectF &bay);
    void drawBayLeds(QPainter &p, const QRectF &bay, const Disk &d, int order);
    void drawStripeBadge(QPainter &p, const QRectF &bay, int order);
    void drawDiagonalHatch(QPainter &p, const QRectF &r, const QColor &c);
    int diskIndexByDevice(const QString &device) const;
    // 按当前宽度压住 maximumHeight，防布局拉伸。
    void applyHeightLimit();
    static int columnsFor(int count);
    QVector<Disk> m_disks;
    QVector<QRectF> m_slotRects;
    QVector<QString> m_members;
    QHash<QString, SlotMark> m_slotMarks;
    Nas::Engine m_engine = Nas::Engine::Mdadm;
    QString m_engineLabel = QStringLiteral("mdadm");
    int m_hover = -1;
    bool m_blinkOn = true;
    QTimer *m_blinkTimer = nullptr;
};
#endif // NASBOARDWIDGET_H
