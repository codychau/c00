#ifndef PCIDIALOG_H
#define PCIDIALOG_H
#include <QDialog>
#include <QTableWidget>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QVector>
// 单个 PCI 设备信息。
struct PCIDeviceInfo {
    QString bdf;
    QString desc;
    QString driver;
    bool selected = false;
};
class PCIDialog : public QDialog
{
    Q_OBJECT
public:
    explicit PCIDialog(QWidget *parent = nullptr);
    QStringList selectedBDFs() const;
    // 预勾选已有 BDF。
    void selectBDF(const QString &bdf);
private slots:
    void applyFilter(const QString &text);
    void toggleRow(int row, int col);
    void updateStatus();
private:
    void loadPCIDevices();
    void populateTable();
    QVector<PCIDeviceInfo> m_allDevices;
    QVector<PCIDeviceInfo> m_filtered;
    QTableWidget *m_table;
    QLineEdit    *m_searchEdit;
    QLabel       *m_statusLabel;
};
#endif // PCIDIALOG_H
