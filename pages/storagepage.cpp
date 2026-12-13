#include "storagepage.h"
#include "theme.h"
#include "storagedevicepage.h"
#include "formatdialog.h"
#include <QGroupBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
static constexpr int kTopbarInset = 52;
StoragePage::StoragePage(QWidget *parent)
    : QWidget(parent)
{
    auto *outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, kTopbarInset, 0, 0);
    outerLayout->setSpacing(0);
    auto *body = new QWidget();
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(16, 16, 16, 16);
    bodyLayout->setSpacing(12);
    auto *deviceGroup = new QGroupBox("存储设备管理");
    auto *deviceLayout = new QVBoxLayout(deviceGroup);
    m_devicePage = new StorageDevicePage(deviceGroup);
    deviceLayout->addWidget(m_devicePage);
    bodyLayout->addWidget(deviceGroup, 1);
    outerLayout->addWidget(body, 1);
    m_statusBar = new QWidget();
    m_statusBar->setObjectName("storageStatusBar");
    {
        const QString surf  = Theme::surface().name(QColor::HexRgb);
        const QString bdr   = Theme::border().name(QColor::HexRgb);
        const QString dim   = Theme::textDim().name(QColor::HexRgb);
        const QString btn   = Theme::surface2().name(QColor::HexRgb);
        const QString btnH  = Theme::surface3().name(QColor::HexRgb);
        const QString acc   = Theme::accent().name(QColor::HexRgb);
        m_statusBar->setStyleSheet(
            QString("#storageStatusBar {"
                    "  background: %1; border-top: 1px solid %2;"
                    "}"
                    "#storageStatusBar QLabel { color: %3; font-size: 12px; }"
                    "#storageStatusBar QPushButton {"
                    "  background: %4; color: %7; padding: 2px 12px;"
                    "  border-radius: 3px; font-size: 11px;"
                    "}"
                    "#storageStatusBar QPushButton:hover { background: %5; }"
                    "#storageStatusBar QProgressBar {"
                    "  border: 1px solid %2; border-radius: 3px;"
                    "  background: %1; height: 16px; text-align: center;"
                    "  color: %3; font-size: 10px;"
                    "}"
                    "#storageStatusBar QProgressBar::chunk {"
                    "  background: %6; border-radius: 2px;"
                    "}").arg(surf).arg(bdr).arg(dim).arg(btn).arg(btnH)
                       .arg(acc).arg(Theme::onAccent().name(QColor::HexRgb)));
    }
    auto *barLayout = new QHBoxLayout(m_statusBar);
    barLayout->setContentsMargins(0, 0, 0, 0);
    m_statusIcon = new QLabel("✅  就绪");
    barLayout->addWidget(m_statusIcon);
    m_progressBar = new QProgressBar();
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setTextVisible(true);
    m_progressBar->setFixedWidth(180);
    m_progressBar->setVisible(false);
    barLayout->addWidget(m_progressBar);
    barLayout->addStretch();
    m_restoreBtn = new QPushButton("📂 恢复窗口");
    m_restoreBtn->setVisible(false);
    connect(m_restoreBtn, &QPushButton::clicked, this, [this]() {
        auto *dlg = findChild<FormatDialog *>();
        if (dlg) {
            dlg->show();
            dlg->raise();
            dlg->activateWindow();
        }
    });
    barLayout->addWidget(m_restoreBtn);
    outerLayout->addWidget(m_statusBar);
    connect(m_devicePage, &StorageDevicePage::formatProgress,
            this, &StoragePage::onFormatProgress);
    connect(m_devicePage, &StorageDevicePage::formatFinished,
            this, &StoragePage::onFormatFinished);
}
void StoragePage::onFormatProgress(int percent, const QString &status)
{
    m_statusIcon->setText("⚠️  " + status);
    m_progressBar->setVisible(true);
    m_progressBar->setValue(percent);
    m_restoreBtn->setVisible(true);
}
void StoragePage::onFormatFinished(bool success)
{
    m_progressBar->setVisible(false);
    m_progressBar->setValue(0);
    m_restoreBtn->setVisible(false);
    m_statusIcon->setText(success ? "✅  格式化完成" : "❌  格式化失败");
}
