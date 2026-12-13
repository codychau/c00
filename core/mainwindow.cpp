#include <QApplication>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QEvent>
#include <QStackedWidget>
#include <QTabBar>
#include "mainwindow.h"
#include "theme.h"
#include "glasspanel.h"
#include "statuspage.h"
#include "scenepage.h"
#include "storagepage.h"
#include "entertainmentpage.h"
#include "desktoppage.h"
#include "aipage.h"
#include "servicepage.h"
#include "aboutpage.h"
#include "vmpage.h"
#include "logpage.h"
#include "mountpage.h"
#include "naspage.h"
#include "portalpage.h"
static constexpr int kSidebarWidth = 208;
static constexpr int kTopbarHeight = 52;
// 一条"导航行"。
class MainWindow::NavItem : public QPushButton
{
public:
    NavItem(const QString &icon, const QString &text, int stackIndex, QWidget *parent = nullptr)
        : QPushButton(icon + "  " + text, parent), m_stackIndex(stackIndex)
    {
        setObjectName("navItem");
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    int stackIndex() const { return m_stackIndex; }
private:
    int m_stackIndex;
};
MainWindow::MainWindow(const QString &portalConfig, QWidget *parent)
    : QMainWindow(parent), m_portalConfig(portalConfig)
{
    setWindowTitle("家用服务器工具箱");
    resize(1040, 800);
    auto *root = new QWidget(this);
    auto *rootLay = new QHBoxLayout(root);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(0);
    auto *side = new QWidget(root);
    side->setObjectName("sidebar");
    side->setFixedWidth(kSidebarWidth);
    auto *sideLay = new QVBoxLayout(side);
    sideLay->setContentsMargins(10, 14, 10, 12);
    sideLay->setSpacing(2);
    auto *brandRow = new QHBoxLayout();
    brandRow->setSpacing(10);
    auto *mark = new QLabel("🛠");
    mark->setObjectName("brandMark");
    mark->setAlignment(Qt::AlignCenter);
    mark->setFixedSize(34, 34);
    brandRow->addWidget(mark);
    auto *brandText = new QVBoxLayout();
    brandText->setSpacing(1);
    auto *brandName = new QLabel("家用服务器工具箱");
    brandName->setObjectName("brandName");
    auto *brandSub = new QLabel("Home Server Toolbox");
    brandSub->setObjectName("brandSub");
    brandText->addWidget(brandName);
    brandText->addWidget(brandSub);
    brandRow->addLayout(brandText);
    brandRow->addStretch();
    sideLay->addLayout(brandRow);
    sideLay->addSpacing(8);
    m_navLay = new QVBoxLayout();
    m_navLay->setSpacing(2);
    sideLay->addLayout(m_navLay);
    sideLay->addStretch(1);
    auto *mainCol = new QWidget(root);
    mainCol->setObjectName("mainCol");
    m_mainCol = mainCol;
    m_pages = new QStackedWidget(mainCol);
    // 页面内容（主板 + 概览右列）需要约 1000px；不给最小宽的话 堆栈会被压窄，右列溢出。
    mainCol->setMinimumWidth(1000);
    m_topbar = new GlassPanel(mainCol);
    m_topbar->setBackdropSource(m_pages);
    m_topbar->setFixedHeight(kTopbarHeight);
    m_topbar->setTint(Theme::alpha(QColor("#ffffff"), 12));
    auto *topLay = new QHBoxLayout(m_topbar);
    topLay->setContentsMargins(20, 11, 20, 11);
    topLay->setSpacing(10);
    m_title = new QLabel("系统状态仪表");
    m_title->setObjectName("pageTitle");
    m_subtitle = new QLabel();
    m_subtitle->setObjectName("pageSub");
    // 玻璃面板设了 WA_NoSystemBackground（背景自己画）。
    m_title->setAttribute(Qt::WA_TranslucentBackground, true);
    m_subtitle->setAttribute(Qt::WA_TranslucentBackground, true);
    topLay->addWidget(m_title);
    topLay->addWidget(m_subtitle);
    topLay->addStretch();
    rootLay->addWidget(side);
    rootLay->addWidget(mainCol, 1);
    setCentralWidget(root);
    mainCol->installEventFilter(this);
    auto *vmPage = new VMPage(this);
    addNav("监控", "📊", "状态仪表", new StatusPage(this),     "每 8 秒自动刷新");
    addNav("",     "🎬", "场景设定", new ScenePage(vmPage, this), "定时任务与自动化场景");
    addNav("",     "💾", "存储管理", new StoragePage(this),   "磁盘与挂载点");
    addNav("管理", "🖥️", "虚机管理", vmPage,                  "VirtualBox 与 QEMU/KVM");
    addNav("",     "📂", "文件挂载", new MountPage(this),      "SMB / NFS 挂载管理");
    addNav("",     "📁", "NAS", new NasPage(this),            "分区组 RAID 并导出 iSCSI 或 SMB");
    addNav("",     "⚙️", "服务控制", new ServicePage(this),    "systemd 服务");
    addNav("",     "🌐", "服务门户", new PortalPage(m_portalConfig, this), "本机端口与服务卡片");
    addNav("",     "📋", "日志管理", new LogPage(this),        "应用与系统日志");
    addNav("系统", "🎮", "娱乐选项", new EntertainmentPage(this), "音频与媒体输出");
    addNav("",     "🎨", "个性化桌面", new DesktopPage(this),    "壁纸与界面偏好");
    addNav("",     "🤖", "AI 选项", new AIPage(this),          "模型与推理服务");
    addNav("",     "ℹ️", "关于", new AboutPage(this),          "版本与系统信息");
    m_pages->setCurrentIndex(0);
    if (!m_items.isEmpty()) {
        m_items.first()->setChecked(true);
        if (m_title) m_title->setText(m_items.first()->property("plainText").toString());
    }
}
void MainWindow::relayoutMainCol()
{
    if (!m_mainCol || !m_pages || !m_topbar) return;
    const QRect a = m_mainCol->rect();
    m_pages->setGeometry(a);
    m_topbar->setGeometry(a.left(), a.top(), a.width(), kTopbarHeight);
    m_topbar->raise();
    m_topbar->revalidate();
}
bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_mainCol && event->type() == QEvent::Resize)
        relayoutMainCol();
    return QMainWindow::eventFilter(watched, event);
}
void MainWindow::addNav(const QString &group, const QString &icon,
                        const QString &text, QWidget *page, const QString &sub)
{
    if (!group.isEmpty()) {
        auto *sep = new QLabel(group, nullptr);
        sep->setObjectName("navSep");
        m_navLay->addSpacing(8);
        m_navLay->addWidget(sep);
    }
    const int stackIndex = m_pages->count();
    m_pages->addWidget(page);
    auto *item = new NavItem(icon, text, stackIndex);
    m_navLay->addWidget(item);
    m_items.append(item);
    connect(item, &QPushButton::clicked, this, [this, item]() {
        for (NavItem *other : m_items)
            if (other != item) other->setChecked(false);
        item->setChecked(true);
        m_pages->setCurrentIndex(item->stackIndex());
        if (m_title) m_title->setText(item->property("plainText").toString());
        if (m_subtitle) m_subtitle->setText(item->property("subText").toString());
        if (m_topbar) m_topbar->revalidate();
    });
    // 顶栏标题用纯文字（不带 emoji），副标题按页给出；预先存好避免每次切换再算。
    item->setProperty("plainText", text);
    item->setProperty("subText", sub);
}
