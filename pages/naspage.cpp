#include "naspage.h"
#include "theme.h"
#include "adminhelper.h"
#include "containerdetect.h"
#include <QProcess>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QGroupBox>
#include <QCheckBox>
#include <QComboBox>
#include <QStandardItemModel>
#include <QLineEdit>
#include <QRandomGenerator>
#include <QSpinBox>
#include <QLabel>
#include <QPushButton>
#include <QMessageBox>
#include <QInputDialog>
#include <QTextStream>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QHostAddress>
#include <QRegularExpression>
#include <QList>
#include <QButtonGroup>
#include <QRadioButton>
#include <QAbstractButton>
#include <QStandardPaths>
#include <QApplication>
#include <QScrollArea>
#include <QFrame>
#include <QTabWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QDirIterator>
#include <QDateTime>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QTextCursor>
#include <QTimer>
#include <QStyle>
#include <QEvent>
#include <QFontMetrics>
#include <QHash>
#include <algorithm>
static constexpr int kTopbarInset = 52;
static const QString kInstallBtnText = QString::fromUtf8("点击此按钮一键安装依赖的组件");
static const QString kJellyfinInstallBtnText =
    QString::fromUtf8("安装 Jellyfin（官方 tarball + ffmpeg，一次授权）");
static constexpr int kInstallTimeoutMs = 20 * 60 * 1000;
// 下拉框下标 → 引擎。
static Nas::Engine engineFromIndex(int i)
{
    switch (i) {
    case 1:  return Nas::Engine::MergerFs;
    case 2:  return Nas::Engine::MirrorRs;
    default: return Nas::Engine::Mdadm;
    }
}
// 标签页的高度只看**当前页**，不取各页最大值。
class PageSizedTabWidget : public QTabWidget
{
public:
    using QTabWidget::QTabWidget;
    QSize sizeHint() const override        { return forCurrentPage(false); }
    QSize minimumSizeHint() const override { return forCurrentPage(true); }
    // 把高度**钉死**到「当前页 sizeHint + 标签条与边框」。
    void syncToCurrentPage()
    {
        QWidget *cur = currentWidget();
        if (!cur) return;
        setFixedHeight(chrome() + cur->sizeHint().height());
    }
private:
    // 标签条加边框占的高度，用 Qt 自己的算法算（整排标签页的 sizeHint 减去 最宽那页的 sizeHint），不写死像素数 —— 换样式这两个数都会变。
    int chrome() const
    {
        int widest = 0;
        for (int i = 0; i < count(); ++i)
            widest = qMax(widest, widget(i)->sizeHint().height());
        return QTabWidget::sizeHint().height() - widest;
    }
    QSize forCurrentPage(bool minimum) const
    {
        QWidget *cur = currentWidget();
        const QSize page = cur ? (minimum ? cur->minimumSizeHint() : cur->sizeHint())
                               : QSize(0, 0);
        return QSize(QTabWidget::sizeHint().width(), chrome() + page.height());
    }
};
// 策略下拉的下标 → MergerPolicy。
static Nas::MergerPolicy policyFromIndex(int i)
{
    switch (i) {
    case 1:  return Nas::MergerPolicy::Ff;
    case 2:  return Nas::MergerPolicy::Lfs;
    default: return Nas::MergerPolicy::Mfs;
    }
}
// 换 role 属性后必须重新 polish。
static void setRole(QWidget *w, const char *role)
{
    if (!w) return;
    if (w->property("role").toByteArray() == role) return;
    w->setProperty("role", role);
    w->style()->unpolish(w);
    w->style()->polish(w);
    w->update();
}
static QString runCapture(const QString &prog, const QStringList &args)
{
    QProcess p;
    p.start(prog, args);
    if (!p.waitForFinished(4000)) { p.kill(); p.waitForFinished(500); return QString(); }
    return QString::fromUtf8(p.readAllStandardOutput());
}
// 从 lsblk 拿分区列表（含 SIZE / AVAIL 需要的信息）。
static QByteArray captureLsblk()
{
    QProcess p;
    p.start("lsblk", {"-J", "-b", "-o",
                      "NAME,TYPE,FSTYPE,MOUNTPOINT,SIZE,LABEL,UUID"});
    if (!p.waitForFinished(6000)) { p.kill(); p.waitForFinished(500); return QByteArray(); }
    return p.readAllStandardOutput();
}
// 承载 /、/boot、/boot/efi 的设备（含 LVM / LUKS 底下真正的分区）。
static QSet<QString> systemPartitionDevices(const QString &mounts)
{
    QSet<QString> out;
    QStringList dmNames;
    for (const QString &line : mounts.split('\n')) {
        const QStringList f = line.split(' ');
        if (f.size() < 2) continue;
        const QString dev = f[0];
        const QString mnt = Container::hostViewPath(f[1]);
        if (!dev.startsWith(QLatin1String("/dev/"))) continue;
        const bool critical = mnt == QLatin1String("/")
                           || mnt == QLatin1String("/boot")
                           || mnt.startsWith(QLatin1String("/boot/"));
        if (!critical) continue;
        out.insert(dev);
        const QString base0 = dev.mid(5);
        if (base0.startsWith(QLatin1String("dm-")))
            dmNames << base0;
        else if (base0.startsWith(QLatin1String("mapper/")))
            dmNames << base0.mid(7);
    }
    const QStringList blocks = QDir(QStringLiteral("/sys/block")).entryList(QDir::Dirs);
    for (const QString &b : blocks) {
        if (!b.startsWith(QLatin1String("dm-"))) continue;
        QFile nameF(QStringLiteral("/sys/block/%1/dm/name").arg(b));
        QString dmName;
        if (nameF.open(QIODevice::ReadOnly | QIODevice::Text))
            dmName = QString::fromUtf8(nameF.readAll()).trimmed();
        if (!dmNames.contains(b) && !dmNames.contains(dmName)) continue;
        const QDir slaves(QStringLiteral("/sys/block/%1/slaves").arg(b));
        for (const QString &s : slaves.entryList(QDir::AllEntries | QDir::System
                                                | QDir::NoDotAndDotDot))
            out.insert(QStringLiteral("/dev/") + s);
    }
    return out;
}
NasPage::NasPage(QWidget *parent)
    : QWidget(parent)
{
    auto *pageLayout = new QVBoxLayout(this);
    pageLayout->setContentsMargins(0, kTopbarInset, 0, 0);
    pageLayout->setSpacing(0);
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // 只要竖条，横条关掉。
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *content = new QWidget();
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(10, 0, 10, 8);
    layout->setSpacing(8);
    scroll->setWidget(content);
    pageLayout->addWidget(scroll, 1);
    m_installAllBtn = new QPushButton(kInstallBtnText);
    m_installAllBtn->setProperty("role", "install");
    m_installAllBtn->setToolTip(QString::fromUtf8("检测缺失组件，用系统自带的包管理器安装。"));
    connect(m_installAllBtn, &QPushButton::clicked, this, &NasPage::onInstallAllDepsClicked);
    layout->addWidget(m_installAllBtn);
    m_installLog = new QPlainTextEdit();
    m_installLog->setReadOnly(true);
    m_installLog->setProperty("role", "mono");
    m_installLog->setFixedHeight(150);
    // 只留最近 400 行：apt 的进度输出能刷上千行，不设上限长跑会一直吃内存。
    m_installLog->setMaximumBlockCount(400);
    m_installLog->setVisible(false);
    layout->addWidget(m_installLog);
    m_installTimer = new QTimer(this);
    m_installTimer->setSingleShot(true);
    connect(m_installTimer, &QTimer::timeout, this, [this]() {
        if (!m_installProc || m_installProc->state() == QProcess::NotRunning) return;
        m_installTimedOut = true;
        appendInstallLog(QString::fromUtf8("!! 超过 20 分钟没有结束，已中止。"
                                           "通常是镜像源太慢或不可达，可稍后重试。"));
        m_installProc->kill();
    });
    auto *topRow = new QHBoxLayout();
    topRow->addWidget(new QLabel("实现"));
    m_engine = new QComboBox();
    m_engine->addItem("mdadm（内核 RAID，稳）");
    m_engine->addItem("mergerfs 合并目录（第三方 FUSE）");
    m_engine->addItem("nasrs 镜像 RAID1（文件存两份，读其中一份）");
    // 三条路线的可用性差别很大，下拉框里就要说清。
    m_engine->setItemData(0, "内核 mdadm 建阵列，稳，但要 root 与 mdadm 包。", Qt::ToolTipRole);
    m_engine->setItemData(1, "第三方 mergerfs：把几个分区已有的挂载点并成一个目录。"
                             "普通用户权限，不建文件、不碰分区、不抹数据。"
                             "可用容量 = 各分区空闲之和。没有条带，也没有冗余：坏一块盘，"
                             "丢的是那块盘上的文件。需要 mergerfs 与 /dev/fuse。", Qt::ToolTipRole);
    m_engine->setItemData(2, "自研引擎把主目录完整拷到副本目录，访问者读其中一份。"
                             "不要 root、不要内核模块，现在就能用；可用容量是一份。", Qt::ToolTipRole);
    connect(m_engine, &QComboBox::currentIndexChanged, this, &NasPage::onEngineChanged);
    topRow->addWidget(m_engine);
    topRow->addStretch(1);
    m_envLabel = new QLabel("检测环境…");
    m_envLabel->setProperty("role", "mute");
    topRow->addWidget(m_envLabel);
    // topRow 固定高度，不参与竖直拉伸。
    layout->addLayout(topRow);
    m_board = new NasBoardWidget();
    // 不给 stretch：机箱自己定高度，多余竖直空间留给参数区。之前给 stretch=1，画板吃掉整页剩余高度， 于是 sizeHint 改小也白改，机箱被拉回高个子。
    layout->addWidget(m_board);
    // 面板只报"用户点了哪个盘位"，插入/拔出的语义在这里决定。
    connect(m_board, &NasBoardWidget::slotClicked, this, &NasPage::onSlotClicked);
    connect(m_board, &NasBoardWidget::slotRejected, this, &NasPage::onSlotRejected);
    m_arrayLegend = new QLabel();
    m_arrayLegend->setProperty("role", "mute");
    m_arrayLegend->setWordWrap(true);
    m_arrayLegend->setVisible(false);
    layout->addWidget(m_arrayLegend);
    m_arrayBox = new QWidget();
    m_arrayBox->setObjectName("arrayBox");
    // 只是容器，不给它吸收页面富余高度（画板和标签页都栽过这个坑）。
    m_arrayBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *arrayV = new QVBoxLayout(m_arrayBox);
    arrayV->setContentsMargins(0, 8, 0, 0);
    m_arrayForm = new QFormLayout();
    m_arrayForm->setContentsMargins(0, 0, 0, 0);
    arrayV->addLayout(m_arrayForm);
    // 不直接挂到页面上：整个阵列区（名称 / 条带 / 写入策略 / 两份目录与同步） 搬进「RAID 带区卷」标签页，见下面建标签的地方。
    m_arrayBox->setVisible(false);
    m_tabs = new PageSizedTabWidget();
    // 按内容高度，不吸收页面多余空间。否则它会吃掉画板下方的全部富余 高度，把画板顶到中间，看起来就是机箱上方一大片空白。
    m_tabs->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_svcTab = new QWidget();
    auto *outer = new QVBoxLayout(m_svcTab);
    outer->setContentsMargins(0, 8, 0, 0);
    auto *modeRow = new QHBoxLayout();
    m_modeIscsi = new QRadioButton("iSCSI 块存储");
    m_modeSmb   = new QRadioButton("SMB 文件共享");
    m_modeIscsi->setToolTip("导出为 iSCSI LUN，发起端拿到的是裸块设备，自己格式化。");
    m_modeSmb->setToolTip("用 Samba 把该分区的挂载点作为共享目录导出。只读文件，不碰分区数据。");
    // 「RAID 挂载目录」那个单选撤掉了：它属于"盘怎么拼"，不属于"卷怎么交出去"， 而且只在 mergerfs 引擎下可选 —— 选着 mdadm 时它摆在那儿却点不动。
    m_modeIscsi->setChecked(true);
    m_modeGroup = new QButtonGroup(this);
    m_modeGroup->addButton(m_modeIscsi);
    m_modeGroup->addButton(m_modeSmb);
    modeRow->addWidget(m_modeIscsi);
    modeRow->addWidget(m_modeSmb);
    outer->addLayout(modeRow);
    m_modeHint = new QLabel();
    m_modeHint->setWordWrap(true);
    m_modeHint->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_modeHint->setProperty("role", "mute");
    outer->addWidget(m_modeHint);
    m_iscsiBox = new QWidget();
    // 只是给一组控件做显隐的容器，不该吸收页面富余高度； 不设 Fixed 的话它会被拉到内容高度的两倍以上。
    m_iscsiBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *form = new QFormLayout(m_iscsiBox);
    form->setContentsMargins(0, 0, 0, 0);
    m_volName = new QLineEdit();
    m_volName->setPlaceholderText("nas-data（创建时要手输核对）");
    auto *step2 = new QLabel(QString::fromUtf8("② 卷名与写入策略：给这卷起个名，选新文件落到哪块盘"));
    step2->setWordWrap(true);
    step2->setStyleSheet("font-weight:bold;");
    m_arrayForm->addRow(QString(), step2);
    m_arrayForm->addRow("名称", m_volName);
    // 副本目录名是由卷名推的，所以名字一改，镜像格与共享路径就得跟着重算。
    connect(m_volName, &QLineEdit::textChanged, this, [this]() {
        refreshMirrorBox();
        refreshMergerBox();
    });
    m_chunk = new QSpinBox();
    m_chunk->setRange(4, 16384);
    m_chunk->setValue(512);
    m_chunk->setSuffix(" KiB");
    m_chunk->setToolTip("条带粒度。大文件顺序读：越大越好；小块随机写：越小越好。");
    m_arrayForm->addRow("条带粒度", m_chunk);
    m_policy = new QComboBox();
    m_policy->setObjectName("mergerPolicy");
    m_policy->addItem(Nas::mergerPolicyLabel(Nas::MergerPolicy::Mfs));
    m_policy->addItem(Nas::mergerPolicyLabel(Nas::MergerPolicy::Ff));
    m_policy->addItem(Nas::mergerPolicyLabel(Nas::MergerPolicy::Lfs));
    m_policy->setItemData(0, Nas::mergerPolicyNote(Nas::MergerPolicy::Mfs), Qt::ToolTipRole);
    m_policy->setItemData(1, Nas::mergerPolicyNote(Nas::MergerPolicy::Ff), Qt::ToolTipRole);
    m_policy->setItemData(2, Nas::mergerPolicyNote(Nas::MergerPolicy::Lfs), Qt::ToolTipRole);
    m_policy->setToolTip(Nas::mergerPolicyNote(Nas::MergerPolicy::Mfs));
    connect(m_policy, &QComboBox::currentIndexChanged, this, [this](int) {
        refreshMergerBox();
        setStatus(Nas::mergerPolicyNote(policyFromIndex(m_policy->currentIndex())));
    });
    m_arrayForm->addRow("写入策略", m_policy);
    m_membersWarn = new QLabel();
    m_membersWarn->setObjectName("membersWarn");
    m_membersWarn->setWordWrap(true);
    // 纯文本：nasmodel 那两条成员告警本来就是纯文字，没有标签可解。
    m_membersWarn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_membersWarn->setProperty("role", "bad");
    m_membersWarn->setVisible(false);
    m_membersAckBtn = new QPushButton(QString::fromUtf8("知道了"));
    m_membersAckBtn->setObjectName("membersAckBtn");
    m_membersAckBtn->setToolTip(QString::fromUtf8(
        "把「同一块盘」这件事确认下来，同步、查副本、挂载随之放行。\n"
        "记住的是这一组分区 —— 换了分区组合就要重新确认，不是一次性设置。"));
    m_membersAckBtn->setVisible(false);
    auto *warnRowW = new QWidget();
    auto *warnRow = new QHBoxLayout(warnRowW);
    warnRow->setContentsMargins(0, 0, 0, 0);
    warnRow->addWidget(m_membersWarn, 1);
    warnRow->addWidget(m_membersAckBtn);
    m_arrayForm->addRow(QString(), warnRowW);
    m_membersWarnRow = warnRowW;
    m_membersWarnRow->setVisible(false);
    connect(m_membersAckBtn, &QPushButton::clicked, this, &NasPage::onMembersAckSameDisk);
    m_iqn = new QLineEdit(Nas::makeIqn("local", "26-11", "01"));
    m_iqn->setToolTip("iqn.<YY-MM>.<反序域名>:<名字>。域名乱填可能与别的 target 撞名。");
    form->addRow("iSCSI IQN", m_iqn);
    m_portal = new QLineEdit();
    m_portal->setPlaceholderText("本机内网地址，如 192.168.1.10");
    m_portal->setToolTip("portal 绑定地址。留空会让 target 监听 0.0.0.0，等于对全网开放 3260。");
    form->addRow("监听地址", m_portal);
    m_portalNote = new QLabel("网段限制不由这里实现：LIO 只认 initiator IQN。"
                              "要限网段需另配 nftables（页面会给出对应命令）。");
    m_portalNote->setWordWrap(true);
    m_portalNote->setProperty("role", "mute");
    form->addRow("", m_portalNote);
    m_anonAcl = new QCheckBox("允许未登记 IQN 的发起端（仅调试，任何能连上端口的主机都能读写）");
    m_anonAcl->setChecked(false);
    form->addRow(QString(), m_anonAcl);
    outer->addWidget(m_iscsiBox);
    m_smbBox = new QWidget();
    // 只是给一组控件做显隐的容器，不该吸收页面富余高度； 不设 Fixed 的话它会被拉到内容高度的两倍以上。
    m_smbBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *sform = new QFormLayout(m_smbBox);
    sform->setContentsMargins(0, 0, 0, 0);
    m_smbName = new QLineEdit();
    m_smbName->setPlaceholderText("nas-share");
    m_smbName->setToolTip("\\\\主机\\<共享名>。不能含 \\ / * ? \" < > | :，不能叫 IPC$ 或 HOMES。");
    sform->addRow("共享名", m_smbName);
    m_smbPath = new QLineEdit();
    m_smbPath->setPlaceholderText("选分区后自动填它的挂载点");
    m_smbPath->setToolTip("被共享的目录。只能绝对路径；命中系统/家目录挂载点会红字警告。");
    // 沿用已有卷时这一格是只读的、值是检测来的 —— tooltip 要跟着换，基准文案存下来 才还原得回去（与「创建并挂载」的 baseTip 同一套做法）。
    m_smbPath->setProperty("baseTip", m_smbPath->toolTip());
    sform->addRow("共享路径", m_smbPath);
    m_smbAuth = new QComboBox();
    m_smbAuth->addItem("需账号密码（推荐）", int(Nas::SmbAuth::Password));
    m_smbAuth->addItem("匿名只读", int(Nas::SmbAuth::GuestRO));
    m_smbAuth->addItem("匿名可写（危险）", int(Nas::SmbAuth::GuestRW));
    m_smbAuth->setCurrentIndex(0);
    sform->addRow("访问方式", m_smbAuth);
    m_smbUser = new QLineEdit(Nas::currentUserName());
    m_smbUser->setToolTip("Samba 以这个 Linux 用户的权限读写文件。");
    sform->addRow("映射用户", m_smbUser);
    m_smbWrite = new QCheckBox("允许写入（只读共享请取消）");
    m_smbWrite->setChecked(true);
    sform->addRow("可写", m_smbWrite);
    outer->addWidget(m_smbBox);
    m_mergerBox = buildMergerBox();
    m_mergerBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    arrayV->insertWidget(0, m_mergerBox);
    m_mergerBox->setVisible(false);
    m_fsBox = buildRaidFsBox();
    m_fsBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_fsBox->setVisible(false);
    m_mirrorBox = buildMirrorBox();
    m_mirrorBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    arrayV->addWidget(m_mirrorBox);
    m_mirrorBox->setVisible(false);
    m_smbWarn = new QLabel();
    m_smbWarn->setWordWrap(true);
    // 纯文本，不是富文本 —— 这一句是**为高度写的**。
    m_smbWarn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    outer->addWidget(m_smbWarn);
    m_blockNote = new QLabel();
    m_blockNote->setObjectName("blockNote");
    m_blockNote->setWordWrap(true);
    m_blockNote->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_blockNote->setProperty("role", "warn");
    m_blockNote->setVisible(false);
    outer->addWidget(m_blockNote);
    m_smbBox->setVisible(false);
    m_exportBtn = new QPushButton("② 导出 iSCSI");
    m_exportBtn->setEnabled(false);
    connect(m_exportBtn, &QPushButton::clicked, this, &NasPage::onExportClicked);
    m_teardownBtn = new QPushButton("撤销导出");
    m_teardownBtn->setEnabled(false);
    connect(m_teardownBtn, &QPushButton::clicked, this, &NasPage::teardownIscsi);
    m_smbPassBtn = new QPushButton("设 Samba 密码…");
    m_smbPassBtn->setToolTip("给映射用户设一个 Samba 密码：别的电脑打开共享时用它登录。");
    connect(m_smbPassBtn, &QPushButton::clicked, this, [this]() {
        const QString user = m_smbUser->text().trimmed();
        if (user.isEmpty()) { setStatus("先填映射用户", true); return; }
        askSambaPassword(user);
    });
    auto *svcBtnRow = new QHBoxLayout();
    svcBtnRow->setContentsMargins(0, 0, 0, 0);
    svcBtnRow->addStretch(1);
    svcBtnRow->addWidget(m_exportBtn);
    svcBtnRow->addWidget(m_teardownBtn);
    svcBtnRow->addWidget(m_smbPassBtn);
    outer->addLayout(svcBtnRow);
    // 页内富余高度的去处。竖直策略钉成 Fixed 只保证「控件不会被拉长」，富余 空间本身还得有个落点 —— 没有这一条，布局会把它摊给能长的那几项。
    outer->addStretch(1);
    m_raidTab = new QWidget();
    auto *raidV = new QVBoxLayout(m_raidTab);
    raidV->setContentsMargins(0, 8, 0, 0);
    m_raidHint = new QLabel("先在机箱上点选分区：≥2 个分区才能拼阵列"
                            "（mdadm 条带 / mergerfs 合并 / 镜像要正好 2 个）。");
    m_raidHint->setWordWrap(true);
    m_raidHint->setProperty("role", "mute");
    raidV->addWidget(m_raidHint);
    raidV->addWidget(m_arrayBox);
    raidV->addWidget(m_fsBox);
    m_createBtn = new QPushButton("① 创建阵列");
    // 这句话按引擎不同该不一样：mdadm 会格式化成员分区，镜像只建两份目录 （mergerfs 没有这一条按钮了）。
    m_createBtn->setToolTip("按当前引擎创建；点下去会先列出要执行的步骤，确认后才动手");
    connect(m_createBtn, &QPushButton::clicked, this, &NasPage::createArray);
    auto *raidBtnRow = new QHBoxLayout();
    raidBtnRow->setContentsMargins(0, 0, 0, 0);
    raidBtnRow->addStretch(1);
    raidBtnRow->addWidget(m_createBtn);
    raidV->addLayout(raidBtnRow);
    raidV->addStretch(1);
    m_tabs->addTab(m_raidTab, "RAID 带区卷");
    m_tabs->addTab(m_svcTab, "文件共享服务");
    m_tabs->addTab(buildExtensionsTab(), "扩展服务");
    // 切页 = 换"当前页"，PageSizedTabWidget 给的高度跟着变，得通知布局重量。
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int){ syncTabHeight(); });
    // 高度由 PageSizedTabWidget 按当前页给。这里不钉 maximumHeight： 钉一个数是过期的 —— 引擎一切换、显隐一变，最宽那页就换了。
    layout->addWidget(m_tabs);
    auto *btnRow = new QHBoxLayout();
    m_status = new QLabel("就绪");
    m_status->setProperty("role", "mute");
    // 状态栏这句话不能决定整页宽度：QLabel 不折行时 minimumSizeHint 就是整句话 的宽度。
    m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_status->setMinimumWidth(0);
    m_status->installEventFilter(this);
    btnRow->addWidget(m_status, 1);
    // 模式互斥切换：只刷新显隐与警告，不重算成员。
    connect(m_modeGroup, &QButtonGroup::buttonToggled, this, [this](QAbstractButton *, bool on){
        if (on && !m_syncingExportMode)
            syncExportMode(m_board->members().size());
    });
    connect(m_smbAuth, &QComboBox::currentIndexChanged, this, &NasPage::refreshSmbWarning);
    connect(m_smbPath, &QLineEdit::textChanged, this, &NasPage::refreshSmbWarning);
    connect(m_smbName, &QLineEdit::textChanged, this, &NasPage::refreshSmbWarning);
    connect(m_smbUser, &QLineEdit::textChanged, this, &NasPage::refreshSmbWarning);
    connect(m_smbWrite, &QCheckBox::toggled, this, &NasPage::refreshSmbWarning);
    m_refreshBtn = new QPushButton("刷新");
    connect(m_refreshBtn, &QPushButton::clicked, this, &NasPage::refresh);
    btnRow->addWidget(m_refreshBtn);
    layout->addLayout(btnRow);
    // 页面剩余高度全部沉到底部。
    layout->addStretch(1);
    // 名称只有非空才允许创建，所以每次按键都要重算。
    connect(m_volName, &QLineEdit::textChanged, this, [this](const QString &){ updateSummary(); });
    connect(&m_ctl, &NasController::stepStarted, this,
            [this](int, const QString &describe) { m_runStepDescribe = describe; });
    connect(&m_ctl, &NasController::stepFinished, this, &NasPage::showStepLog);
    connect(&m_ctl, &NasController::allFinished, this, &NasPage::onAllFinished);
    onEngineChanged(m_engine->currentIndex());
    refresh();
}
void NasPage::onEngineChanged(int index)
{
    if (index == 0 && !mdadmAllowedForSelection()) {
        m_engine->setCurrentIndex(1);
        setStatus(QString::fromUtf8("这些分区已经在合并卷里：mdadm 会抹掉它们。"
                                    "可以继续用 mergerfs 扩容，或改用 nasrs 镜像复制到别的盘。"),
                  true);
        return;
    }
    const Nas::Engine e = engineFromIndex(index);
    m_board->setEngine(e);
    // 换引擎 = 换"能不能用"的判据，必须重新判定， 否则界面上还停留在上一个引擎的可选性。
    refresh();
    // 三条路线的危险程度不同，这里只切视图： mdadm 会抹掉所选分区的文件系统（mdadm --create 写 superblock） nasrs。
    updateSummary();
}
// 装包补不了的几样前置条件。每条都带上"那你自己该怎么补"，因为这条链的 尽头没有按钮可点 —— 不给处置办法的红字只会让人去搜错误。
QStringList NasPage::nonPackageBlockers() const
{
    QStringList b;
    const bool iscsi = !m_modeSmb || m_modeIscsi->isChecked();
    if (iscsi && !m_env.configfsMounted)
        b << QString::fromUtf8("configfs 未挂载 —— sudo mount -t configfs configfs /sys/kernel/config");
    if (iscsi && !m_env.kernelModules)
        b << QString::fromUtf8("内核目录里没找到 target_core_mod 模块文件"
                               "（若内核已把 LIO 编进去，这条可以忽略）");
    if (m_engine && engineFromIndex(m_engine->currentIndex()) == Nas::Engine::MirrorRs
        && !m_env.nasrsBinary)
        b << QString::fromUtf8("nasrs 引擎不在程序旁边 —— 它随本程序一起发布，不是发行版的包");
    return b;
}
void NasPage::refreshBlockNote()
{
    if (!m_blockNote) return;
    const QStringList b = nonPackageBlockers();
    if (b.isEmpty()) { m_blockNote->setVisible(false); syncTabHeight(); return; }
    // 一条一行话、用「·」连着写，不用 \n：纯文本标签里有 \n 时 minimumSizeHint 是整句话的宽度（本页 m_status 那段就是为这个写的）。
    m_blockNote->setText(QString::fromUtf8
        ("下面这几项一键安装管不了（不是缺软件包），用到 iSCSI 导出前得先处理： · ")
        + b.join(QString::fromUtf8(" · ")));
    m_blockNote->setVisible(true);
    syncTabHeight();
}
// 把"环境探测结果"翻译成界面上的两处提示：右上角的缺失标签 + 页顶通栏按钮。
void NasPage::syncEnvAndInstallUi()
{
    const QStringList lack = m_env.missingDepLabels;
    const QStringList installable = Nas::packagesToInstall(m_env.pkg, m_env.missingDeps);
    const bool canBuildMerger = Nas::mergerfsSourceInstallable(m_env.pkg, m_env.missingDeps);
    if (lack.isEmpty()) {
        m_envLabel->setVisible(false);
    } else {
        QString hint = "缺少：" + lack.join("、");
        if (m_env.pkg == Nas::Pkg::None)
            hint += QString::fromUtf8("（系统里没有 dnf / apt-get / pacman，得自己装）");
        else if (installable.isEmpty() && !canBuildMerger)
            hint += QString::fromUtf8("（%1 的官方仓库里没有这些的包，页顶按钮帮不上，要自己装）")
                        .arg(Nas::pkgManagerName(m_env.pkg));
        m_envLabel->setText(hint);
        // 整页的横向滚动条已关：万一这句被列到比窗口还宽，右侧是 直接裁掉、不是省略号，鼠标停一下能读全。正常情况下这句不会长到那么宽。
        m_envLabel->setToolTip(hint);
        m_envLabel->setStyleSheet("color:" + Theme::bad().name());
        m_envLabel->setVisible(true);
    }
    refreshBlockNote();
    if (m_installAllBtn) {
        const bool busy = m_installProc && m_installProc->state() != QProcess::NotRunning;
        const bool canInstall = m_env.pkg != Nas::Pkg::None
                                && (!installable.isEmpty() || canBuildMerger);
        m_installAllBtn->setVisible(canInstall || busy);
        if (busy) {
            m_installAllBtn->setToolTip(QString::fromUtf8("安装进行中，日志在下方…"));
        } else if (canInstall) {
            QString tip = QString::fromUtf8("包管理器：%1\n缺：%2\n"
                                            "点一下先看确认框（列出会跑哪几条命令），再输 sudo 密码。")
                              .arg(Nas::pkgManagerName(m_env.pkg),
                                   m_env.missingDepLabels.join(QString::fromUtf8("、")));
            if (canBuildMerger && installable.isEmpty())
                tip += QString::fromUtf8("\nmergerfs 这家没有现成的包：会从源码编（自带 libfuse，"
                                         "要 g++/make，几分钟）。");
            m_installAllBtn->setToolTip(tip);
        }
    }
    // Jellyfin 那一格跟着同一份 Env 重画：判据只有 refreshJellyfinBox 一处。
    refreshJellyfinBox();
}
// 仅供离线探针：塞进一个假的环境结果，然后走**与线上完全相同**的那段同步 代码。刻意不复用探针自己的判断，否则测的是探针而不是页面。
void NasPage::setEnvForTest(const NasController::Env &env)
{
    m_env = env;
    syncEnvAndInstallUi();
}
// 仅供离线探针：见 naspage.h 上的说明。
void NasPage::setDisksForTest(const QVector<NasBoardWidget::Disk> &disks)
{
    m_disks = disks;
    m_sysMounts.clear();
    for (const NasBoardWidget::Disk &d : disks)
        if (!d.mountpoint.isEmpty()) m_sysMounts << d.mountpoint;
    m_board->setDisks(m_disks);
    m_mergerRestoredDone = false;
    m_mirrorRestoredDone = false;
    m_mergerTookView = false;
    m_board->setMembers({});
    refreshArrayMarks();
    updateSummary();
    syncExportMode(m_board->members().size());
    restoreMergerFromMeta();
    restoreMirrorFromMeta();
}
void NasPage::refresh()
{
    m_env = m_ctl.probe();
    syncEnvAndInstallUi();
    const QByteArray js = captureLsblk();
    const QVector<Nas::Block> tree = Nas::parseLsblk(js);
    const QVector<Nas::Block> all = Nas::flatten(tree);
    QFile mnt("/proc/mounts");
    QString mounts;
    if (mnt.open(QIODevice::ReadOnly | QIODevice::Text))
        mounts = QString::fromUtf8(mnt.readAll());
    const QVector<QString> sysDisks = Nas::systemDiskNames(mounts);
    m_disks.clear();
    QSet<QString> parentWithPart;
    for (const Nas::Block &b : all)
        if (b.type == "part") parentWithPart.insert(Nas::parentDiskOf(b.name));
    const QSet<QString> sysParts = systemPartitionDevices(Container::hostMountsText());
    for (const Nas::Block &b : all) {
        if (b.name.startsWith(QLatin1String("nbd"))) continue;
        if (sysParts.contains(b.path)) continue;
        const QString mp = Container::hostViewPath(b.mountpoint);
        if (mp == QLatin1String("/") || mp == QLatin1String("/boot")
            || mp.startsWith(QLatin1String("/boot/")))
            continue;
        const Nas::Engine eng = engineFromIndex(m_engine->currentIndex());
        const Nas::Verdict v = Nas::judge(b, sysDisks, eng);
        if (b.type != "part" && b.type != "disk") continue;
        if (b.type == "disk" && parentWithPart.contains(b.name)) continue;
        NasBoardWidget::Disk d;
        d.device = b.path;
        d.label = b.name;
        d.fstype = b.fstype;
        d.mountpoint = b.mountpoint;
        d.bytes = b.size;
        d.selectable = v.selectable;
        d.blockReason = v.reason;
        d.systemDisk = (v.risk == Nas::Risk::FileSystemRoot);
        d.faulty     = (v.risk == Nas::Risk::ExistingRaid
                        || v.risk == Nas::Risk::Crypto);
        if (!b.mountpoint.isEmpty()) {
            QStorageInfo si(b.mountpoint);
            if (si.isValid() && si.bytesAvailable() > 0)
                d.freeBytes = si.bytesAvailable();
        }
        m_disks.append(d);
    }
    m_sysMounts = Nas::systemMountPoints(all, mounts);
    m_board->setDisks(m_disks);
    // 盘位拿到之后才能把"已经存在的阵列"映射到盘位上（成员是设备名或挂载点）。
    refreshArrayMarks();
    updateSummary();
    syncExportMode(m_board->members().size());
    setStatus(QString("已枚举 %1 个设备，其中可选 %2 个")
                  .arg(m_disks.size())
                  .arg(std::count_if(m_disks.cbegin(), m_disks.cend(),
                                     [](const NasBoardWidget::Disk &x) { return x.selectable; })));
    // 元数据回填放在最后：它要的是已经建好的 m_disks（挂载点→盘位映射）与 刚摆好的盘位，早于 setDisks 就选不到成员。只在启动后第一次刷新生效。
    restoreMergerFromMeta();
    restoreMirrorFromMeta();
    // 共享根的下拉要在 m_disks 建好之后填：挂载点是它的唯一来源。
    fillDocsCombo();
}
// 盘位下面的彩线：哪些分区已经在某个阵列/合并卷里。
void NasPage::refreshArrayMarks()
{
    if (!m_board) return;
    QStringList mountPoints;
    for (const NasBoardWidget::Disk &d : m_disks)
        if (!d.mountpoint.isEmpty()) mountPoints << d.mountpoint;
    m_arrays = m_ctl.existingArrays(mountPoints);
    const QColor palette[] = { Theme::warn(), Theme::info(), Theme::ok(), Theme::accent2() };
    const int paletteN = int(sizeof(palette) / sizeof(palette[0]));
    QHash<QString, NasBoardWidget::SlotMark> marks;
    QStringList legend;
    int colorIdx = 0;
    for (const Nas::ExistingArray &a : m_arrays) {
        const QColor col = palette[colorIdx % paletteN];
        QStringList labels;
        for (const QString &m : a.members) {
            const NasBoardWidget::Disk *hit = nullptr;
            for (const NasBoardWidget::Disk &d : m_disks) {
                if (d.device == m || (!d.mountpoint.isEmpty() && d.mountpoint == m)) {
                    hit = &d;
                    break;
                }
            }
            if (!hit) continue;
            marks.insert(hit->device, { col, a.note });
            if (!labels.contains(hit->label)) labels << hit->label;
        }
        if (labels.isEmpty()) continue;
        legend << QStringLiteral("<span style=\"color:%1\">■</span> %2：%3")
                      .arg(col.name(), a.note.toHtmlEscaped(),
                           labels.join(QString::fromUtf8("、")));
        ++colorIdx;
    }
    m_board->setSlotMarks(marks);
    if (!m_arrayLegend) return;
    if (legend.isEmpty()) { m_arrayLegend->setVisible(false); return; }
    m_arrayLegend->setText(QString::fromUtf8("盘位下面的彩线 = 已经在阵列/合并卷里的分区：")
                           + legend.join(QString::fromUtf8("　")));
    m_arrayLegend->setVisible(true);
}
// 启动后第一次刷新，把 nasrs 元数据里的镜像组合回填进底部 RAID 页。
void NasPage::restoreMirrorFromMeta()
{
    if (m_mirrorRestoredDone) return;
    m_mirrorRestoredDone = true;
    if (m_mergerTookView) return;
    QStringList mountPoints;
    for (const NasBoardWidget::Disk &d : m_disks)
        if (!d.mountpoint.isEmpty()) mountPoints << d.mountpoint;
    const QVector<Nas::ExistingArray> arrays = m_ctl.existingArrays(mountPoints);
    for (const Nas::ExistingArray &a : arrays) {
        if (a.engine != Nas::Engine::MirrorRs) continue;
        if (a.primaryMount.isEmpty() || a.secondaryMount.isEmpty()) continue;
        QString pdev, sdev;
        QVector<QString> mergeDevs;
        for (const NasBoardWidget::Disk &d : m_disks) {
            if (d.mountpoint == a.primaryMount)   pdev = d.device;
            else if (d.mountpoint == a.secondaryMount) sdev = d.device;
        }
        if (pdev.isEmpty()) {
            for (const Nas::ExistingArray &mg : m_arrays) {
                if (mg.engine != Nas::Engine::MergerFs || mg.name != a.primaryMount) continue;
                for (const QString &mp : mg.members) {
                    const QString d = deviceForMountPoint(mp);
                    if (!d.isEmpty() && !mergeDevs.contains(d)) mergeDevs << d;
                }
            }
            if (!mergeDevs.isEmpty()) pdev = mergeDevs.first();
        }
        if (pdev.isEmpty() || sdev.isEmpty() || pdev == sdev) continue;
        m_engine->setCurrentIndex(2);
        m_volName->setText(a.name);
        m_mirrorDeleteExtras->setChecked(a.deleteExtras);
        QVector<QString> members = mergeDevs;
        if (members.isEmpty()) members << pdev;
        if (!members.contains(sdev)) members << sdev;
        m_board->setMembers(members);
        updateSummary();
        syncExportMode(members.size());
        setStatus(QString::fromUtf8("已自动载入镜像「%1」：主 %2 / 副 %3").arg(
            a.name,
            mergeDevs.isEmpty() ? pdev : QString::fromUtf8("%1（合并卷）").arg(a.primaryMount),
            sdev));
        return;
    }
}
// 启动后第一次刷新，把"已经建立过的 mergerfs 卷"回填进底部 RAID 页。这一条是未挂载的卷唯一的重启入口。
void NasPage::restoreMergerFromMeta()
{
    if (m_mergerRestoredDone) return;
    m_mergerRestoredDone = true;
    for (const Nas::ExistingArray &ref : m_arrays) {
        if (ref.engine != Nas::Engine::MergerFs) continue;
        const Nas::ExistingArray a = ref;
        if (a.members.size() < Nas::kMergerMinMembers) continue;
        QVector<QString> devs;
        for (const QString &mp : a.members) {
            const QString d = deviceForMountPoint(Container::hostViewPath(mp));
            if (d.isEmpty()) { devs.clear(); break; }
            devs << d;
        }
        if (devs.isEmpty()) continue;
        const bool usable = Nas::validateMountPoint(a.name).isEmpty();
        for (int i = 0; i < m_policy->count(); ++i) {
            if (Nas::mergerPolicyOption(policyFromIndex(i)) == a.policyOption) {
                m_policy->setCurrentIndex(i);
                break;
            }
        }
        m_mergerTookView = true;
        m_board->setMembers(devs);
        m_engine->setCurrentIndex(1);
        updateSummary();
        syncExportMode(devs.size());
        QString otherMirror;
        for (const Nas::ExistingArray &b : m_arrays)
            if (b.engine == Nas::Engine::MirrorRs) { otherMirror = b.note; break; }
        const QString leaf = a.name.section(QLatin1Char('/'), -1);
        setStatus(QString::fromUtf8(usable
            ? "已认出合并卷 %1（%2 个成员）：%3。已按记录选上这批分区，①「并成一个目录」"
              "已填成它（名称用它的目录名 %4）—— 点「重新挂载」按它记录的挂载点与策略挂回去，"
              "这一格已填成它，点「创建并挂载」也是同一个目录。"
              "这批分区别拿去建 mdadm，它会抹掉分区"
            : "已认出合并卷 %1（%2 个成员）：%3。它的挂载点不是 /mnt 的直接子目录，"
              "这一格挂不了它；已按记录选上，要挂回它自己那个目录点「重新挂载」（照记录，"
              "①那一格不参与）。「创建并挂载」会挂到你现在填的目录（新目录，不动数据）。"
              "这批分区别拿去建 mdadm，它会抹掉分区")
                              .arg(a.name).arg(a.members.size()).arg(a.note, leaf)
            + (otherMirror.isEmpty() ? QString()
               : QString::fromUtf8("。同一批盘位上还有%1（图例里的另一条色线），"
                                   "点它的盘位会整组选上").arg(otherMirror)));
        return;
    }
}
QString NasPage::deviceForMountPoint(const QString &mountPoint) const
{
    if (mountPoint.isEmpty()) return QString();
    for (const NasBoardWidget::Disk &d : m_disks)
        if (!d.mountpoint.isEmpty() && d.mountpoint == mountPoint) return d.device;
    return QString();
}
// 点到的分区属于某个现存的合并卷/镜像 → 把那一套整组选上，并把引擎切过去。
bool NasPage::selectExistingArrayFor(const QString &device)
{
    for (const Nas::ExistingArray &a : m_arrays) {
        if (a.engine == Nas::Engine::Mdadm) continue;
        bool hit = false;
        for (const QString &mp : a.members)
            if (deviceForMountPoint(mp) == device) { hit = true; break; }
        if (!hit) continue;
        const Nas::ExistingArray arr = a;
        QVector<QString> sel = m_board->members();
        QStringList added;
        for (const QString &mp : arr.members) {
            const QString dev = deviceForMountPoint(mp);
            if (dev.isEmpty() || sel.contains(dev)) continue;
            sel.append(dev);
            added << dev;
        }
        const int want = (arr.engine == Nas::Engine::MergerFs) ? 1 : 2;
        if (m_engine->currentIndex() != want) m_engine->setCurrentIndex(want);
        m_board->setMembers(sel);
        updateSummary();
        syncExportMode(sel.size());
        setStatus(added.isEmpty()
            ? QString::fromUtf8("%1 属于 %2，这一套已经全在选择里").arg(device, arr.note)
            : QString::fromUtf8("%1 属于 %2：已把 %3 一起选上").arg(
                  device, arr.note, added.join(QString::fromUtf8("、"))));
        return true;
    }
    return false;
}
// 选中的分区里只要有一个属于现存的 mergerfs 卷，mdadm 就不能选： mdadm --create 会写 superblock、抹掉这些分区上的文件系统 ——。
bool NasPage::mdadmAllowedForSelection() const
{
    const QVector<QString> sel = m_board->members();
    for (const Nas::ExistingArray &a : m_arrays) {
        if (a.engine != Nas::Engine::MergerFs) continue;
        for (const QString &mp : a.members) {
            const QString dev = deviceForMountPoint(mp);
            if (!dev.isEmpty() && sel.contains(dev)) return false;
        }
    }
    return true;
}
void NasPage::onSlotClicked(const QString &device, int slotIndex)
{
    Q_UNUSED(slotIndex)
    QVector<QString> m = m_board->members();
    const int i = m.indexOf(device);
    if (i >= 0) {
        m.removeAt(i);
        m_board->setMembers(m);
        updateSummary();
        syncExportMode(m.size());
        setStatus(QString("%1 已移出阵列（其余盘条带序号已前移）").arg(device));
        return;
    }
    if (m.size() >= 8) {
        setStatus("最多 8 个成员；盘再多也不建议继续加", true);
        return;
    }
    if (selectExistingArrayFor(device)) return;
    m.append(device);
    m_board->setMembers(m);
    updateSummary();
    syncExportMode(m.size());
    setStatus(QString("%1 已加入阵列，条带序号 %2").arg(device).arg(m.size() - 1));
}
void NasPage::setMemberDevicesForTest(const QVector<QString> &devices)
{
    m_board->setMembers(devices);
    updateSummary();
    syncExportMode(devices.size());
}
void NasPage::setVolumeNameForTest(const QString &name)
{
    m_volName->setText(name);
    updateSummary();
    syncExportMode(m_board->members().size());
}
void NasPage::onSlotRejected(const QString &device, int slotIndex, const QString &why)
{
    Q_UNUSED(slotIndex)
    if (selectExistingArrayFor(device)) return;
    setStatus(QString("%1 不可用：%2").arg(device, why), true);
}
Nas::Plan NasPage::currentPlan() const
{
    Nas::Plan plan;
    plan.engine = engineFromIndex(m_engine->currentIndex());
    plan.stripeChunkKiB = m_chunk->value();
    plan.mergerPolicy = policyFromIndex(m_policy->currentIndex());
    plan.volumeName = m_volName->text().trimmed();
    const QVector<QString> chosen = m_board->members();
    QString mergePrimary;
    QString mergeRep;
    QSet<QString> mergedDevs;
    if (plan.engine == Nas::Engine::MirrorRs) {
        for (const Nas::ExistingArray &a : m_arrays) {
            if (a.engine != Nas::Engine::MergerFs || a.members.size() < 2) continue;
            QVector<QString> devs;
            bool all = true;
            for (const QString &mp : a.members) {
                const QString d = deviceForMountPoint(mp);
                if (d.isEmpty()) { all = false; break; }
                devs << d;
            }
            if (!all) continue;
            for (const QString &d : devs)
                if (!chosen.contains(d)) { all = false; break; }
            if (!all) continue;
            bool extra = false;
            for (const QString &d : chosen)
                if (!devs.contains(d)) { extra = true; break; }
            if (!extra) continue;
            mergePrimary = a.name;
            mergeRep = devs.first();
            for (const QString &d : devs) mergedDevs.insert(d);
            break;
        }
    }
    for (const QString &dev : chosen) {
        if (dev.isEmpty()) continue;
        if (!mergedDevs.isEmpty() && mergedDevs.contains(dev) && dev != mergeRep)
            continue;
        Nas::Member m;
        m.device = dev;
        for (const NasBoardWidget::Disk &d : m_disks) {
            if (d.device != dev) continue;
            m.capacity = d.freeBytes > 0 ? d.freeBytes : d.bytes;
            break;
        }
        if (plan.engine == Nas::Engine::MergerFs) {
            m.kind = Nas::MemberKind::SourceDir;
            for (const NasBoardWidget::Disk &d : m_disks)
                if (d.device == dev) m.filePath = d.mountpoint;
        } else if (plan.engine == Nas::Engine::MirrorRs) {
            m.kind = Nas::MemberKind::MirrorDir;
            if (!mergePrimary.isEmpty() && dev == mergeRep)
                m.filePath = mergePrimary;
            else
                for (const NasBoardWidget::Disk &d : m_disks)
                    if (d.device == dev) m.filePath = Nas::mirrorDirPath(d.mountpoint, plan.volumeName);
        } else {
            m.kind = Nas::MemberKind::Partition;
        }
        plan.members.append(m);
    }
    return plan;
}
// 按成员数刷新导出区。核心是那条跳变判断： 只有「上一帧 >1 且这一帧 ==1」才自动切到 SMB。
void NasPage::syncExportMode(int memberCount)
{
    if (m_syncingExportMode) return;
    m_syncingExportMode = true;
    struct G { bool &f; ~G(){ f = false; } } guard{ m_syncingExportMode };
    const Nas::Engine eng = engineFromIndex(m_engine->currentIndex());
    const bool mirror = eng == Nas::Engine::MirrorRs;
    const bool merger = eng == Nas::Engine::MergerFs;
    const bool iscsiAllowed = !mirror && !merger;
    const bool smbAllowed   = mirror || merger || (memberCount == 1);
    m_modeIscsi->setEnabled(iscsiAllowed);
    m_modeSmb->setEnabled(smbAllowed);
    // 点不动的出口要说为什么（置灰只是文字淡一档，不够）。
    m_modeIscsi->setToolTip(iscsiAllowed
        ? QString::fromUtf8("导出为 iSCSI LUN，发起端拿到的是裸块设备，自己格式化。")
        : QString::fromUtf8(merger
            ? "点不动：mergerfs 交出来的是一个目录，没有块设备，没有 LUN 可导。"
            : "点不动：镜像给的是目录，不是块设备，没有 LUN 可导。"));
    m_modeSmb->setToolTip(smbAllowed
        ? QString::fromUtf8(merger
            ? "用 Samba 共享 mergerfs 合并出来的那个目录（/mnt 下，程序算好）。只读文件，不碰分区数据。"
            : "用 Samba 把该分区的挂载点作为共享目录导出。只读文件，不碰分区数据。")
        : QString::fromUtf8("点不动：Samba 不跨盘条带，SMB 只在正好 1 个分区时可用（现在 %1 个）。"
                            "多盘请走 iSCSI，或换 mergerfs 把分区并成一个目录再共享。")
                              .arg(memberCount));
    const auto fallback = [this, eng] {
        if (eng == Nas::Engine::Mdadm) m_modeIscsi->setChecked(true);
        else                           m_modeSmb->setChecked(true);
    };
    if (!iscsiAllowed && m_modeIscsi->isChecked())   fallback();
    if (!smbAllowed && m_modeSmb->isChecked())   fallback();
    const bool droppedToOne = (memberCount == 1 && m_lastMemberCount > 1);
    if (!mirror && smbAllowed && droppedToOne && !m_modeSmb->isChecked()) {
        m_modeSmb->setChecked(true);
        setStatus("只剩 1 个分区，已切到 SMB 文件共享（可手动切回别的出口）");
    }
    if (mirror)
        m_modeHint->setText(QString::fromUtf8(
            "镜像引擎：出口只有 SMB —— 它给的是目录，不是块设备。"
            "两份目录与「访问哪一份」在「RAID 带区卷」页"));
    else if (merger)
        m_modeHint->setText(QString());
    else if (memberCount == 0)
        m_modeHint->setText("先在上方点选分区：1 个可走 SMB，≥2 个可做 mdadm RAID（iSCSI）；"
                            "拼阵列与镜像的设置都在「RAID 带区卷」页");
    else if (memberCount == 1)
        m_modeHint->setText("单个分区：SMB（文件级，最常用）或 iSCSI（块级）；换 mergerfs 需要 ≥2 个分区");
    else
        m_modeHint->setText(QString("已选 %1 个分区：mdadm 走 iSCSI；要并成一个目录就换 mergerfs"
                                    "（设置都在「RAID 带区卷」页）")
                                .arg(memberCount));
    // 文本为空时整行收掉，别在页面上留一条空白（merger 分支就是空文本）。
    m_modeHint->setVisible(!m_modeHint->text().isEmpty());
    const bool smb = m_modeSmb->isChecked();
    m_mirrorBox->setVisible(mirror);
    m_mergerBox->setVisible(merger && memberCount >= 2);
    // 阵列区（名称 / 条带 / 写入策略 / 两份目录与同步）：真在拼阵列时才出现。
    m_arrayBox->setVisible(mirror || memberCount >= 2);
    if (m_raidHint) m_raidHint->setVisible(!m_arrayBox->isVisible());
    // 条带粒度只对 mdadm 有意义；mergerfs 不条带，它那行是写入策略。
    m_arrayForm->setRowVisible(1, eng == Nas::Engine::Mdadm && memberCount >= 2);
    m_arrayForm->setRowVisible(2, merger && memberCount >= 2);
    // iSCSI 框现在真的只有 iSCSI 的事了（IQN / 监听地址 / 匿名 ACL）。
    m_iscsiBox->setVisible(!smb && !mirror && !merger);
    m_smbBox->setVisible(smb);
    m_smbWarn->setVisible(smb);
    // 合并目录：mergerfs 且 ≥2 个成员时出现在「RAID 带区卷」页。
    m_fsBox->setVisible(merger && memberCount >= 2);
    // 那条"装包补不了的"说明按出口过滤（configfs / target 模块只有 iSCSI 用得着）， 所以换出口就要重算一次，不能等下一次整页刷新。
    refreshBlockNote();
    m_exportBtn->setText(smb ? "② 导出 SMB 共享" : "② 导出 iSCSI");
    // 「②」的可用条件：有成员就允许点。
    m_exportBtn->setEnabled(memberCount >= 1);
    if (m_smbPassBtn)
        m_smbPassBtn->setVisible(smb
            && Nas::SmbAuth(m_smbAuth->currentData().toInt()) == Nas::SmbAuth::Password);
    if (smb && !mirror && !(merger && memberCount >= 2)) {
        const QString dev = m_board->members().value(0);
        for (const NasBoardWidget::Disk &d : m_disks) {
            if (d.device != dev) continue;
            if (m_smbPath->text().isEmpty())
                m_smbPath->setText(d.mountpoint);
            if (m_smbName->text().isEmpty())
                m_smbName->setText(Nas::suggestShareName(d.mountpoint, dev));
            break;
        }
    }
    m_adoptedMount = (merger && memberCount >= 2) ? adoptedMergerMount() : QString();
    if (merger && memberCount >= 2) {
        const bool adoptUsable = adoptedMountUsable();
        if (m_volName->text().trimmed().isEmpty()) {
            const QString leaf = m_adoptedMount.section(QLatin1Char('/'), -1);
            if (adoptUsable && Nas::defaultMountPoint(leaf) == m_adoptedMount)
                m_volName->setText(leaf);
            else {
                const quint32 r = QRandomGenerator::global()->generate() & 0xFFFF;
                m_volName->setText(QStringLiteral("vault-%1").arg(r, 4, 16, QLatin1Char('0')));
            }
        }
        if (adoptUsable) {
            if (m_mountPoint->text() != m_adoptedMount) m_mountPoint->setText(m_adoptedMount);
        } else if (m_mountPoint->text().isEmpty()) {
            m_mountPoint->setText(QString::fromUtf8(Nas::kMergerDefaultMount));
        }
    }
    refreshSmbWarning();
    refreshRaidFsStatus();
    refreshMergerBox();
    refreshMirrorBox();
    m_lastMemberCount = memberCount;
    syncTabHeight();
}
// SMB 的红字警告。刻意「不过度报警」：正常配置只说清授予了什么权限， 不做每敲一个字都变红那种，否则用户会无视所有警告。
void NasPage::refreshSmbWarning()
{
    if (!m_smbBox || !m_smbBox->isVisible()) {
        m_smbWarn->clear();
        m_smbWarn->setVisible(false);
        syncTabHeight();
        return;
    }
    const int authIdx = m_smbAuth->currentData().toInt();
    const Nas::SmbAuth auth = Nas::SmbAuth(authIdx);
    const QString path = m_smbPath->text();
    const QStringList &sysMounts = m_sysMounts;
    QStringList msgs;
    if (auth == Nas::SmbAuth::GuestRW)
        msgs << "匿名可写：局域网内任何设备无需密码即可写入、删除这里的文件。";
    else if (auth == Nas::SmbAuth::GuestRO)
        msgs << "匿名只读：局域网内任何设备都能浏览并下载，无需密码。";
    if (Nas::isRiskySharePath(path, sysMounts))
        msgs << QString("路径 %1 命中系统或家目录挂载点，会暴露不该暴露的内容。")
                    .arg(path.isEmpty() ? "(空)" : path);
    const QString nameErr = Nas::validateShareName(m_smbName->text());
    if (!nameErr.isEmpty()) msgs << QString("共享名：%1").arg(nameErr);
    const QString pathErr = Nas::validateSharePath(path);
    if (!pathErr.isEmpty()) msgs << QString("路径：%1").arg(pathErr);
    if (!m_env.smbIncludeOk)
        msgs << "主 smb.conf 没有 include 本程序的片段索引 —— 点② 会多出两步：备份主配置、"
             "把 include = /etc/samba/server-toolbox.conf 加进 [global] 段（索引逐条列出片段，"
             "因为实测 Samba 的 include 不认通配符）。确认框里逐条摊开，那两步要手输共享名核对。";
    if (msgs.isEmpty()) {
        m_smbWarn->clear();
        m_smbWarn->setVisible(false);
        syncTabHeight();
        return;
    }
    // 多条合并成一行话、用「｜」分隔，不用 \n：纯文本里有 \n 时 minimumSizeHint 是整句话的宽度（本页 m_status 那段就是为这个写的）。
    m_smbWarn->setText(QString::fromUtf8("⚠ ") + msgs.join(QString::fromUtf8(" ｜ ")));
    setRole(m_smbWarn, "bad");
    m_smbWarn->setVisible(true);
    syncTabHeight();
}
void NasPage::updateSummary()
{
    const Nas::Plan plan = currentPlan();
    const Nas::ArrayInfo info = Nas::evaluateArray(plan);
    bool canCreate = info.members >= 1 && !plan.volumeName.isEmpty();
    if (plan.engine == Nas::Engine::MirrorRs)
        canCreate = info.members == Nas::kMirrorMembers && !plan.volumeName.isEmpty();
    if (plan.engine == Nas::Engine::MergerFs)
        canCreate = info.members >= Nas::kMergerMinMembers && !plan.volumeName.isEmpty();
    m_createBtn->setEnabled(canCreate);
    // mergerfs 下把「① 创建阵列」整条收起来：它这一条只建那个空目录，不挂任何东西， 而「创建并挂载」那一条把建目录与挂载合成一次授权、一次点完。
    m_createBtn->setVisible(plan.engine != Nas::Engine::MergerFs);
    const bool mdadmOk = mdadmAllowedForSelection();
    if (auto *model = qobject_cast<QStandardItemModel *>(m_engine->model())) {
        if (QStandardItem *it = model->item(0)) {
            it->setEnabled(mdadmOk);
            it->setToolTip(mdadmOk
                ? QStringLiteral("内核 mdadm 建阵列，稳，但要 root 与 mdadm 包。")
                : QString::fromUtf8("这些分区已经在合并卷里，mdadm 会抹掉它们。"
                                    "改用 mergerfs 扩容，或用 nasrs 镜像复制到别的盘。"));
        }
    }
    if (!mdadmOk && m_engine->currentIndex() == 0) {
        m_engine->setCurrentIndex(1);
        setStatus(QString::fromUtf8("这些分区已经在合并卷里：mdadm 会抹掉它们，"
                                    "已切到 mergerfs（扩容）—— 或改用 nasrs 镜像复制到别的盘。"),
                  true);
        return;
    }
    syncTabHeight();
}
// 标签页的高度按当前页算（PageSizedTabWidget）。高度是布局量出来的，页内显隐 一变 sizeHint 就变，布局不会自己重新量 —— 必须显式通知它。
void NasPage::syncTabHeight()
{
    if (!m_tabs) return;
    static_cast<PageSizedTabWidget *>(m_tabs)->syncToCurrentPage();
    m_tabs->updateGeometry();
}
QVector<NasController::Step>
NasPage::confirmSteps(const QVector<NasController::Step> &steps, const QString &title)
{
    if (steps.isEmpty()) return steps;
    int total = 0;
    for (const NasController::Step &s : steps)
        total += s.subs.isEmpty() ? 1 : s.subs.size();
    QString text = QString("%1\n\n将依次执行 %2 步：\n").arg(title).arg(total);
    int i = 1;
    for (const NasController::Step &s : steps) {
        if (!s.subs.isEmpty()) {
            for (const NasController::Step::Sub &sub : s.subs)
                text += QString("\n%1) %2").arg(i++).arg(sub.describe);
        } else {
            text += QString("\n%1) %2").arg(i++).arg(s.describe);
        }
    }
    text += "\n\n（一次授权，按序执行；任何一步失败就停。命令原文记在「日志」页。）";
    bool hasDestructive = false;
    for (const NasController::Step &s : steps)
        if (s.destructive) hasDestructive = true;
    if (hasDestructive) {
        text += "\n\n其中含「破坏性」操作，可能不可逆。";
        const auto ret = QMessageBox::warning(this, "确认执行", text,
                                              QMessageBox::Yes | QMessageBox::No,
                                              QMessageBox::No);
        if (ret != QMessageBox::Yes) return {};
        bool ok = false;
        const QString name = QInputDialog::getText(
            this, "再确认一次",
            QString("输入%1 %2 以确认：").arg(m_pendingConfirmLabel, m_pendingConfirmName),
            QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok || name != m_pendingConfirmName) {
            setStatus("已取消（名称未核对）", true);
            return {};
        }
    } else {
        const auto ret = QMessageBox::question(this, "确认执行", text,
                                               QMessageBox::Yes | QMessageBox::No,
                                               QMessageBox::No);
        if (ret != QMessageBox::Yes) return {};
    }
    return steps;
}
void NasPage::createArray()
{
    const Nas::Plan plan = currentPlan();
    if (plan.members.isEmpty()) { setStatus("先拖线加入至少一个成员", true); return; }
    if (plan.volumeName.isEmpty()) { setStatus("先填名称", true); return; }
    if (plan.engine == Nas::Engine::Mdadm && !m_env.mdadm) {
        setStatus("缺 mdadm，建不了内核阵列（用页顶的一键安装）", true);
        return;
    }
    m_pendingConfirmName  = plan.volumeName;
    m_pendingConfirmLabel = QString::fromUtf8("卷名");
    QVector<NasController::Step> steps;
    if (plan.engine == Nas::Engine::MirrorRs) {
        QString p, s, why;
        if (!mirrorDirs(&p, &s, &why)) { setStatus(why, true); return; }
        steps = m_ctl.planMirrorCreate(plan, true);
        if (steps.isEmpty()) {
            setStatus("生成建目录命令失败（卷名或路径不合法）", true);
            return;
        }
        const QVector<NasController::Step> go =
            confirmSteps(steps, QString::fromUtf8("创建镜像阵列（建两个副本目录）"));
        if (go.isEmpty()) return;
        m_pendingRun = RunKind::MirrorCreate;
        runPrivPlan(go, privLabel(go));
        return;
    }
    if (plan.engine == Nas::Engine::Mdadm)
        steps = m_ctl.planMdadmCreate(plan, plan.volumeName);
    const QVector<NasController::Step> go = confirmSteps(steps, "创建阵列");
    if (go.isEmpty()) return;
    runPrivPlan(go, privLabel(go));
}
// 导出按钮一个就够：按当前模式分派，避免并排两个按钮让用户猜哪个有效。
void NasPage::onExportClicked()
{
    if (m_modeSmb->isChecked()) exportSmb();
    else                        exportIscsi();
}
// 导出 SMB 共享。这条路径**不会**碰分区上的数据，风险全在"暴露范围"， 所以护栏集中在：环境是否齐备、共享名/路径是否合法、是否命中敏感路径、 是否匿名可写。
void NasPage::exportSmb()
{
    if (!m_env.readyForSmb()) {
        QStringList need;
        if (!m_env.smbd) {
            const QString mgr = Nas::pkgManagerName(m_env.pkg);
            need << (mgr.isEmpty()
                ? QString::fromUtf8("smbd（Samba 没装，用系统的包管理器装 samba 包）")
                : QString::fromUtf8("smbd（先装 Samba：%1 install samba）").arg(mgr));
        }
        if (!m_env.testparm)   need << "testparm（smbclient 包里，用来校验配置）";
        if (!m_env.smbService) need << QString::fromUtf8(
            "Samba 的 systemd 单元（smbd.service 与 smb.service 都没找到）");
        if (!m_env.smbConfPresent) need << QString::fromUtf8(
            "/etc/samba/smb.conf（读不到。程序不猜主配置内容，也不往不存在的文件上加行）");
        setStatus("SMB 环境未就绪，缺少：" + need.join("；"), true);
        return;
    }
    const QString name = m_smbName->text().trimmed();
    const QString path = m_smbPath->text().trimmed();
    const QString nameErr = Nas::validateShareName(name);
    if (!nameErr.isEmpty()) { setStatus("共享名：" + nameErr, true); return; }
    const QString pathErr = Nas::validateSharePath(path);
    if (!pathErr.isEmpty()) { setStatus("路径：" + pathErr, true); return; }
    // 路径必须真的存在且是目录，否则共享出去是个死链接。
    QFileInfo fi(path);
    if (!fi.exists())          { setStatus(QString("%1 不存在").arg(path), true); return; }
    if (!fi.isDir())           { setStatus(QString("%1 不是目录").arg(path), true); return; }
    const Nas::SmbAuth auth = Nas::SmbAuth(m_smbAuth->currentData().toInt());
    const QString user = m_smbUser->text().trimmed();
    if (auth == Nas::SmbAuth::Password && user.isEmpty()) {
        setStatus("需密码模式必须指定映射用户", true);
        return;
    }
    if (user.isEmpty() || user == "root") {
        setStatus("映射用户不能为空或 root：那会让访客以 root 权限读写文件", true);
        return;
    }
    const bool risky = Nas::isRiskySharePath(path, m_sysMounts);
    const bool guestRW = (auth == Nas::SmbAuth::GuestRW);
    if (risky || guestRW) {
        QString why;
        if (risky)  why += QString("路径 %1 命中系统或家目录挂载点。\n").arg(path);
        if (guestRW) why += "共享为匿名可写：局域网内任何设备无需密码即可写入和删除。\n";
        const auto r = QMessageBox::warning(this, "高风险共享",
            why + "\n\n确认要把这个目录以这种方式开放到局域网吗？",
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (r != QMessageBox::Yes) { setStatus("已取消导出", true); return; }
    }
    Nas::SmbShare sh;
    sh.shareName = name;
    sh.path      = path;
    sh.user      = user.isEmpty() ? QStringLiteral("nobody") : user;
    sh.auth      = auth;
    sh.browseable = true;
    sh.writable  = (auth != Nas::SmbAuth::GuestRO) && m_smbWrite->isChecked();
    const QVector<NasController::Step> steps =
        m_ctl.planSmbExport(name, Nas::makeShareSection(sh));
    if (steps.isEmpty()) {
        setStatus("生成导出步骤失败：共享名或路径未通过校验，"
                  "或主 smb.conf 读不到（程序不猜主配置内容）", true);
        return;
    }
    m_pendingConfirmName  = name;
    m_pendingConfirmLabel = QString::fromUtf8("共享名");
    const QVector<NasController::Step> go =
        confirmSteps(steps, QString("导出 SMB 共享 \\\\主机\\%1  →  %2").arg(name, path));
    if (go.isEmpty()) return;
    m_currentSmbShare = name;
    m_pendingSmbShare = name;
    m_pendingSmbPath  = path;
    m_pendingSmbUser  = user;
    m_pendingRun = RunKind::SmbExport;
    runPrivPlan(go, privLabel(go));
}
void NasPage::removeSmb()
{
    if (m_currentSmbShare.isEmpty()) { setStatus("没有记录本次导出的共享名", true); return; }
    const auto r = QMessageBox::question(this, "撤销 SMB 共享",
        QString("将删除共享 %1 的配置片段并重载 Samba 服务。\n\n"
                "只删配置片段，不碰分区上的文件。"
                "下面那条 systemctl 用的是本机实测定出来的单元名（smbd 或 smb）。")
            .arg(m_currentSmbShare),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (r != QMessageBox::Yes) return;
    m_pendingConfirmName  = m_currentSmbShare;
    m_pendingConfirmLabel = QString::fromUtf8("共享名");
    const QVector<NasController::Step> go =
        confirmSteps(m_ctl.planSmbRemove(m_currentSmbShare),
                     QString("撤销 SMB 共享 %1").arg(m_currentSmbShare));
    if (go.isEmpty()) return;
    m_pendingRun = RunKind::SmbRemove;
    runPrivPlan(go, privLabel(go));
}
// 缺 Samba 密码时就地问、当场设。密码进子进程 stdin，不进 argv / 日志。两次输入必须一致：打错的密码比没有密码更难查（用户会以为客户端有问题）。
void NasPage::askSambaPassword(const QString &user)
{
    bool ok1 = false;
    const QString pw1 = QInputDialog::getText(
        this, QString::fromUtf8("设 Samba 密码"),
        QString::fromUtf8("给 %1 设一个 Samba 密码。\n\n"
                          "别的电脑打开共享时，用户名填 %1、密码填这个。\n"
                          "（这是 Samba 的密码，可以和开机密码不一样。）").arg(user),
        QLineEdit::Password, QString(), &ok1);
    if (!ok1) return;
    if (pw1.isEmpty()) { setStatus("密码不能为空，没有设", true); return; }
    bool ok2 = false;
    const QString pw2 = QInputDialog::getText(
        this, QString::fromUtf8("再输一遍"),
        QString::fromUtf8("再输一遍同一个密码（防止打错）："),
        QLineEdit::Password, QString(), &ok2);
    if (!ok2) return;
    if (pw1 != pw2) { setStatus("两次输入不一样，密码没有改", true); return; }
    const QVector<NasController::Step> steps = m_ctl.planSambaPassword(user, pw1);
    if (steps.isEmpty()) { setStatus("用户名校验不过，没有设", true); return; }
    m_pendingSmbUser = user;
    m_pendingRun = RunKind::SmbPasswd;
    runPrivPlan(steps, privLabel(steps));
}
void NasPage::exportIscsi()
{
    const Nas::Plan plan = currentPlan();
    if (plan.volumeName.isEmpty()) { setStatus("先填名称", true); return; }
    if (!m_env.targetCli) {
        setStatus("缺 targetcli，导不了 iSCSI（用页顶的一键安装）", true);
        return;
    }
    const QString iqn = m_iqn->text().trimmed();
    if (iqn.isEmpty()) { setStatus("IQN 不能为空", true); return; }
    const QString listen = m_portal->text().trimmed();
    QHostAddress addr;
    if (listen.isEmpty()) {
        const auto r = QMessageBox::warning(this, "监听地址为空",
            "未填监听地址时 target 会监听 0.0.0.0:3260，"
            "局域网内（乃至公网，若端口被转发）任何主机都能尝试连接。\n\n"
            "确定要这样吗？",
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (r != QMessageBox::Yes) { setStatus("已取消：请填写监听地址", true); return; }
    } else if (!addr.setAddress(listen)) {
        setStatus(QString("%1 不是合法 IP 地址").arg(listen), true);
        return;
    } else if (addr.isLoopback()) {
        setStatus("监听地址不能是回环地址，那样只有本机能连", true);
        return;
    }
    QString blockDev;
    if (plan.engine == Nas::Engine::Mdadm) {
        blockDev = "/dev/md-" + plan.volumeName;
        if (!QFileInfo::exists(blockDev)) {
            setStatus(QString("%1 不存在，先创建阵列").arg(blockDev), true);
            return;
        }
    } else {
        setStatus(plan.engine == Nas::Engine::MergerFs
            ? "mergerfs 交出来的是一个目录，没有块设备可导 iSCSI —— 这一格请走 SMB 或挂载目录"
            : "镜像交出来的是目录，没有块设备可导 iSCSI —— 这一格请走 SMB", true);
        return;
    }
    const auto steps = m_ctl.planIscsiExport(blockDev, iqn, listen, m_anonAcl->isChecked());
    if (steps.isEmpty()) { setStatus("IQN 不合法或设备路径异常，未生成命令", true); return; }
    const auto go = confirmSteps(steps, "导出 iSCSI");
    if (go.isEmpty()) return;
    m_currentIqn = iqn;
    m_currentBlockDev = blockDev;
    runPrivPlan(go, privLabel(go));
}
// 撤销按钮的入口：按最近导出的类型分派到 SMB 或 iSCSI。
void NasPage::teardownIscsi()
{
    if (!m_currentSmbShare.isEmpty()) { removeSmb(); return; }
    if (!m_currentIqn.isEmpty())      { teardownIscsiInternal(); return; }
    setStatus("本页没有记录已导出的对象（先导出一次）", true);
}
void NasPage::teardownIscsiInternal()
{
    if (!m_currentSmbShare.isEmpty()) { removeSmb(); return; }
    if (!m_currentIqn.isEmpty())      { teardownIscsiInternal(); return; }
    setStatus("本页没有记录已导出的对象（先导出一次）", true);
    const auto steps = m_ctl.planIscsiTeardown(m_currentIqn, m_currentBlockDev);
    if (steps.isEmpty()) { setStatus("IQN 或设备路径异常", true); return; }
    const auto go = confirmSteps(steps, "撤销 iSCSI 导出");
    if (go.isEmpty()) return;
    runPrivPlan(go, privLabel(go));
}
void NasPage::showStepLog(int index, bool ok, const QString &output)
{
    if (index == 0) m_lastStepOut.clear();
    if (!ok) m_lastStepFail = output.trimmed();
    else m_lastStepOut = output;
    setStatus(QString("步骤 %1：%2").arg(index + 1).arg(ok ? "完成" : "失败"), !ok);
}
// 把失败输出翻成一句"疑似原因"。创建镜像与挂载 mergerfs 共用这一份判据 —— 分开写必漂（本文件已因"两处各说各话"吃过几次亏）。
QString NasPage::failureDiagnosis(const QString &out) const
{
    if (out.contains(QString::fromUtf8("未提供密码"))
        || out.contains(QString::fromUtf8("错误密码尝试"))
        || out.contains("no password was provided") || out.contains("incorrect password"))
        return QString::fromUtf8("sudo 说密码没被接受 —— 界面那一格问的密码就是 sudo 用的"
                                 "那一个。程序只喂一次（不循环问），所以这句基本等于"
                                 "密码打错了。以 root 起程序（部署的 start.sh 那套）就没有"
                                 "这一层授权，那条路是现成的。");
    if (out.contains("sudoers") || out.contains("not authorized")
        || out.contains("not permitted"))
        return QString::fromUtf8("sudo 说这个账号没有提权权限（不在 sudoers）。"
                                 "这一条提权要求账号在 sudoers 里，密码是它自己的密码。");
    if (out.contains("NT_STATUS_LOGON_FAILURE") || out.contains("session setup failed"))
        return QString::fromUtf8("Samba 拒绝了这次登录：密码对不上（或者这个账号在密码库里"
                                 "是禁用状态）。set -e 之外的检查都过了 —— 问题在凭据本身。");
    if (out.contains("not authorized") || out.contains("not permitted"))
        return QString::fromUtf8("怀疑是当前用户没有提权授权（不在 sudoers / 被 polkit 拒绝）。");
    if (out.contains("Failed to start") || out.contains("No such file")
        || out.contains("not found"))
        return QString::fromUtf8("怀疑是命令找不到（sudo 或 mergerfs / nasrs 引擎不在程序旁边）。");
    if (out.contains("EACCES") || out.contains("Permission denied"))
        return QString::fromUtf8("怀疑是目录属主/权限：挂载点不可写，建不了目录。");
    if (out.contains("fuse") || out.contains("FUSE"))
        return QString::fromUtf8("怀疑是 FUSE 问题（/dev/fuse 不在，或 mergerfs 挂不上）。");
    return QString::fromUtf8("命令执行失败，具体看下面输出（也记在 LogPage）。");
}
void NasPage::onAllFinished(bool success)
{
    const RunKind kind = m_pendingRun;
    m_pendingRun = RunKind::None;
    if (success && !m_currentIqn.isEmpty())
        m_teardownBtn->setEnabled(true);
    if (m_createBtn && !m_currentIqn.isEmpty())
        m_exportBtn->setEnabled(true);
    if (kind == RunKind::MirrorSync) {
        if (success) {
            setMirrorPill(QString::fromUtf8("核对中…"), "pill-warn");
            m_mirrorState->setText(QString::fromUtf8("同步进程已结束，正在回查两份是否一致…"));
            QString p, s, why;
            if (mirrorDirs(&p, &s, &why))
                QTimer::singleShot(0, this, [this, p, s]() {
                    applyMirrorStatus(m_ctl.queryMirrorStatus(p, s));
                });
        } else {
            setMirrorPill(QString::fromUtf8("同步失败"), "pill-warn");
            m_mirrorState->setText(QString::fromUtf8("同步没有跑完，副本还是旧的"));
        }
    }
    if (kind == RunKind::MirrorCreate) {
        const QString vol = m_volName->text().trimmed();
        if (success)
            setStatus(QString::fromUtf8("✅ 已创建镜像「%1」：建好两个目录并登记了元数据，"
                                        "重开本页会自动选中主/副盘位。要拷数据请点「同步到副本」。")
                      .arg(vol));
        else {
            setStatus(QString::fromUtf8("❌ 创建镜像「%1」没完成").arg(vol), true);
            const QString out = m_lastStepFail;
            const QString box = QString::fromUtf8(
                "创建镜像「%1」没有成功。\n\n%2\n\n失败命令输出：\n%3")
                .arg(vol, failureDiagnosis(out), out.isEmpty() ? "（无输出）" : out);
            QMessageBox::warning(this, QString::fromUtf8("创建镜像失败"), box);
        }
    }
    if (kind == RunKind::MergerMount) {
        const QString mp = m_pendingMergerMount;
        if (success) {
            setStatus(QString::fromUtf8("✅ 已把合并目录挂成 %1。可用 = 各分区空闲之和；"
                                        "一个文件整个落在一个分区上，没有条带、没有冗余。").arg(mp));
        } else {
            setStatus(QString::fromUtf8("❌ 挂载 mergerfs 到 %1 没成功").arg(mp), true);
            const QString out = m_lastStepFail;
            const QString box = QString::fromUtf8(
                "mergerfs 挂载到 %1 没有成功。\n\n%2\n\n失败命令输出：\n%3")
                .arg(mp, failureDiagnosis(out), out.isEmpty() ? "（无输出）" : out);
            QMessageBox::warning(this, QString::fromUtf8("mergerfs 挂载失败"), box);
        }
    }
    if (kind == RunKind::SmbExport) {
        const QString share = m_pendingSmbShare;
        if (success) {
            setStatus(QString::fromUtf8("✅ 已导出共享 %1 → %2。从局域网用 \\\\本机\\%1 打开。")
                          .arg(share, m_pendingSmbPath), false);
            const QString user = m_pendingSmbUser;
            const Nas::SmbPassdbProbe probe = Nas::parsePdbeditList(m_lastStepOut, user);
            if (!user.isEmpty() && probe.known && !probe.hasUser) {
                QMessageBox ask(QMessageBox::Question, QString::fromUtf8("给共享设个密码"),
                                QString::fromUtf8("共享「%1」已经导出。\n\n"
                                                  "用别的电脑打开它，要输 %2 的 Samba 密码 —— "
                                                  "这个账号现在还没有密码。\n\n现在设一个吗？")
                                    .arg(share, user),
                                QMessageBox::NoButton, this);
                QPushButton *now = ask.addButton(QString::fromUtf8("现在设"), QMessageBox::AcceptRole);
                ask.addButton(QString::fromUtf8("稍后"), QMessageBox::RejectRole);
                ask.exec();
                if (ask.clickedButton() == now) askSambaPassword(user);
            }
        } else {
            setStatus(QString::fromUtf8("❌ 导出共享 %1 没有成功").arg(share), true);
            const QString out = m_lastStepFail;
            const QString box = QString::fromUtf8(
                "导出共享「%1」没有成功。\n\n%2\n\n这批命令是「一次提权、按序执行」的，"
                "任何一条失败后面的就不跑：主配置与片段可能只改到一半。主配置的备份在 "
                "/etc/samba/smb.conf.server-toolbox.bak（如果这次动过它）。\n\n"
                "失败输出：\n%3").arg(share, failureDiagnosis(out),
                                      out.isEmpty() ? "（无输出）" : out);
            QMessageBox::warning(this, QString::fromUtf8("导出 SMB 共享失败"), box);
        }
    }
    if (kind == RunKind::SmbPasswd) {
        const QString user = m_pendingSmbUser;
        if (success)
            setStatus(QString::fromUtf8("✅ 已给 %1 设好 Samba 密码，本机登录验证通过。"
                                        "从别的电脑打开共享时，用户名填 %1、密码填刚设的这个。")
                          .arg(user), false);
        else {
            const bool verifyFailed = m_runStepDescribe.contains(QString::fromUtf8("本机登录"));
            const QString out = m_lastStepFail;
            if (verifyFailed) {
                setStatus(QString::fromUtf8("❌ 密码写进去了，但 Samba 不接受它登录"), true);
                QMessageBox::warning(this, QString::fromUtf8("密码验证没通过"),
                    QString::fromUtf8("密码已经写进 Samba 的密码库，但用它在本机登录共享时被拒了。\n\n%1\n\n"
                                      "本机 smbclient 的原话：\n%2")
                        .arg(failureDiagnosis(out),
                             out.isEmpty() ? QString::fromUtf8("（无输出）") : out));
            } else {
                setStatus(QString::fromUtf8("❌ 没给 %1 设成 Samba 密码").arg(user), true);
                QMessageBox::warning(this, QString::fromUtf8("设 Samba 密码失败"),
                    QString::fromUtf8("%1\n\n失败输出：\n%2")
                        .arg(failureDiagnosis(out),
                             out.isEmpty() ? QString::fromUtf8("（无输出）") : out));
            }
        }
    }
    if (kind == RunKind::SmbRemove) {
        const QString share = m_pendingSmbShare;
        if (success) {
            m_currentSmbShare.clear();
            setStatus(QString::fromUtf8("✅ 已撤销共享 %1（片段删除、索引重写、服务重载）。"
                                        "分区上的文件没动。").arg(share), false);
        } else {
            setStatus(QString::fromUtf8("❌ 撤销共享 %1 没有成功").arg(share), true);
            const QString out = m_lastStepFail;
            const QString box = QString::fromUtf8(
                "撤销共享「%1」没有成功。\n\n%2\n\n共享的配置片段可能还在，"
                "局域网里它照样能被连上。失败输出：\n%3")
                .arg(share, failureDiagnosis(out), out.isEmpty() ? "（无输出）" : out);
            QMessageBox::warning(this, QString::fromUtf8("撤销 SMB 共享失败"), box);
        }
    }
    if (kind == RunKind::JellyfinStart || kind == RunKind::JellyfinStop) {
        const bool start = (kind == RunKind::JellyfinStart);
        const QString verb = start ? QString::fromUtf8("启动") : QString::fromUtf8("停止");
        if (success) {
            setStatus(start ? QString::fromUtf8("✅ Jellyfin 已启动。局域网里 http://本机:8096；"
                                                 "第一次用要在浏览器里跑它自己的初始化向导（建管理员、建库）。")
                            : QString::fromUtf8("✅ Jellyfin 已停止。开机自启仍然开着，重启会自己起来；"
                                                 "要连自启一起关掉就手动 systemctl disable jellyfin。"),
                      false);
        } else {
            const QString out = m_lastStepFail;
            setStatus(QString::fromUtf8("❌ %1 Jellyfin 没有成功").arg(verb), true);
            QMessageBox::warning(this, QString::fromUtf8("Jellyfin 起停失败"),
                QString::fromUtf8("%1 Jellyfin 没有成功。\n\n%2\n\n失败输出：\n%3\n\n"
                                  "服务起不来先看 journalctl -u jellyfin。SELinux Enforcing 的机器上，"
                                  "根因多半是 /etc/jellyfin 与 /var/cache/jellyfin 的标签 —— 本工具"
                                  "「安装 Jellyfin」那一步会给它们打 init_var_lib_t。")
                    .arg(verb, failureDiagnosis(out),
                         out.isEmpty() ? QString::fromUtf8("（无输出）") : out));
        }
    }
    if (kind == RunKind::FirewallOpen) {
        const int port = m_pendingFwPort;
        if (success) {
            const QString persist = (m_fwEnv.kind == Nas::FirewallKind::Iptables)
                ? (m_fwEnv.persistPath.isEmpty()
                    ? "这一台没有 iptables 认的持久位置，重启后这条规则会丢（上面那行是实话）。"
                    : QString::fromUtf8("已保存到 %1，重启后保持。").arg(m_fwEnv.persistPath))
                : "重启后保持。";
            setStatus(QString::fromUtf8("✅ 已放开 %1/tcp。%2").arg(port).arg(persist), false);
        } else {
            setStatus(QString::fromUtf8("❌ 放开 %1/tcp 没有成功").arg(port), true);
            QMessageBox::warning(this, QString::fromUtf8("放开端口失败"),
                QString::fromUtf8("放开 %1/tcp 没有成功。\n\n%2\n\n失败输出：\n%3\n\n"
                                  "防火墙工具的写法由它自己的版本决定，这一步的输出就是它"
                                  "说的话，不要按\u201c一般防火墙\u201d去猜。")
                    .arg(port)
                    .arg(failureDiagnosis(m_lastStepFail))
                    .arg(m_lastStepFail.isEmpty() ? QString::fromUtf8("（无输出）") : m_lastStepFail));
        }
        return;
    }
    if (kind == RunKind::JellyfinCheck) {
        const QString path = m_pendingJellyfinPath;
        const QString out = success ? m_lastStepOut : m_lastStepFail;
        const bool canRead = out.contains("CANREAD") && !out.contains("CANNOTREAD");
        QString modeLine;
        const QStringList outs = out.split(QChar('\n'), Qt::SkipEmptyParts);
        for (const QString &l : outs)
            if (l.contains(path)) { modeLine = l; break; }
        if (!success) {
            setStatus(QString::fromUtf8("❌ 检查 %1 没跑完（授权被拒？jellyfin 用户不存在？）")
                      .arg(path), true);
        } else if (out.contains("MISSING")) {
            setStatus(QString::fromUtf8("%1 还不存在。装 Jellyfin 那一步会把它建出来"
                                        "（属组 jellyfin，750）；建完再检查一次。").arg(path), false);
        } else if (canRead) {
            setStatus(QString::fromUtf8("✅ jellyfin 能读 %1。在 Jellyfin 里建库就填这个路径。")
                      .arg(path), false);
        } else {
            setStatus(QString::fromUtf8("❌ jellyfin 读不到 %1（下面那行是它的属主与权限）")
                      .arg(path), true);
            QMessageBox::warning(this, QString::fromUtf8("jellyfin 读不到这个目录"),
                QString::fromUtf8("Jellyfin 以系统用户 **jellyfin** 的身份跑，它读不到 %1。\n\n"
                                  "这个目录的属主与权限：\n%2\n\n"
                                  "两条路：把目录的所属组改成 jellyfin 所在的组，或把 jellyfin 加进"
                                  "目录所属组（`usermod -aG <组名> jellyfin`，改完要重启 jellyfin 才生效）。\n\n"
                                  "**本工具不会自动改媒体目录的权限** —— 那是你的文件，改属主影响的不"
                                  "止 Jellyfin 一家（SMB 映射用户、其他服务都跟着变）。")
                    .arg(path, modeLine.isEmpty() ? QString::fromUtf8("（没读到 ls -ld 的输出）") : modeLine));
        }
    }
    if (kind == RunKind::DocsInstall || kind == RunKind::DocsStop
        || kind == RunKind::DocsRemove) {
        refreshDocsStatus();
        const QString verb = (kind == RunKind::DocsInstall) ? QString::fromUtf8("安装并启动")
                         : (kind == RunKind::DocsStop)      ? QString::fromUtf8("停止")
                                                            : QString::fromUtf8("拆除");
        if (success) {
            QString note;
            if (kind == RunKind::DocsInstall)
                note = QString("共享根 %1，端口 %2。本机地址 http://127.0.0.1:%2，"
                               "局域网里换成 本机IP:%2。\n自研账密已启用（auth = local，账号 %3）：不"
                               "登录只能看到登录页。上传落盘的文件属主是 root。")
                       .arg(m_pendingDocsRoot).arg(m_pendingDocsPort).arg(m_docsUser->text().trimmed());
            else if (kind == RunKind::DocsStop)
                note = "服务已停。单元与配置留着，重开不用重装；开机自启仍然开着，重启会"
                       "自己起来。要连自启一起关掉，点「拆除」。";
            else
                note = "单元与配置已删（daemon-reload 已跑）。共享目录里的文件一个都没动。";
            setStatus(QString::fromUtf8("✅ %1网页文档服务：\n%2").arg(verb, note), false);
        } else {
            setStatus(QString::fromUtf8("❌ %1网页文档服务没有成功").arg(verb), true);
            const QString out = m_lastStepFail;
            QMessageBox::warning(this, QString::fromUtf8("网页文档服务操作失败"),
                QString::fromUtf8("%1 网页文档服务没有成功。\n\n%2\n\n失败输出：\n%3\n\n"
                                  "服务起不来先看 journalctl -u %4。单元文件在 %5，配置在 %6 —— "
                                  "这两条是本程序写下去的，可以直接看。")
                    .arg(verb, failureDiagnosis(out),
                         out.isEmpty() ? QString::fromUtf8("（无输出）") : out,
                         QString::fromUtf8(Nas::kDocsUnitName),
                         QString::fromUtf8(Nas::kDocsUnitPath),
                         QString::fromUtf8(Nas::kDocsConfigPath)));
        }
    }
    if (kind == RunKind::None)
        setStatus(success ? "完成" : "中途失败，后面的步骤已跳过", !success);
    refresh();
}
void NasPage::setStatus(const QString &text, bool bad)
{
    m_statusText = text;
    // 原文进 tooltip：省略掉的尾巴必须有个地方能看全，否则"确认了什么"就丢了。
    m_status->setToolTip(text);
    m_status->setStyleSheet(bad ? ("color:" + Theme::bad().name()) : QString());
    refitStatus();
}
// 状态栏按当前可用宽度做省略。
void NasPage::refitStatus()
{
    if (!m_status || m_statusFitting) return;
    m_statusFitting = true;
    struct G { bool &f; ~G(){ f = false; } } guard{ m_statusFitting };
    const int avail = m_status->width() - 2;
    if (avail <= 0) { m_status->setText(m_statusText); return; }
    const QString one = QFontMetrics(m_status->font())
                            .elidedText(m_statusText, Qt::ElideRight, avail);
    if (one != m_status->text()) m_status->setText(one);
}
bool NasPage::eventFilter(QObject *watched, QEvent *e)
{
    if (watched == m_status && e->type() == QEvent::Resize) {
        refitStatus();
        return false;
    }
    return QWidget::eventFilter(watched, e);
}
// 说明标签的宽度上限。
static void capNoteLabel(QLabel *l)
{
    l->setWordWrap(true);
    l->setMaximumWidth(940);
}
// 用户要的出口：把几个分区并成一个 /mnt 下的目录，让影视服务直接扫。iSCSI 那条走到块设备就结束了，Jellyfin 这类服务拿不到文件，所以需要这一格。
QWidget *NasPage::buildRaidFsBox()
{
    auto *box = new QWidget();
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 8, 0, 0);
    auto *step3 = new QLabel(QString::fromUtf8("③ 创建并挂载：把①里填的那个目录建出来，再把选中的分区并成它（建目录+挂载合成一条命令、只弹一次授权）"));
    capNoteLabel(step3);
    step3->setStyleSheet("font-weight:bold;");
    v->addWidget(step3);
    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    m_fsPill = new QLabel("检查中…");
    m_fsPill->setProperty("role", "pill-warn");
    m_fsDeps = new QLabel();
    capNoteLabel(m_fsDeps);
    m_fsDeps->setTextFormat(Qt::RichText);
    m_fsDeps->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *pillRow = new QHBoxLayout();
    pillRow->setContentsMargins(0, 0, 0, 0);
    pillRow->addWidget(m_fsPill);
    pillRow->addWidget(m_fsDeps, 1);
    m_installFuseBtn = new QPushButton("一键安装 fuse");
    m_installFuseBtn->setToolTip("用系统包管理器安装 fuse3（提供 fusermount3）。需要管理员授权。");
    m_installFuseBtn->setVisible(false);
    connect(m_installFuseBtn, &QPushButton::clicked, this, &NasPage::onInstallFuseClicked);
    pillRow->addWidget(m_installFuseBtn);
    form->addRow("依赖", pillRow);
    v->addLayout(form);
    m_fsNote = new QLabel();
    // 这一格是整页最宽的那一条：说明随机器变（缺件那一段是整段话），文字越写越长， 整句宽度就顶过视口 —— 上限见 capNoteLabel。
    capNoteLabel(m_fsNote);
    m_fsNote->setProperty("role", "note");
    v->addWidget(m_fsNote);
    auto *row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->addStretch(1);
    m_mountBtn = new QPushButton("创建并挂载");
    m_mountBtn->setObjectName("mountBtn");
    m_mountBtn->setToolTip("建挂载目录 + mergerfs 挂载合成一条命令（只弹一次授权）。把选中的几个分区并成①「并成一个目录」里填的那个。不碰分区数据。");
    // 禁用的原因有好几种（缺依赖 / 已挂载），tooltip 要跟着换。
    m_mountBtn->setProperty("baseTip", m_mountBtn->toolTip());
    m_mountBtn->setEnabled(false);
    connect(m_mountBtn, &QPushButton::clicked, this, &NasPage::onMountFsClicked);
    row->addWidget(m_mountBtn);
    m_remountBtn = new QPushButton("重新挂载");
    m_remountBtn->setObjectName("remountBtn");
    m_remountBtn->setToolTip("按元数据里记着的那套挂回去：挂载点、成员、策略三样照记录，"
                             "①那一格填的目录和②选的策略都不参与。要记录里那批分区此刻都已挂载。");
    m_remountBtn->setProperty("baseTip", m_remountBtn->toolTip());
    m_remountBtn->setEnabled(false);
    connect(m_remountBtn, &QPushButton::clicked, this, &NasPage::onRemountFsClicked);
    row->addWidget(m_remountBtn);
    m_umountBtn = new QPushButton("卸载该目录");
    m_umountBtn->setObjectName("umountBtn");
    m_umountBtn->setToolTip("umount 挂载点。目录里原有的内容会重新显现。");
    m_umountBtn->setEnabled(false);
    connect(m_umountBtn, &QPushButton::clicked, this, &NasPage::onUmountFsClicked);
    row->addWidget(m_umountBtn);
    v->addLayout(row);
    refreshRaidFsStatus();
    return box;
}
// 把"能不能挂"讲清楚。
void NasPage::refreshRaidFsStatus()
{
    if (!m_fsPill) return;
    struct Row { const char *name; bool has; const char *why; };
    const QList<Row> rows = {
        { "mergerfs",     m_env.mergerfsBinary, "第三方联合文件系统，本程序只检测、不捆绑" },
        { "/dev/fuse",    m_env.fuseDevice,  "内核 FUSE 支持" },
        { "fusermount3",  m_env.fuseMount,   "非 root 挂载助手（apt install fuse3）" },
    };
    QString html;
    for (const Row &r : rows) {
        const QString col = r.has ? Theme::ok().name() : Theme::bad().name();
        html += "<span style=\"color:" + col + "\"> " +
                (r.has ? QString("✓ ") : QString("✗ ")) +
                QString::fromLatin1(r.name) +
                " <span style=\"color:" + Theme::textMute().name() + "\">· " +
                QString::fromUtf8(r.why) + "</span></span>";
    }
    m_fsDeps->setText(html);
    if (m_installFuseBtn)
        m_installFuseBtn->setVisible(m_env.canInstallFuse());
    if (m_env.readyForMerger()) {
        setRole(m_fsPill, "pill-ok");
        m_fsPill->setText(QString::fromUtf8("mergerfs 已就位"));
    } else {
        setRole(m_fsPill, "pill-warn");
        m_fsPill->setText(m_env.mergerfsBinary
            ? QString::fromUtf8("缺 FUSE 挂载助手")
            : QString::fromUtf8("检测不到 mergerfs"));
    }
    QStringList notes;
    notes << QString::fromUtf8(
        "mergerfs 不是 RAID0：一个文件整个落在一个分区上，没有条带；"
        "可用容量 = 各分区空闲之和；坏一块盘，丢的是那块盘上的文件，不是整卷。");
    if (!m_env.mergerfsBinary)
        notes << QString::fromUtf8(
            "本机没有 mergerfs。页顶的「一键安装」会按系统能力选路：Debian/Ubuntu 的仓库里"
            "有现成的包，直接装；openEuler / Fedora 的仓库里没有（实测 dnf 报 "
            "No matching Packages），Arch 只在 AUR —— 那两家它会**从源码编一个**：mergerfs "
            "的源码自带 vendored libfuse（作者改过的 fork），所以不需要发行版的 fuse3 开发头，"
            "只要 g++、make、curl，编完装到 /usr/local/bin/mergerfs（十几兆的中间产物会清掉）；"
            "编完这一格就变成「mergerfs 已就位」——程序按「同目录 → ../lib → /usr/local/bin → "
            "/usr/bin → PATH」找它，装完不用重启程序，刷新一下就认。");
    if (!m_env.fuseDevice)
        notes << QString::fromUtf8(
            "/dev/fuse 不在：那属内核 fuse 模块，装包补不了，"
            "需要先加载 fuse 模块（modprobe fuse）。");
    notes << QString::fromUtf8(
        "①「并成一个目录」那一格就是合并目录本身，随你起（只收 /mnt 的直接子目录）。"
        "路径是否合法、会不会遮住现有内容，这些与 mergerfs 无关，现在就校验并报错。"
        "挂载会在目录上盖一层，原有内容暂时看不见，卸载后回来。");
    notes << QString::fromUtf8(
        "「重新挂载」照元数据里那份记录挂：挂载点、成员、策略三样都取记录里的值，"
        "①那一格填的目录和②选的策略都不参与。重启后 fuse 没起来、卷只在记录里的"
        "时候，这一条把它挂回它自己那个目录；记录里的挂载点不是 /mnt 直接子目录"
        "（/data/merged 那种）时，①那一格装不下它，这一条是唯一能挂回原处的路。");
    m_fsNote->setText(notes.join(QString::fromUtf8(" ｜ ")));
    if (m_umountBtn)
        m_umountBtn->setEnabled(m_env.mergerfsBinary
            && Nas::validateMountPoint(m_mountPoint->text().trimmed()).isEmpty());
    if (m_mountBtn) {
        const bool ready = m_env.readyForMerger()
            && Nas::validateMountPoint(m_mountPoint->text().trimmed()).isEmpty()
            && m_board->members().size() >= Nas::kMergerMinMembers;
        const bool mountedAdopt = adoptedMountUsable() && adoptedArrayMounted();
        m_mountBtn->setEnabled(ready && !mountedAdopt);
        m_mountBtn->setToolTip(mountedAdopt
            ? QString::fromUtf8("这批分区已经挂在 %1。要挂到别的目录，先「卸载该目录」再挂。")
                  .arg(m_adoptedMount)
            : m_mountBtn->property("baseTip").toString());
    }
    if (m_remountBtn) {
        Nas::ExistingArray rec;
        const bool have = recordedMergerRecord(&rec);
        const QString why = have ? remountBlock(rec)
            : QString::fromUtf8("这一格选中的分区对不上任何合并卷记录：没有可重挂的那套");
        m_remountBtn->setEnabled(have && why.isEmpty());
        m_remountBtn->setToolTip(why.isEmpty()
            ? m_remountBtn->property("baseTip").toString() : why);
    }
    const QString merged = m_mountPoint->text().trimmed();
    if (m_modeSmb->isChecked() && !merged.isEmpty() && m_smbPath->text() != merged)
        m_smbPath->setText(merged);
}
void NasPage::onMountFsClicked()
{
    const QString mp = m_mountPoint->text().trimmed();
    if (adoptedMountUsable() && adoptedArrayMounted() && mp == m_adoptedMount) {
        setStatus(QString::fromUtf8("这批分区已经挂在 %1，先卸载才能挂到别处")
                      .arg(m_adoptedMount), true);
        return;
    }
    const QString mpErr = Nas::validateMountPoint(mp);
    if (!mpErr.isEmpty()) { setStatus("挂载目录：" + mpErr, true); return; }
    const QString conflict = Nas::mountPointConflict(mp, m_sysMounts);
    if (!conflict.isEmpty()) { setStatus("挂载目录：" + conflict, true); return; }
    // 3) 目录若非空，挂载会把它遮住。这里读一次真实目录：遮内容不是损坏， 卸载就恢复，所以是"要让人知道"而不是"拒绝"。
    QDir probe(mp);
    if (probe.exists()) {
        const QStringList entries =
            probe.entryList(QDir::AllEntries | QDir::Hidden | QDir::System);
        const QString busy = Nas::mountPointBusy(mp, entries);
        if (!busy.isEmpty() &&
            QMessageBox::warning(this, "目录已有内容",
                QString("%1\n\n确定要挂上去吗？（卸载后这些会重新显现）").arg(busy),
                QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel)
                != QMessageBox::Ok) {
            setStatus("已取消：不挂到非空目录", true);
            return;
        }
    }
    const Nas::Plan plan = currentPlan();
    if (plan.engine != Nas::Engine::MergerFs) {
        setStatus("这一格是 mergerfs 的：换到 mergerfs 引擎再挂。"
                  "mdadm 卷要挂成目录，请走 iSCSI 或在别处自己 mount /dev/mdX", true);
        return;
    }
    QStringList srcs;
    QString why;
    if (!mergerDirs(&srcs, mp, &why)) { setStatus(why, true); return; }
    const auto steps = m_ctl.planMergerfsMount(plan, mp);
    if (steps.isEmpty()) { setStatus("命令生成失败：参数不合法", true); return; }
    const QVector<NasController::Step> go =
        confirmSteps(steps, QString::fromUtf8("mergerfs：把 %1 个分区并成 %2")
                                  .arg(srcs.size()).arg(mp));
    if (go.isEmpty()) return;
    m_pendingRun = RunKind::MergerMount;
    m_pendingMergerMount = mp;
    runPrivPlan(go, privLabel(go));
}
// 「重新挂载」：照元数据里那份记录挂回去 —— 挂载点、成员、策略三样都取记录里的值。
void NasPage::onRemountFsClicked()
{
    Nas::ExistingArray rec;
    if (!recordedMergerRecord(&rec)) {
        setStatus("这一格选中的分区对不上任何合并卷记录：没有可重挂的那套", true);
        return;
    }
    const QString why = remountBlock(rec);
    if (!why.isEmpty()) { setStatus(why, true); return; }
    const auto steps = m_ctl.planMergerfsRemount(rec);
    if (steps.isEmpty()) {
        setStatus("重挂命令生成失败：记录里的挂载点、source 或策略不合法", true);
        return;
    }
    const QVector<NasController::Step> go = confirmSteps(
        steps, QString::fromUtf8("重新挂载 mergerfs 卷 %1（挂回它记录的那个目录，策略照记录）")
                   .arg(rec.name));
    if (go.isEmpty()) return;
    m_pendingRun = RunKind::MergerMount;
    m_pendingMergerMount = rec.name;
    runPrivPlan(go, privLabel(go));
}
// 卸载。只撤我们自己挂的那个目录，且必须由用户点： umount 一个正在被影视服务读取的目录会让对方的 IO 报错。
void NasPage::onUmountFsClicked()
{
    const QString mp = m_mountPoint->text().trimmed();
    const QString mpErr = Nas::validateMountPoint(mp);
    if (!mpErr.isEmpty()) { setStatus("挂载目录：" + mpErr, true); return; }
    const auto steps = m_ctl.planRaidfsUnmount(mp);
    if (steps.isEmpty()) { setStatus("卸载目标不合法", true); return; }
    const auto toRun = confirmSteps(steps, "卸载挂载目录");
    if (toRun.isEmpty()) return;
    runPrivPlan(toRun, privLabel(toRun));
}
// 一键装 fuse。这里再判一次 canInstallFuse 不是冗余：按钮虽然只在为真时才 显示，但从显示到点击之间环境可能变（比如用户自己在别处装了）。
void NasPage::onInstallFuseClicked()
{
    if (!m_env.canInstallFuse()) {
        setStatus("当前不适合一键安装（非 apt 系，或缺少 apt，或 fuse 已就绪）", true);
        return;
    }
    const auto steps = m_ctl.planInstallFuse();
    const auto go = confirmSteps(steps, "安装 fuse3");
    if (go.isEmpty()) return;
    runPrivPlan(go, privLabel(go));
}
// 这一格是本页少数"点下去真的会动数据、但不要 root"的地方。措辞因此全部 围绕两个数字：差几个文件、差多少字节。
QWidget *NasPage::buildMergerBox()
{
    auto *box = new QWidget();
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 8, 0, 0);
    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    auto *step1 = new QLabel(QString::fromUtf8("① 选分区：在上方盘位图点选 ≥2 个已挂载分区（mergerfs 合并的是它们的挂载点，不碰分区数据）"));
    capNoteLabel(step1);
    step1->setStyleSheet("font-weight:bold;");
    v->addWidget(step1);
    m_mergerSources = new QLabel();
    m_mergerSources->setObjectName("mergerSources");
    m_mergerSources->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // 成员列表随机器变长， 所以这一条也带上限：上限见 capNoteLabel。
    capNoteLabel(m_mergerSources);
    m_mountPoint = new QLineEdit();
    m_mountPoint->setObjectName("mountPoint");
    // 占位写默认值本身（Nas::kMergerDefaultMount），不另编一个名字：这一格的默认值 就是它。
    m_mountPoint->setPlaceholderText(QString::fromUtf8(Nas::kMergerDefaultMount));
    m_mountPoint->setToolTip("只接受 /mnt 的直接子目录。这一格就是合并目录本身："
                             "mergerfs 把选中的分区并成它。挂到会遮内容：原目录里的东西"
                             "在挂载期间看不见，卸载后回来。");
    // 用户边打字边要看到结论：共享路径、两个按钮的启禁用都跟着它。
    connect(m_mountPoint, &QLineEdit::textChanged, this, [this](const QString &){
        updateSummary();
        syncExportMode(m_board->members().size());
    });
    auto *scope = new QLabel("限定在 /mnt 的直接子目录：这一层不会盖住系统运行需要的目录，也不会挂到已有分区的挂载点里面去（那样分区一旦没挂，数据会写进根盘的同名目录，极难发现）。");
    capNoteLabel(scope);
    scope->setProperty("role", "mute");
    form->addRow(QString::fromUtf8("合并哪些分区"), m_mergerSources);
    form->addRow(QString::fromUtf8("并成一个目录"), m_mountPoint);
    form->addRow("", scope);
    m_mergerAdopt = new QLabel();
    m_mergerAdopt->setObjectName("mergerAdopt");
    // 沿用那一段是整页最长的文字（挂载点、成员数、策略、两条重挂路的分别都要说）， 整句实测 2130px —— 这一条是这一页溢出最厉害的一处。
    capNoteLabel(m_mergerAdopt);
    m_mergerAdopt->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_mergerAdopt->setProperty("role", "note");
    m_mergerAdopt->setVisible(false);
    v->addWidget(m_mergerAdopt);
    auto *note = new QLabel(QString::fromUtf8(
        "mergerfs 不是 RAID0：一个文件整个落在一个分区上，没有条带；"
        "坏一块盘，丢的是那块盘上的文件，不是整卷。可用容量 = 各分区空闲之和。"));
    capNoteLabel(note);
    note->setObjectName("mergerNote");
    note->setProperty("role", "mute");
    v->addLayout(form);
    v->addWidget(note);
    return box;
}
// 所选分区如果**正好**是某个已挂载 mergerfs 卷的全部成员，返回那个真挂载点。
QString NasPage::adoptedMergerMount() const
{
    QStringList srcs;
    for (const QString &dev : m_board->members()) {
        for (const NasBoardWidget::Disk &d : m_disks)
            if (d.device == dev && !d.mountpoint.isEmpty()) srcs << d.mountpoint;
    }
    if (srcs.size() < Nas::kMergerMinMembers) return QString();
    QStringList norm;
    for (const QString &s : srcs) norm << Container::hostViewPath(s);
    return Nas::mergerMountForSources(m_arrays, norm);
}
// 「挂载目录」这一格只收 /mnt 的直接子目录，所以非那个形状的挂载点装不进来 （/data/merged 是别人挂的形态）。
bool NasPage::adoptedMountUsable() const
{
    return !m_adoptedMount.isEmpty() && Nas::validateMountPoint(m_adoptedMount).isEmpty();
}
// 沿用的那一套**此刻挂在不在**。
bool NasPage::adoptedArrayMounted() const
{
    if (m_adoptedMount.isEmpty()) return false;
    for (const Nas::ExistingArray &a : m_arrays)
        if (a.engine == Nas::Engine::MergerFs && a.name == m_adoptedMount)
            return a.mounted;
    return false;
}
// 元数据记着、且与当前选中成员**正对上**（m_adoptedMount 就是它）的那套 mergerfs 卷。
bool NasPage::recordedMergerRecord(Nas::ExistingArray *out) const
{
    if (!out || m_adoptedMount.isEmpty()) return false;
    for (const Nas::ExistingArray &a : m_arrays)
        if (a.engine == Nas::Engine::MergerFs && a.name == m_adoptedMount) {
            *out = a;
            return true;
        }
    return false;
}
// 「重新挂载」的判据，只写在这一处：refreshRaidFsStatus 用它算按钮的启禁用与 tooltip。
QString NasPage::remountBlock(const Nas::ExistingArray &rec) const
{
    if (!m_env.readyForMerger())
        return QString::fromUtf8("mergerfs 环境还没齐（二进制、/dev/fuse、fusermount3 —— "
                                 "缺哪样看上面那一行）");
    if (rec.mounted)
        return QString::fromUtf8("%1 已经挂在 %2：先「卸载该目录」才谈得上重挂")
                    .arg(rec.note, rec.name);
    if (rec.members.size() < Nas::kMergerMinMembers)
        return QString::fromUtf8("记录里只有 %1 支 source：mergerfs 要至少 %2 支才有"
                                 "「合并」这件事").arg(rec.members.size())
                                              .arg(Nas::kMergerMinMembers);
    for (const QString &mp : rec.members) {
        if (deviceForMountPoint(Container::hostViewPath(mp)).isEmpty())
            return QString::fromUtf8("记录里的 %1 现在没挂载（盘位上没有它）："
                                     "先把那块盘挂上再重挂").arg(mp);
    }
    const QString clean = QDir::cleanPath(rec.name);
    const QString mpErr = Nas::validateRecordedMountPoint(clean);
    if (!mpErr.isEmpty())
        return mpErr + QString::fromUtf8(" —— 要挂到别的目录，就在①那一格填一个，"
                                         "用「创建并挂载」");
    for (const QString &s : rec.members) {
        const QString p = QDir::cleanPath(s);
        if (clean == p || clean.startsWith(p + "/"))
            return QString::fromUtf8("记录里的挂载点 %1 在 source %2 里面：那会让 mergerfs "
                                     "自己套自己，不挂").arg(rec.name, s);
    }
    if (Nas::safeMergerPolicyOption(rec.policyOption).isEmpty())
        return QString::fromUtf8("记录里的策略值「%1」不是 mergerfs 认的形状，不猜 —— "
                                 "要挂就在②里选一条策略，用「创建并挂载」")
                    .arg(rec.policyOption);
    return QString();
}
// mergerfs 的 source 列表与合并挂载点，带全部守卫。与 mirrorDirs 同一套形状： 返回 false 时 *why 一定是要显示给用户看的那句话。
bool NasPage::mergerDirs(QStringList *sources, const QString &mountIn, QString *why) const
{
    const Nas::Plan plan = currentPlan();
    QVector<QString> devs;
    for (const Nas::Member &m : plan.members) devs << m.device;
    if (!membersGateOpen(Nas::Engine::MergerFs, devs)) {
        *why = Nas::mergerMembersWarning(devs);
        return false;
    }
    QStringList out;
    for (int i = 0; i < plan.members.size(); ++i) {
        const Nas::Member &m = plan.members.at(i);
        const QString err = Nas::validateMergerSource(m.filePath);
        if (!err.isEmpty()) {
            *why = QString::fromUtf8("第 %1 个 source（%2）：%3")
                        .arg(i + 1).arg(m.device).arg(err);
            return false;
        }
        out << m.filePath;
    }
    const QString conf = Nas::mergerSourcesConflict(out);
    if (!conf.isEmpty()) { *why = conf; return false; }
    const QString mpErr = Nas::validateMountPoint(mountIn);
    if (!mpErr.isEmpty()) { *why = QString::fromUtf8("合并挂载点：%1").arg(mpErr); return false; }
    if (!m_env.mergerfsBinary) {
        *why = QString::fromUtf8("检测不到 mergerfs —— 它是第三方包，本程序只负责检测，"
                                 "不能凭空空挂载。Debian/Ubuntu 的仓库里有 mergerfs，"
                                 "openEuler / Fedora 的仓库里没有（实测 dnf 报 No matching Packages）。");
        return false;
    }
    if (!m_env.fuseDevice) {
        *why = QString::fromUtf8("/dev/fuse 不在 —— 那是内核 fuse 模块，装包补不了，"
                                 "需要先加载 fuse 模块。");
        return false;
    }
    if (!m_env.fuseMount) {
        *why = QString::fromUtf8("缺 fusermount3（挂载 FUSE 卷的助手），可以用页顶的一键安装装。");
        return false;
    }
    *sources = out;
    return true;
}
void NasPage::refreshMergerBox()
{
    if (!m_mergerSources) return;
    const Nas::Engine eng = engineFromIndex(m_engine->currentIndex());
    if (eng != Nas::Engine::MergerFs) {
        m_smbPath->setReadOnly(false);
        m_smbPath->setToolTip(m_smbPath->property("baseTip").toString());
        m_smbWrite->setEnabled(true);
        if (m_mergerAdopt) { m_mergerAdopt->clear(); m_mergerAdopt->setVisible(false); }
        refreshMembersWarn();
        return;
    }
    const Nas::Plan plan = currentPlan();
    QStringList lines;
    for (int i = 0; i < plan.members.size(); ++i) {
        const Nas::Member &m = plan.members.at(i);
        lines << QString::fromUtf8("第 %1 个：%2　%3（空闲 %4）")
                    .arg(i + 1).arg(m.device, m.filePath, Nas::humanSize(m.capacity));
    }
    m_mergerSources->setText(lines.isEmpty()
        ? QString::fromUtf8("（先在上方点选分区，顺序就是 mergerfs 的 source 顺序）")
        : lines.join("\n"));
    const QString mp = m_mountPoint->text().trimmed();
    if (m_mergerAdopt) {
        const bool show = !m_adoptedMount.isEmpty();
        m_mergerAdopt->setVisible(show);
        m_mergerAdopt->clear();
        if (show) {
            QStringList srcs;
            for (const Nas::ExistingArray &a : m_arrays)
                if (a.engine == Nas::Engine::MergerFs && a.name == m_adoptedMount)
                    srcs = a.members;
            const QString who = QString::fromUtf8("沿用检测到的挂载 %1（mergerfs 认出的成员：%2）")
                                    .arg(m_adoptedMount, srcs.join(QString::fromUtf8("、")));
            const bool mounted = adoptedArrayMounted();
            m_mergerAdopt->setText(adoptedMountUsable()
                ? (mounted
                    ? QString::fromUtf8("%1。①「并成一个目录」已填成它，共享路径与"
                                        "「卸载该目录」也跟着这一格。「创建并挂载」与"
                                        "「重新挂载」都已禁用：这批分区已经挂在这个目录上，"
                                        "要先卸载才能挂到别处。")
                          .arg(who)
                    : QString::fromUtf8("%1，现在没挂着。①「并成一个目录」已填成它，"
                                        "共享路径与「卸载该目录」都指这里。点「重新挂载」按"
                                        "它记录的挂载点与策略挂回来（这一格已填成它，点"
                                        "「创建并挂载」也是同一个目录，策略用②选的那条）。")
                      .arg(who))
                : QString::fromUtf8("%1%2。它不是 /mnt 的直接子目录，①那一格装不下它："
                                    "「创建并挂载 / 卸载该目录」说的是①那一格现在填的目录。"
                                    "要挂回它自己那个目录点「重新挂载」（挂载点、成员、策略"
                                    "照记录，①那一格与②那条策略都不参与）。这一卷要卸载的"
                                    "话请自己 umount %3。共享页的共享路径跟着①那一格走。")
                      .arg(who,
                           mounted ? QString::fromUtf8("（挂载中）")
                                   : QString::fromUtf8("（现在没挂着）"),
                           m_adoptedMount));
        }
    }
    const bool smb = m_modeSmb->isChecked();
    m_smbPath->setReadOnly(true);
    m_smbPath->setToolTip(m_adoptedMount.isEmpty()
        ? m_smbPath->property("baseTip").toString()
        : QString::fromUtf8("这一格只读：共享的就是①「并成一个目录」那一格填的目录，跟着"
                            "那一格走，不跟着名称走。检测到已有挂载 %1 时那一格填的就是它，"
                            "所以两边是同一个目录。要改共享别的目录，换 mdadm 或单分区。")
              .arg(m_adoptedMount));
    if (smb && !mp.isEmpty() && m_smbPath->text() != mp) m_smbPath->setText(mp);
    if (smb && m_smbName->text().isEmpty()) {
        const QString n = plan.volumeName;
        if (!n.isEmpty() && Nas::validateShareName(n).isEmpty()) m_smbName->setText(n);
    }
    refreshMembersWarn();
}
// 成员组合告警行（阵列区那一行）：镜像与 mergerfs 共用，只在这里算一次。放行判据 membersGateOpen 也在这里读，红字与按钮可用性不会各说各话。
void NasPage::refreshMembersWarn()
{
    if (!m_membersWarn) return;
    const Nas::Engine eng = engineFromIndex(m_engine->currentIndex());
    const bool shown = m_arrayBox && m_arrayBox->isVisible()
                       && eng != Nas::Engine::Mdadm;
    if (!shown) {
        m_membersWarn->setVisible(false);
        m_membersAckBtn->setVisible(false);
        if (m_membersWarnRow) m_membersWarnRow->setVisible(false);
        return;
    }
    const Nas::Plan plan = currentPlan();
    QVector<QString> devList;
    for (const Nas::Member &m : plan.members) devList << m.device;
    const bool merger = eng == Nas::Engine::MergerFs;
    const QString warn  = merger ? Nas::mergerMembersWarning(devList)
                                 : Nas::mirrorMembersWarning(devList);
    const auto issue    = merger ? Nas::mergerMembersIssue(devList)
                                 : Nas::mirrorMembersIssue(devList);
    const QString pairKey = devList.join(QLatin1Char(','));
    const bool acked = (issue == Nas::MembersIssue::SameDisk && pairKey == m_sameDiskAckKey);
    if (acked) {
        m_membersWarn->setVisible(false);
        m_membersAckBtn->setVisible(false);
        if (m_membersWarnRow) m_membersWarnRow->setVisible(false);
        return;
    }
    m_membersWarn->setText(warn);
    m_membersWarn->setVisible(!warn.isEmpty());
    m_membersAckBtn->setVisible(issue == Nas::MembersIssue::SameDisk);
    m_membersAckBtn->setText(QString::fromUtf8("知道了"));
    m_membersAckBtn->setEnabled(true);
    if (m_membersWarnRow) m_membersWarnRow->setVisible(!warn.isEmpty());
}
// 放行判据只写一份：镜像的按钮、mirrorDirs、定时器、mergerfs 的挂载与创建， 全都问它。
bool NasPage::membersGateOpen(Nas::Engine engine, const QVector<QString> &devices) const
{
    const auto iss = (engine == Nas::Engine::MergerFs)
        ? Nas::mergerMembersIssue(devices) : Nas::mirrorMembersIssue(devices);
    return iss == Nas::MembersIssue::None
           || (iss == Nas::MembersIssue::SameDisk
               && devices.join(QLatin1Char(',')) == m_sameDiskAckKey);
}
void NasPage::onMembersAckSameDisk()
{
    const Nas::Plan plan = currentPlan();
    const Nas::Engine eng = engineFromIndex(m_engine->currentIndex());
    QVector<QString> devList;
    for (const Nas::Member &m : plan.members) devList << m.device;
    const auto iss = (eng == Nas::Engine::MergerFs)
        ? Nas::mergerMembersIssue(devList) : Nas::mirrorMembersIssue(devList);
    if (iss != Nas::MembersIssue::SameDisk) return;
    m_sameDiskAckKey = devList.join(QLatin1Char(','));
    refreshMembersWarn();
    refreshMirrorBox();
    refreshMergerBox();
    setStatus(eng == Nas::Engine::MergerFs
        ? QString::fromUtf8("已确认：这几块分区在同一块盘上，创建与挂载放行。"
                            "目录照做（多一个能装片子的地方），没有加速、没有冗余 —— "
                            "坏盘时这些分区上的文件一起没，这条不会因为确认而变。")
        : QString::fromUtf8("已确认：两份在同一块盘上，同步与查副本放行。"
                            "副本照做（防误删、防手滑覆盖），坏盘时两份一起没 —— "
                            "这条不会因为确认而变。"),
        true);
}
// 三个决定，改界面之前先看： · 路径只显示不给输入：这个值会进 nasrs 的 argv，而那条命令带删除能力。
QWidget *NasPage::buildMirrorBox()
{
    auto *box = new QWidget();
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 8, 0, 0);
    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    m_mirrorPrimary = new QLabel();
    m_mirrorPrimary->setObjectName("mirrorPrimary");
    m_mirrorPrimary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_mirrorSecondary = new QLabel();
    m_mirrorSecondary->setObjectName("mirrorSecondary");
    m_mirrorSecondary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(QString::fromUtf8("主副本（写这里）"), m_mirrorPrimary);
    form->addRow(QString::fromUtf8("副本（同步过去）"), m_mirrorSecondary);
    m_mirrorAccess = new QComboBox();
    m_mirrorAccess->setObjectName("mirrorAccess");
    m_mirrorAccess->addItem(QString::fromUtf8("主副本 —— 默认，读写都在它上面"), 0);
    m_mirrorAccess->addItem(QString::fromUtf8("副本网 —— 主盘故障时切过来顶住"), 1);
    m_mirrorAccess->setToolTip(QString::fromUtf8(
        "这一项决定 SMB 共享把哪个目录交给访问者。\n"
        "副本网是上一次同步时的快照：切过去之后，这期间主副本上的新写入看不见。"));
    connect(m_mirrorAccess, &QComboBox::currentIndexChanged,
            this, &NasPage::onMirrorAccessChanged);
    form->addRow(QString::fromUtf8("访问哪一份"), m_mirrorAccess);
    m_mirrorPill = new QLabel(QString::fromUtf8("没查过"));
    m_mirrorPill->setObjectName("mirrorPill");
    m_mirrorPill->setProperty("role", "pill-warn");
    m_mirrorState = new QLabel(QString::fromUtf8("点右边那个按钮，看看两份差多少"));
    m_mirrorState->setObjectName("mirrorState");
    m_mirrorState->setWordWrap(true);
    m_mirrorState->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_mirrorState->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_mirrorCheckBtn = new QPushButton(QString::fromUtf8("查副本落后多少"));
    m_mirrorCheckBtn->setObjectName("mirrorCheckBtn");
    m_mirrorCheckBtn->setToolTip(QString::fromUtf8(
        "遍历两个目录逐项比对（nasrs mirror --report）。只读，不写任何文件；"
        "文件很多时要几十秒。"));
    connect(m_mirrorCheckBtn, &QPushButton::clicked, this, &NasPage::onMirrorCheckClicked);
    auto *stateRow = new QHBoxLayout();
    stateRow->setContentsMargins(0, 0, 0, 0);
    stateRow->addWidget(m_mirrorPill);
    stateRow->addWidget(m_mirrorState, 1);
    stateRow->addWidget(m_mirrorCheckBtn);
    form->addRow(QString::fromUtf8("同步状态"), stateRow);
    m_mirrorDeleteExtras = new QCheckBox(
        QString::fromUtf8("同步时删掉副本上「主网没有」的文件（默认不删）"));
    m_mirrorDeleteExtras->setToolTip(QString::fromUtf8(
        "默认关：主网误删的东西一旦同步过去，两份就都没了。\n"
        "保持关闭，多出来的旧文件只占空间，不伤人。\n"
        "常驻服务永远只增不删；勾了这项只影响手动点「同步到副本」这一轮。"));
    form->addRow(QString(), m_mirrorDeleteExtras);
    auto *svcNote = new QLabel(QString::fromUtf8(
        "常驻同步：由 systemd 服务负责（创建阵列时生成 nasrs-mirror-<卷名>.service，"
        "每 5 分钟一轮，只增不删；开机自启，崩了自动拉起）"));
    svcNote->setObjectName("mirrorServiceNote");
    svcNote->setWordWrap(true);
    svcNote->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(QString(), svcNote);
    v->addLayout(form);
    auto *row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->addStretch(1);
    m_mirrorSyncBtn = new QPushButton(QString::fromUtf8("同步到副本"));
    m_mirrorSyncBtn->setObjectName("mirrorSyncBtn");
    m_mirrorSyncBtn->setToolTip(QString::fromUtf8(
        "让常驻服务立刻跑一轮（systemctl start + SIGUSR1），不等下一个间隔。\n"
        "常驻服务由 systemd 管，root 跑、--preserve 保留源属主。"));
    connect(m_mirrorSyncBtn, &QPushButton::clicked, this, &NasPage::onMirrorSyncClicked);
    row->addWidget(m_mirrorSyncBtn);
    v->addLayout(row);
    refreshMirrorBox();
    return box;
}
void NasPage::setMirrorPill(const QString &text, const char *role)
{
    if (!m_mirrorPill) return;
    m_mirrorPill->setText(text);
    ::setRole(m_mirrorPill, role);
}
// 算出并校验两个副本目录。三个入口（同步、查询、定时器）共用同一套守卫， 免得其中一处漏了"目录正好等于挂载点"这种检查，另两处挡住了。
bool NasPage::mirrorDirs(QString *primary, QString *secondary, QString *why) const
{
    const Nas::Plan plan = currentPlan();
    if (plan.engine != Nas::Engine::MirrorRs) {
        *why = QString::fromUtf8("当前不是镜像引擎");
        return false;
    }
    QVector<QString> devs;
    for (const Nas::Member &m : plan.members) devs << m.device;
    if (!membersGateOpen(Nas::Engine::MirrorRs, devs)) {
        *why = Nas::mirrorMembersWarning(devs);
        return false;
    }
    const QString p = plan.members.at(0).filePath;
    const QString s = plan.members.at(1).filePath;
    if (p.isEmpty() || s.isEmpty()) {
        *why = QString::fromUtf8("有成员所在分区没有挂载点：副本目录没有落脚处。"
                                 "先把它挂载上再刷新。");
        return false;
    }
    const QString pErr = Nas::validateMirrorDir(p);
    if (!pErr.isEmpty()) { *why = QString::fromUtf8("主副本目录：%1").arg(pErr); return false; }
    const QString sErr = Nas::validateMirrorDir(s);
    if (!sErr.isEmpty()) { *why = QString::fromUtf8("副本目录：%1").arg(sErr); return false; }
    QStringList mounts;
    for (const NasBoardWidget::Disk &d : m_disks)
        if (!d.mountpoint.isEmpty()) mounts << d.mountpoint;
    const QString pc = Nas::mirrorDirConflict(p, mounts);
    if (!pc.isEmpty()) { *why = QString::fromUtf8("主副本目录：%1").arg(pc); return false; }
    const QString sc = Nas::mirrorDirConflict(s, mounts);
    if (!sc.isEmpty()) { *why = QString::fromUtf8("副本目录：%1").arg(sc); return false; }
    if (!m_env.nasrsBinary) {
        *why = QString::fromUtf8("nasrs 引擎不在程序旁边 —— 它随本程序一起发布，不是发行版的包");
        return false;
    }
    *primary = p;
    *secondary = s;
    return true;
}
void NasPage::refreshMirrorBox()
{
    if (!m_mirrorPrimary) return;
    const bool mirror = engineFromIndex(m_engine->currentIndex()) == Nas::Engine::MirrorRs;
    if (!mirror) {
        m_smbPath->setReadOnly(false);
        m_smbPath->setToolTip(m_smbPath->property("baseTip").toString());
        m_smbWrite->setEnabled(true);
        return;
    }
    const Nas::Plan plan = currentPlan();
    QString devs;
    auto labelFor = [this, &plan](int i) -> QString {
        if (i >= plan.members.size()) return QString();
        const Nas::Member &m = plan.members.at(i);
        for (const Nas::ExistingArray &a : m_arrays)
            if (a.engine == Nas::Engine::MergerFs && a.name == m.filePath)
                return QString::fromUtf8("合并卷");
        return m.device;
    };
    const QString p = plan.members.size() > 0 ? plan.members.at(0).filePath : QString();
    const QString s = plan.members.size() > 1 ? plan.members.at(1).filePath : QString();
    // 两条路径长得几乎一样（都是 …/<卷名>.nas-mirror），只报路径分不清谁是谁， 所以各自带上它所在的那个分区名。
    m_mirrorPrimary->setText(p.isEmpty()
        ? QString::fromUtf8("（先在上方点选第一个分区）") : p + "　· " + labelFor(0));
    m_mirrorSecondary->setText(s.isEmpty()
        ? QString::fromUtf8("（再点选第二个分区）") : s + "　· " + labelFor(1));
    Q_UNUSED(devs);
    // 告警行与「知道了」在阵列区那一行，由 refreshMembersWarn 统一算（两条路线 共用），这里只读放行判据。
    refreshMembersWarn();
    QVector<QString> devList;
    for (const Nas::Member &m : plan.members) devList << m.device;
    const bool gateOpen = membersGateOpen(Nas::Engine::MirrorRs, devList);
    m_mirrorSyncBtn->setEnabled(gateOpen && !m_ctl.busy());
    m_mirrorCheckBtn->setEnabled(gateOpen && !m_ctl.busy());
    const bool accessSecondary = (m_mirrorAccess->currentIndex() == 1);
    const QString acc = accessSecondary ? s : p;
    m_smbPath->setReadOnly(true);
    if (!acc.isEmpty() && m_smbPath->text() != acc) m_smbPath->setText(acc);
    if (accessSecondary) {
        if (m_smbWrite->isChecked()) m_smbWrite->setChecked(false);
        m_smbWrite->setEnabled(false);
    } else {
        m_smbWrite->setEnabled(true);
    }
}
void NasPage::onMirrorAccessChanged(int idx)
{
    Q_UNUSED(idx)
    refreshMirrorBox();
    // 这句话就是"访问哪一份"这个下拉框的全部后果，放在这里说而不是写进 tooltip：tooltip 要鼠标停上去才看得到。
    setStatus(Nas::mirrorRoleNote(m_mirrorAccess->currentIndex() == 0));
}
void NasPage::onMirrorSyncClicked()
{
    QString p, s, why;
    if (!mirrorDirs(&p, &s, &why)) { setStatus(why, true); return; }
    const bool del = m_mirrorDeleteExtras->isChecked();
    const auto steps = m_ctl.planMirrorSync(p, s, del, true,
                                             m_volName->text().trimmed());
    if (steps.isEmpty()) {
        setStatus("生成同步命令失败（目录名不合法，或引擎不在程序旁边）", true);
        return;
    }
    QVector<NasController::Step> go;
    if (del) {
        m_pendingConfirmName  = m_volName->text().trimmed();
        m_pendingConfirmLabel = QString::fromUtf8("卷名");
        go = confirmSteps(steps, QString::fromUtf8("同步到副本（含删除多余文件）"));
    } else {
        go = steps;
    }
    if (go.isEmpty()) return;
    setMirrorPill(QString::fromUtf8("同步中…"), "pill-warn");
    m_mirrorState->setText(QString::fromUtf8("正在拷贝…文件多时要等一会儿，别关页面"));
    m_pendingRun = RunKind::MirrorSync;
    runPrivPlan(go, privLabel(go));
}
void NasPage::onMirrorCheckClicked()
{
    QString p, s, why;
    if (!mirrorDirs(&p, &s, &why)) { setStatus(why, true); return; }
    setMirrorPill(QString::fromUtf8("查询中…"), "pill-warn");
    m_mirrorState->setText(QString::fromUtf8("正在遍历两个目录…文件多时要几十秒"));
    // 用 singleShot(0) 而不是就地查询：状态文字得先画出来，界面才有反应。
    QTimer::singleShot(0, this, [this, p, s]() {
        applyMirrorStatus(m_ctl.queryMirrorStatus(p, s));
    });
}
void NasPage::applyMirrorStatus(const NasController::MirrorStatus &st)
{
    m_mirrorState->setText(st.summaryLine());
    if (!st.parsed) {
        setMirrorPill(QString::fromUtf8("读不到"), "pill-warn");
        setStatus(st.error.isEmpty() ? QString::fromUtf8("读不到副本状态") : st.error, true);
        return;
    }
    if (!st.ok) {
        setMirrorPill(QString::fromUtf8("%1 个文件失败").arg(st.failed), "pill-warn");
    } else if (st.inSync()) {
        setMirrorPill(QString::fromUtf8("已一致"), "pill-ok");
    } else {
        setMirrorPill(QString::fromUtf8("落后 %1 个").arg(st.lagFiles), "pill-warn");
    }
    setStatus(st.summaryLine(), !st.ok);
    if (!st.messages.isEmpty())
        m_mirrorState->setText(st.summaryLine() + "\n· " + st.messages.join("\n· "));
}
// 这一页的 root 步骤一律经**一次** sudo。
bool NasPage::askSudoPassword(const QString &title, QString *pw)
{
    switch (AdminHelper::promptSudoPassword(this, title, pw)) {
    case AdminHelper::PrivPrompt::Proceed:       return true;
    case AdminHelper::PrivPrompt::Cancelled:      return false;
    case AdminHelper::PrivPrompt::EmptyPassword:
        setStatus(QString::fromUtf8("提权密码为空 —— 免密的机器不会走到这一格，"
                                    "所以这一格不能空着。"), true);
        return false;
    }
    return false;
}
QString NasPage::privLabel(const QVector<NasController::Step> &steps) const
{
    return NasController::privLabel(steps);
}
void NasPage::runPrivPlan(const QVector<NasController::Step> &steps, const QString &title)
{
    QString pw;
    if (NasController::needsPriv(steps) && !askSudoPassword(title, &pw)) return;
    m_ctl.setSudoPassword(pw);
    m_ctl.run(steps);
}
// ── 页顶通栏：一键安装依赖的组件（dnf / apt-get / pacman）───── 为什么这一条走 sudo + 密码框。
void NasPage::onInstallAllDepsClicked()
{
    if (m_installProc && m_installProc->state() != QProcess::NotRunning) {
        setStatus("上一次安装还在跑，等它结束再点", true);
        return;
    }
    // 重探一次再用：从页面刷到现在，用户可能自己装了包，也可能刚接上网络。要紧的是「确认框里看到的缺失项」和「真去装的那批」来自同一次探测。
    refresh();
    if (m_env.pkg == Nas::Pkg::None) {
        setStatus("系统里没有 dnf / apt-get / pacman，不能一键安装。缺："
                      + m_env.missingDepLabels.join("、"), true);
        return;
    }
    if (!m_env.hasMissingDeps()) {
        setStatus("依赖已齐备，不需要装", false);
        return;
    }
    const NasController::InstallPlan plan = m_ctl.planInstallDeps(m_env);
    if (!plan.valid()) {
        const QString msg = !plan.blocked.isEmpty()
            ? QString("%1 在 %2 的官方仓库里没有对应的包，页顶按钮帮不上 —— 要自己装"
                      "（apt 系的机器上这一项有包，那一家的按钮才真能装）")
                  .arg(plan.blocked.join("、"), plan.pmName)
            : "依赖清单没通过包名白名单，已中止（不该发生，请把本页日志发出来）";
        setStatus(msg, true);
        QMessageBox::warning(this, "一键安装帮不上", msg
                             + QString("\n\n这一格（mergerfs 合并目录）在检测不到 mergerfs 时"
                                "只会显示「检测不到 mergerfs」，创建与挂载都会停在那一句，"
                                "不会假装成功。"));
        return;
    }
    m_installPlan = plan;
    QString text = plan.packages.isEmpty()
        ? QString("将从源码编译缺失的组件（需要管理员权限，用 curl + make，不走包管理器）：\n")
        : QString("将用 %1 安装 %2 个组件（需要管理员权限）：\n")
              .arg(plan.pmName).arg(plan.packages.size());
    for (const QString &r : plan.rows)
        text += "  · " + r + "\n";
    text += "\n会执行的命令（set -e：任一条失败就停）：\n";
    for (const QString &c : plan.commands)
        text += "  # " + c + "\n";
    if (!plan.blocked.isEmpty())
        text += "\n这几项它装不了（官方仓库没有对应的包，要自己想办法）：\n  · "
                + plan.blocked.join("\n  · ") + "\n";
    text += plan.packages.isEmpty()
        ? QString("\n会改动系统：从 Debian 的源码包编一个 mergerfs 二进制装到 /usr/local/bin（"
                  "它自带 libfuse，不需要 fuse3 开发头），编译要几分钟，输出会实时贴在下方的日志框里。"
                  "不碰磁盘、不改配置文件、不动已有的共享。")
        : QString("\n会改动系统：装上软件包及其依赖。不碰磁盘、不改配置文件、不动已有的共享。");
    text += "\n装不上时会把包管理器的原话完整贴在页面日志里，不会假装成功。";
    if (QMessageBox::question(this, "一键安装依赖", text,
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes) {
        setStatus("已取消，什么都没装", false);
        return;
    }
    m_installAttempts = 0;
    askInstallPassword();
}
// 取 sudo 密码。免密（sudo -n 直接过）就不问 —— 已经能免密的人还弹框， 只会教会用户"随手回车"，那比不弹更危险。
void NasPage::askInstallPassword()
{
    QString pw;
    if (!AdminHelper::passwordlessSudoAvailable()) {
        bool ok = false;
        const QString prompt = m_installAttempts == 0
            ? QString("请输入管理员密码（sudo）：")
            : QString("密码不对，再输一次：");
        pw = QInputDialog::getText(this, "管理员权限", prompt,
                                   QLineEdit::Password, QString(), &ok);
        if (!ok) { setStatus("已取消，什么都没装", false); return; }
    }
    startInstall(pw);
}
void NasPage::startInstall(const QString &password)
{
    m_installTimedOut = false;
    m_installLog->setVisible(true);
    m_installLog->clear();
    appendInstallLog(m_installPlan.packages.isEmpty()
                         ? QString("# 用 %1 从源码编译缺失组件（仓库里没有现成的包）")
                               .arg(m_installPlan.pmName)
                         : QString("# 用 %1 安装：%2")
                               .arg(m_installPlan.pmName, m_installPlan.packages.join(" ")));
    for (const QString &c : m_installPlan.commands)
        appendInstallLog("$ " + c);
    if (!m_installProc) {
        m_installProc = new QProcess(this);
        m_installProc->setProcessChannelMode(QProcess::MergedChannels);
        connect(m_installProc, &QProcess::readyReadStandardOutput,
                this, &NasPage::onInstallOutput);
        connect(m_installProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, &NasPage::onInstallFinished);
        connect(m_installProc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e != QProcess::FailedToStart) return;
            m_installTimer->stop();
            m_installAllBtn->setEnabled(true);
            m_installAllBtn->setText(kInstallBtnText);
            appendInstallLog("!! 无法启动 sudo —— 系统里可能没装 sudo 命令。");
            setStatus("无法启动提权进程（sudo 不在？）", true);
        });
    }
    if (password.isEmpty()) {
        m_installProc->start("sudo", { "-n", "bash", "-c", m_installPlan.script });
    } else {
        // -p "" 让 sudo 别打印提示语，否则那句"请输入密码"会混进日志第一行， 看起来像是我们输出给用户的字。
        m_installProc->start("sudo", { "-S", "-p", "", "bash", "-c", m_installPlan.script });
        m_installProc->write((password + "\n").toUtf8());
    }
    m_installProc->closeWriteChannel();
    m_installAllBtn->setEnabled(false);
    m_installAllBtn->setText("安装中…（输出见下方日志）");
    setStatus("安装中…");
    m_installTimer->start(kInstallTimeoutMs);
    if (m_installKind == InstallKind::Jellyfin && m_jfInstallBtn) {
        m_jfInstallBtn->setEnabled(false);
        m_jfInstallBtn->setText("安装中…（输出见下方日志）");
    }
    refreshJellyfinBox();
}
void NasPage::appendInstallLog(const QString &chunk)
{
    // \r 也算换行：包管理器用回车刷新同一行进度，不切开的话整个下载过程会 变成一条几万字符的"单行日志"，在框里根本翻不动。
    static const QRegularExpression kNewline(QStringLiteral("[\\r\\n]"));
    const QStringList lines = chunk.split(kNewline, Qt::SkipEmptyParts);
    for (const QString &l : lines)
        m_installLog->appendPlainText(l.trimmed());
    m_installLog->verticalScrollBar()->setValue(m_installLog->verticalScrollBar()->maximum());
}
void NasPage::onInstallOutput()
{
    if (!m_installProc) return;
    const QString chunk = QString::fromUtf8(m_installProc->readAllStandardOutput());
    if (chunk.isEmpty()) return;
    appendInstallLog(chunk);
    // 状态行报最后一行非空输出：包管理器的进度就靠它说话， 比"安装中…"三个字有用。
    static const QRegularExpression kNewline(QStringLiteral("[\\r\\n]"));
    const QStringList lines = chunk.split(kNewline, Qt::SkipEmptyParts);
    if (!lines.isEmpty())
        setStatus(QString("安装中… %1").arg(lines.last().trimmed()));
}
void NasPage::onInstallFinished(int exitCode, QProcess::ExitStatus status)
{
    m_installTimer->stop();
    m_installAllBtn->setEnabled(true);
    m_installAllBtn->setText(kInstallBtnText);
    if (m_installKind == InstallKind::Jellyfin && m_jfInstallBtn) {
        m_jfInstallBtn->setEnabled(true);
        m_jfInstallBtn->setText(kJellyfinInstallBtnText);
    }
    const bool normal = (status == QProcess::NormalExit);
    if (normal && exitCode == 0) {
        appendInstallLog("# 完成");
        refresh();
        if (m_installKind == InstallKind::Jellyfin) {
            if (m_env.readyForJellyfin())
                setStatus(QString::fromUtf8("✅ Jellyfin 装好了，正在 8096 上服务。"
                                            "首次使用要在浏览器里跑它自己的初始化向导"
                                            "（建管理员、建库）；媒体库路径见上面那一格，"
                                            "先点「检查 jellyfin 能不能读」。"), false);
            else
                setStatus(QString::fromUtf8("安装脚本跑完了，但这一格现在的状态不对："
                                            "看上面那行，缺什么写什么（日志在页底）。"), true);
            return;
        }
        if (m_env.missingDeps.isEmpty())
            setStatus("依赖已齐备", false);
        else
            setStatus("装完了，仍缺：" + m_env.missingDepLabels.join("、") + "（见下方日志）", true);
        return;
    }
    if (m_installTimedOut) { setStatus("安装超时，已中止", true); return; }
    if (m_installAttempts < 1 && AdminHelper::isAuthFailure(m_installLog->toPlainText())) {
        ++m_installAttempts;
        setStatus("sudo 密码不对，再输一次", true);
        askInstallPassword();
        return;
    }
    if (!normal) { setStatus("安装进程异常结束（被信号杀死？）", true); return; }
    setStatus(QString("安装失败（退出码 %1），完整输出见下方日志").arg(exitCode), true);
}
// v1 的「电视墙」只做只读索引：扫目录、认视频文件、读已有 nfo。不重命名、不删除、不改任何媒体文件，也不写任何用户目录。
QWidget *NasPage::buildExtensionsTab()
{
    auto *w = new QWidget();
    auto *v = new QVBoxLayout(w);
    v->setContentsMargins(0, 8, 0, 0);
    auto *intro = new QLabel(
        "扩展服务是可选能力，关掉不影响导出。缺的依赖会直接说缺，"
        "不显示假的运行状态。");
    // QLabel 默认 Qt::AutoText：纯文本里写尖括号标签会原样显示。这段本来只要强调，去掉标签最省事。
    intro->setProperty("role", "mute");
    intro->setWordWrap(true);
    v->addWidget(intro);
    auto *docs = new QGroupBox("网页版文档管理 · 浏览器里的共享目录");
    auto *docsv = new QVBoxLayout(docs);
    auto *dDesc = new QLabel(
        "在浏览器里用一个仿 Windows 的桌面浏览共享目录：浏览、预览、下载、上传、"
        "新建文件夹、重命名、删除，壁纸可换。范围只在所选目录之内 —— 越界（`..`、"
        "绝对路径、符号链接逃逸）由**服务端**拒，不是靠界面守。服务由 systemd 管，"
        "以 root 跑，所以上传落盘的文件属主是 root。");
    dDesc->setWordWrap(true);
    dDesc->setProperty("role", "mute");
    docsv->addWidget(dDesc);
    auto *dRow = new QHBoxLayout();
    dRow->addWidget(new QLabel("共享目录"));
    m_docsRoot = new QComboBox();
    m_docsRoot->setToolTip("只列 /mnt 下的挂载点。/mnt 本身不能当共享根：那是挂载容器，"
                           "以后挂上的 U 盘会一起被共享。");
    dRow->addWidget(m_docsRoot, 1);
    dRow->addWidget(new QLabel("端口"));
    m_docsPort = new QSpinBox();
    m_docsPort->setRange(1024, 65535);
    m_docsPort->setValue(Nas::kDocsDefaultPort);
    m_docsPort->setToolTip("1024–65535。内网里暴露的网页端口。");
    dRow->addWidget(m_docsPort);
    docsv->addLayout(dRow);
    // 「不认证」这一档已经删掉：没有账号密码的共享目录等于同网段谁都能读写，
    // 这一页只提供自研账密（local）。跟随系统账密仍然未实现，所以是灰的。
    m_docsAuthLocal = new QRadioButton("本工具自研账密（账号与口令经 RSA 加密传输）");
    m_docsAuthLocal->setChecked(true);
    m_docsAuthLocal->setToolTip("账号存在服务端配置里（口令只存 SHA-512 crypt 哈希）；"
                                "登录时浏览器用服务端公钥把账号与口令做 RSA 加密后再 POST，"
                                "明文 HTTP 上抓不到明文口令。");
    m_docsAuthSystem = new QRadioButton("跟随系统账密（验 /etc/shadow 里的 SHA-512 crypt）");
    m_docsAuthSystem->setEnabled(false);
    m_docsAuthSystem->setToolTip("未实现。算法在 nasrs 里已经对着 openssl 验过，"
                                 "登录链路还没接。这一项点了不会生效，所以是灰的。");
    docsv->addWidget(m_docsAuthLocal);
    docsv->addWidget(m_docsAuthSystem);
    auto *dAuthRow = new QHBoxLayout();
    dAuthRow->addWidget(new QLabel("账号"));
    m_docsUser = new QLineEdit();
    m_docsUser->setPlaceholderText("登录用户名（必填，不能有冒号）");
    dAuthRow->addWidget(m_docsUser, 1);
    dAuthRow->addWidget(new QLabel("口令"));
    m_docsPass = new QLineEdit();
    m_docsPass->setEchoMode(QLineEdit::Password);
    m_docsPass->setPlaceholderText("登录口令（不落盘，只存哈希）");
    dAuthRow->addWidget(m_docsPass, 1);
    docsv->addLayout(dAuthRow);
    m_docsAuthNote = new QLabel();
    m_docsAuthNote->setWordWrap(true);
    m_docsAuthNote->setTextFormat(Qt::RichText);
    m_docsAuthNote->setProperty("role", "note");
    docsv->addWidget(m_docsAuthNote);
    auto *dMeta = new QHBoxLayout();
    m_docsStatus = new QLabel("尚未安装。安装会写一个 systemd 单元并启动它。");
    m_docsStatus->setWordWrap(true);
    m_docsStatus->setProperty("role", "mute");
    m_docsPill = new QLabel("未安装");
    m_docsPill->setProperty("role", "pill");
    dMeta->addWidget(m_docsStatus, 1);
    dMeta->addSpacing(8);
    dMeta->addWidget(m_docsPill);
    docsv->addLayout(dMeta);
    m_docsSysd = new QLabel("正在读 systemd 版本…");
    m_docsSysd->setWordWrap(true);
    m_docsSysd->setTextFormat(Qt::RichText);
    m_docsSysd->setProperty("role", "mute");
    docsv->addWidget(m_docsSysd);
    m_docsFw = new QLabel("正在探测本机防火墙…");
    m_docsFw->setWordWrap(true);
    m_docsFw->setTextFormat(Qt::RichText);
    m_docsFw->setProperty("role", "mute");
    docsv->addWidget(m_docsFw);
    auto *dBtn = new QHBoxLayout();
    m_docsInstallBtn = new QPushButton("安装并启动");
    m_docsInstallBtn->setToolTip("写配置与单元、daemon-reload、enable --now、is-active。"
                                 "一次授权，按序执行，任何一步失败就停。");
    m_docsStopBtn = new QPushButton("停止");
    m_docsStopBtn->setToolTip("只停服务。单元与配置留着，重开不用重装。");
    m_docsRemoveBtn = new QPushButton("拆除");
    m_docsRemoveBtn->setToolTip("禁用并停止 + 删单元 + 删配置 + daemon-reload。不碰共享目录里的文件。");
    m_docsOpenBtn = new QPushButton("打开网页");
    m_docsOpenBtn->setToolTip("用本机浏览器打开这一格填的端口。地址在局域网里同样能用。");
    dBtn->addWidget(m_docsInstallBtn);
    dBtn->addWidget(m_docsStopBtn);
    dBtn->addWidget(m_docsRemoveBtn);
    dBtn->addWidget(m_docsOpenBtn);
    dBtn->addStretch(1);
    docsv->addLayout(dBtn);
    connect(m_docsInstallBtn, &QPushButton::clicked, this, &NasPage::onDocsInstallClicked);
    connect(m_docsStopBtn, &QPushButton::clicked, this, &NasPage::onDocsStopClicked);
    connect(m_docsRemoveBtn, &QPushButton::clicked, this, &NasPage::onDocsRemoveClicked);
    connect(m_docsOpenBtn, &QPushButton::clicked, this, &NasPage::onDocsOpenClicked);
    // 这一格要真的摆进布局。只建 QGroupBox 和它的内部布局、不 addWidget， 它就是一个没有父的顶层控件 —— 页面上根本不存在，而代码看起来"写完了"。
    v->addWidget(docs);
    auto *tv = new QGroupBox("电视墙 · 影视库只读索引");
    auto *tvv = new QVBoxLayout(tv);
    auto *desc = new QLabel(
        "扫描所选分区的挂载点，列出影视文件：按文件名推断标题/年份/季集，"
        "有 nfo 时读 nfo 里的真实元数据。只读，不重命名、不删除、不移动任何文件。");
    desc->setWordWrap(true);
    desc->setProperty("role", "mute");
    tvv->addWidget(desc);
    auto *meta = new QHBoxLayout();
    m_tvRoot = new QLabel("（未选分区，先在上方点选）");
    m_tvRoot->setProperty("role", "mute");
    m_tvCount = new QLabel("已索引 0 项");
    m_tvCount->setProperty("role", "mute");
    m_tvPill = new QLabel("未索引");
    m_tvPill->setProperty("role", "pill");
    meta->addWidget(m_tvRoot, 1);
    meta->addWidget(m_tvCount);
    meta->addSpacing(8);
    meta->addWidget(m_tvPill);
    tvv->addLayout(meta);
    m_tvDeps = new QLabel();
    m_tvDeps->setWordWrap(true);
    m_tvDeps->setTextFormat(Qt::RichText);
    m_tvDeps->setTextFormat(Qt::RichText);
    tvv->addWidget(m_tvDeps);
    m_tvTable = new QTableWidget(0, 4);
    m_tvTable->setHorizontalHeaderLabels({"标题 / 年份", "季集", "元数据来源", "文件名"});
    m_tvTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_tvTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_tvTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_tvTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_tvTable->verticalHeader()->setVisible(false);
    m_tvTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tvTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    // 不设固定高度：给 stretch 让它吸收富余空间，这样扩展页的整体高度 会随窗口收缩，导出页那边同高的空白也就跟着变小。
    m_tvTable->setMinimumHeight(120);
    tvv->addWidget(m_tvTable, 1);
    m_tvNote = new QLabel();
    m_tvNote->setWordWrap(true);
    m_tvNote->setTextFormat(Qt::RichText);
    m_tvNote->setProperty("role", "note");
    m_tvNote->setText(
        "尚未扫描。扫描只读文件内容与文件名，不写入任何位置。");
    tvv->addWidget(m_tvNote);
    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    m_tvScan = new QPushButton("扫描所选分区");
    m_tvScan->setToolTip("遍历所选分区挂载点下的影视文件。只读。");
    btnRow->addWidget(m_tvScan);
    tvv->addLayout(btnRow);
    connect(m_tvScan, &QPushButton::clicked, this, &NasPage::onTvScanClicked);
    v->addWidget(tv);
    auto *jf = new QGroupBox("接外部媒体服务（Jellyfin）");
    auto *jfv = new QVBoxLayout(jf);
    auto *jfd = new QLabel(
        "本工具不实现 Jellyfin 的 REST API —— 那套协议由 Jellyfin 自己实现，"
        "自研等于重写一个媒体服务器。这里做控制面：装、起停、开机自启、把建库该填的"
        "路径算出来给人看。首次初始化和建库在 Jellyfin 自己的界面里做（点下面的"
        "「打开 Jellyfin 界面」）：那要收你的 Jellyfin 密码，本工具不收远端密码。");
    jfd->setWordWrap(true);
    jfd->setProperty("role", "mute");
    jfv->addWidget(jfd);
    auto *jfMeta = new QHBoxLayout();
    m_jfPill = new QLabel("检查中…");
    m_jfPill->setProperty("role", "pill-warn");
    m_jfStatus = new QLabel();
    m_jfStatus->setWordWrap(true);
    m_jfStatus->setProperty("role", "mute");
    jfMeta->addWidget(m_jfPill);
    jfMeta->addWidget(m_jfStatus, 1);
    jfv->addLayout(jfMeta);
    m_jfPath = new QLabel();
    m_jfPath->setTextFormat(Qt::RichText);
    m_jfPath->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_jfPath->setWordWrap(true);
    m_jfPath->setProperty("role", "code");
    jfv->addWidget(m_jfPath);
    m_jfDirs = new QLabel();
    m_jfDirs->setWordWrap(true);
    m_jfDirs->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_jfDirs->setProperty("role", "mute");
    jfv->addWidget(m_jfDirs);
    auto *jfBtns = new QHBoxLayout();
    jfBtns->addStretch(1);
    m_jfInstallBtn = new QPushButton("安装 Jellyfin（官方 tarball + ffmpeg，一次授权）");
    m_jfInstallBtn->setToolTip("官方 tarball 是唯一各家发行版都能落地的安装路径（本机实测："
                               "openEuler 源里没有这个包，官方 dnf 仓库已撤）。"
                               "一次授权，全程输出在页底日志框里。装完自动起 + 开机自启。");
    jfBtns->addWidget(m_jfInstallBtn);
    connect(m_jfInstallBtn, &QPushButton::clicked, this, &NasPage::onJellyfinInstallClicked);
    m_jfStartStopBtn = new QPushButton("启动 Jellyfin");
    m_jfStartStopBtn->setToolTip("systemctl start/stop jellyfin.service。只动服务，不装东西。");
    jfBtns->addWidget(m_jfStartStopBtn);
    connect(m_jfStartStopBtn, &QPushButton::clicked, this, &NasPage::onJellyfinStartStopClicked);
    m_jfOpenBtn = new QPushButton("打开 Jellyfin 界面");
    m_jfOpenBtn->setToolTip("http://127.0.0.1:8096 。首次使用在这里跑它自己的初始化向导。");
    jfBtns->addWidget(m_jfOpenBtn);
    connect(m_jfOpenBtn, &QPushButton::clicked, this, &NasPage::onJellyfinOpenClicked);
    m_jfCheckBtn = new QPushButton("检查 jellyfin 能不能读上面那个路径");
    m_jfCheckBtn->setToolTip("以 jellyfin 自己的身份问内核读不读得到（只读，不改任何东西）。"
                             "目录是 660 而 jellyfin 不在那个组时，只看属主是看不出问题的。");
    jfBtns->addWidget(m_jfCheckBtn);
    connect(m_jfCheckBtn, &QPushButton::clicked, this, &NasPage::onJellyfinCheckClicked);
    m_jfFwBtn = new QPushButton("放开 8096/tcp（本机防火墙）");
    m_jfFwBtn->setToolTip("按本机真有的防火墙工具加一条规则：firewalld 加区域配置并 reload，"
                           "ufw 加规则，iptables 加规则并保存到本机认的持久文件。"
                           "只加这一条端口，不整表重置。");
    jfBtns->addWidget(m_jfFwBtn);
    connect(m_jfFwBtn, &QPushButton::clicked, this, &NasPage::onJellyfinFirewallClicked);
    jfv->addLayout(jfBtns);
    auto *jfnote = new QLabel(
        "Jellyfin 以系统用户 <b>jellyfin</b> 的身份跑，媒体目录要让它读得到。"
        "本工具不会自动改你文件的属主或权限 —— 那影响的不止 Jellyfin 一家。"
        "读不到时这一格会点名目录与它的属主/权限，给你改法的建议。");
    jfnote->setWordWrap(true);
    jfnote->setTextFormat(Qt::RichText);
    jfnote->setProperty("role", "note");
    jfv->addWidget(jfnote);
    v->addWidget(jf);
    v->addStretch(1);
    refreshTvDeps();
    refreshJellyfinBox();
    // 起页面时读一次真状态（不缓存），并填一次共享根候选。这两条放在最后： 徽标与状态行这时已经建好，读到的东西才有落点。
    fillDocsCombo();
    readSystemdVersion();
    readFirewallEnv();
    refreshDocsStatus();
    auto *scroll = new QScrollArea();
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(w);
    scroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    return scroll;
}
// 依赖自检。写死成实测结论前先探测一遍，避免哪天装了还在喊缺。
void NasPage::refreshTvDeps()
{
    struct Row { const char *name; bool has; const char *why; };
    const auto have = [](const char *exe) {
        return !QStandardPaths::findExecutable(QString::fromLatin1(exe)).isEmpty();
    };
    const QList<Row> rows = {
        { "ffmpeg",  have("ffmpeg"),  "缩略图/时长" },
        { "ffprobe", have("ffprobe"), "容器与流信息" },
        { "TMDB",    false, "在线刮削（本机实测不可达）" },
        { "omdb key", false, "实测返回 No API key provided" },
    };
    QString html = "<span style=\"color:" + Theme::textMute().name() + "\">依赖：</span>";
    for (const Row &r : rows) {
        const QString col = r.has ? Theme::ok().name() : Theme::bad().name();
        html += "<span style=\"color:" + col + "\"> " +
                (r.has ? QString("✓ ") : QString("✗ ")) +
                QString::fromLatin1(r.name) +
                " <span style=\"color:" + Theme::textMute().name() + "\">· " +
                QString::fromUtf8(r.why) + "</span></span>";
    }
    m_tvDeps->setText(html);
    syncTabHeight();
}
void NasPage::onTvScanClicked()
{
    const QVector<QString> members = m_board->members();
    if (members.isEmpty()) {
        setStatus("先在上方点选一个分区，电视墙才知道扫哪里");
        return;
    }
    QStringList roots;
    for (const QString &dev : members) {
        for (const NasBoardWidget::Disk &d : m_disks) {
            if (d.device == dev && !d.mountpoint.isEmpty() && d.mountpoint != "/")
                roots << d.mountpoint;
        }
    }
    if (roots.isEmpty()) {
        setStatus("所选分区没有挂载点，无法扫描");
        return;
    }
    m_tvRoot->setText(roots.join("、"));
    m_tvPill->setText("扫描中…");
    m_tvPill->setProperty("role", "pill-warn");
    QApplication::processEvents();
    struct Row { QString title, se, src, file, size; };
    QList<Row> rows;
    QHash<QString, int> dirCounts;
    qint64 visited = 0;
    bool truncatedWalk = false;
    bool truncatedRows = false;
    constexpr qint64 kMaxVisit = 60000;
    for (const QString &rootDir : roots) {
        QDirIterator it(rootDir, QDir::Files,
                        QDirIterator::Subdirectories | QDirIterator::FollowSymlinks);
        while (it.hasNext()) {
            const QString path = it.next();
            if (++visited > kMaxVisit) { truncatedWalk = true; break; }
            const QFileInfo fi(path);
            const qint64 sz = fi.size();
            if (!Nas::isVideoFile(path, sz)) continue;
            Nas::NameGuess g = Nas::guessFromFileName(fi.fileName());
            QString nfoPath = fi.absolutePath() + "/" + fi.completeBaseName() + ".nfo";
            QFile nf(nfoPath);
            Nas::NfoInfo n;
            if (nf.open(QIODevice::ReadOnly | QIODevice::Text))
            {
                if (nf.size() <= (1 << 20))
                    n = Nas::parseNfo(QString::fromUtf8(nf.readAll()));
            }
            Row r;
            if (n.ok) {
                r.title = n.title;
                if (n.year) r.title += QString(" (%1)").arg(n.year);
                r.se = (n.season || n.episode)
                     ? QString("S%1E%2").arg(n.season, 2, 10, QChar('0'))
                                        .arg(n.episode, 2, 10, QChar('0'))
                     : QString("—");
                r.src = "本地 nfo";
            } else {
                r.title = g.title.isEmpty() ? QString("（无法从文件名判断）") : g.title;
                if (g.year) r.title += QString(" (%1)").arg(g.year);
                r.se = (g.season || g.episode)
                     ? QString("S%1E%2").arg(g.season, 2, 10, QChar('0'))
                                        .arg(g.episode, 2, 10, QChar('0'))
                     : QString("—");
                r.src = g.title.isEmpty() ? "未识别" : "文件名推断";
            }
            r.file = fi.fileName() + " · " + Nas::humanSize(sz);
            rows << r;
            dirCounts[fi.absolutePath()]++;
            if (rows.size() >= 400) { truncatedRows = true; break; }
        }
    }
    m_tvDirs.clear();
    QList<QPair<QString, int>> ds;
    for (auto it = dirCounts.constBegin(); it != dirCounts.constEnd(); ++it)
        ds << qMakePair(it.key(), it.value());
    std::sort(ds.begin(), ds.end(), [](const QPair<QString, int> &a, const QPair<QString, int> &b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });
    for (const auto &d : ds) m_tvDirs << d.first;
    m_tvTable->setRowCount(rows.size());
    for (int i = 0; i < rows.size(); ++i) {
        m_tvTable->setItem(i, 0, new QTableWidgetItem(rows[i].title));
        m_tvTable->setItem(i, 1, new QTableWidgetItem(rows[i].se));
        m_tvTable->setItem(i, 2, new QTableWidgetItem(rows[i].src));
        m_tvTable->setItem(i, 3, new QTableWidgetItem(rows[i].file));
    }
    m_tvCount->setText(QString("已索引 %1 项").arg(rows.size()));
    m_tvScanned = true;
    m_tvPill->setText(rows.isEmpty() ? "无影视文件" : "已索引");
    m_tvPill->setProperty("role", rows.isEmpty() ? "pill" : "pill-ok");
    // 未验证的部分写明白。这条说明的价值在于防止"看起来像刮削好了"。
    m_tvNote->setText(
        "标 <b>文件名推断</b> 的条目未经任何在线校验：本机 TMDB 不可达、"
        "omdb 需要 API key。标题与年份可能与实际不符；季集判断不了时显示 "
        "<b>—</b>，不编造。若装了 ffmpeg，可补缩略图与时长 —— 当前未接。");
    if (rows.isEmpty() && !truncatedWalk && !truncatedRows) {
        m_tvNote->setText(QString::fromUtf8(
            "所选分区下没有找到影视文件。若影视放在别的目录，"
            "把那个目录所在的分区选上再扫。"));
        setStatus(QString::fromUtf8(
            "电视墙：所选分区下没有影视文件（只读，未改动任何文件）"));
    } else if (truncatedWalk || truncatedRows) {
        QString why = truncatedWalk
            ? QString("已遍历 %1 个条目后停止（上限 %2），结果不完整").arg(visited).arg(kMaxVisit)
            : QString("结果已达 %1 条上限，可能还有更多未列出").arg(rows.size());
        m_tvPill->setText("结果不完整");
        m_tvPill->setProperty("role", "pill-warn");
        m_tvNote->setText(m_tvNote->text() + "<br><b>" + why + "</b>");
        setStatus("电视墙扫描被上限打断：" + why);
    } else {
        setStatus(QString("电视墙扫描完成：%1 项（只读，未改动任何文件）").arg(rows.size()));
    }
    syncTabHeight();
}
// Jellyfin（影视那格）：装、起停、把建库路径交出去。
// 与 PortalPage::browserExecutable() 同一份候选表，同一理由：起浏览器时不经过 mime 数据库（那条在没配置过的机器上会静默失败）。
QString NasPage::browserExe() const
{
    static const char *cands[] = {
        "firefox", "firefox-esr", "chromium", "chromium-browser", "google-chrome",
        "microsoft-edge", "epiphany", "falkon", "qutebrowser"
    };
    for (const char *c : cands) {
        const QString p = QStandardPaths::findExecutable(QString::fromLatin1(c));
        if (!p.isEmpty()) return p;
    }
    return QString();
}
// 建库要填的路径：由程序从挂载表算，**不是输入框**。给输入框就等于允许把库根 写成 / 或某个挂载点本身。
QString NasPage::jellyfinMediaPath() const
{
    QString base = m_adoptedMount;
    if (base.isEmpty()) {
        const QVector<QString> mem = m_board->members();
        for (const QString &dev : mem) {
            for (const NasBoardWidget::Disk &d : m_disks) {
                if (d.device == dev && !d.mountpoint.isEmpty()) { base = d.mountpoint; break; }
            }
            if (!base.isEmpty()) break;
        }
    }
    if (base.isEmpty()) {
        qint64 best = 0;
        for (const NasBoardWidget::Disk &d : m_disks) {
            if (d.mountpoint.isEmpty() || d.systemDisk) continue;
            if (m_sysMounts.contains(d.mountpoint)) continue;
            if (d.bytes > best) { best = d.bytes; base = d.mountpoint; }
        }
    }
    if (base.isEmpty()) return QString();
    return NasController::mediaDirFor(base);
}
// 这一格重画的唯一入口。徽标只说"整不整体"，缺的每一项在状态行里点名 —— "已装"三个字盖住"缺 web"这种状态，是这一格最难查的那种坑（服务起得来、界面空白）。
void NasPage::refreshJellyfinBox()
{
    if (!m_jfPill) return;
    const NasController::Env &e = m_env;
    const bool busy = (m_installProc && m_installProc->state() != QProcess::NotRunning);
    const bool jfBusy = busy && m_installKind == InstallKind::Jellyfin;
    if (jfBusy) {
        m_jfPill->setText(QString::fromUtf8("安装中…"));
        ::setRole(m_jfPill, "pill-warn");
    } else if (!e.jellyfinBinary.isEmpty() && e.jellyfinActive) {
        m_jfPill->setText(e.jellyfinPort
                          ? QString::fromUtf8("在跑 · 8096 在被服务")
                          : QString::fromUtf8("在跑 · 8096 没在监听"));
        ::setRole(m_jfPill, e.jellyfinPort ? "pill-ok" : "pill-warn");
    } else if (!e.jellyfinBinary.isEmpty()) {
        m_jfPill->setText(QString::fromUtf8("已装 · 没在跑"));
        ::setRole(m_jfPill, "pill-warn");
    } else {
        m_jfPill->setText(QString::fromUtf8("未安装"));
        ::setRole(m_jfPill, "pill");
    }
    QStringList parts;
    if (jfBusy) {
        parts << QString::fromUtf8("下载 88 MB + 解包 + 装 ffmpeg，一到两分钟。"
                                   "过程在页底日志框里，装完自动起 + 开机自启。");
    } else if (e.jellyfinBinary.isEmpty()) {
        parts << QString::fromUtf8("未安装。装它要 ffmpeg / curl / xz 三样，一次授权，"
                                   "输出在页底日志框。装完自动起服务并设开机自启。");
    } else {
        parts << QString::fromUtf8("可执行文件：%1").arg(e.jellyfinBinary);
        parts << (e.jellyfinWeb ? QString::fromUtf8("网页客户端在")
                                : QString::fromUtf8("缺网页客户端（服务起得来、界面是空的）"));
        parts << (e.jellyfinUnit.isEmpty()
                      ? QString::fromUtf8("没有 jellyfin.service 单元（起停没有对象）")
                      : QString::fromUtf8("单元 %1%2").arg(e.jellyfinUnit,
                            e.jellyfinActive ? QString::fromUtf8("（active）")
                                             : QString::fromUtf8("（inactive）")));
        parts << QString::fromUtf8(e.jellyfinPort
                      ? "8096 在被服务（本机 curl 得通）"
                      : "8096 没在监听（连不上。看 journalctl -u jellyfin）");
        parts << (e.ffmpeg ? QString::fromUtf8("ffmpeg 在（转码/缩略图/探测）")
                            : QString::fromUtf8("缺 ffmpeg（转码/缩略图/探测会报错。"
                                                "页顶「一键安装依赖」能装）"));
        parts << (e.jellyfinVer.isEmpty()
                      ? QString::fromUtf8("版本未记录（不是本工具装的，不猜）")
                      : QString::fromUtf8("本工具装的版本：%1").arg(e.jellyfinVer));
    }
    m_jfStatus->setText(parts.join(QString::fromUtf8("；")));
    const QString media = jellyfinMediaPath();
    m_jfPath->setText(media.isEmpty()
        ? QString::fromUtf8("<b>没有可建议的媒体库路径</b>：本机没有已挂载的非系统分区。"
                            "先挂载一块数据盘（页面上那一排盘位），这一行才会给出路径。")
        : QString::fromUtf8("Jellyfin 建库要填的路径：<b>%1</b>"
                            "（从挂载表算。已存在的目录只建不删，不动里面任何东西。）")
              .arg(media.toHtmlEscaped()));
    if (m_tvDirs.isEmpty())
        m_jfDirs->setText(QString::fromUtf8("（还没扫过影视文件。上面「扫描影视文件」扫完，"
                                            "这里会列出文件最多的几个目录，建库就从里面挑。）"));
    else {
        QStringList show;
        for (int i = 0; i < m_tvDirs.size() && i < 5; ++i) show << m_tvDirs[i];
        m_jfDirs->setText(QString::fromUtf8("扫到的影视目录（按上一次扫描的文件数排序，前 %1 条）：\n%2")
                          .arg(qMin(5, int(m_tvDirs.size())))
                          .arg(show.join("\n")));
    }
    if (m_jfInstallBtn) {
        m_jfInstallBtn->setVisible(e.jellyfinBinary.isEmpty());
        m_jfInstallBtn->setEnabled(!busy);
    }
    if (m_jfStartStopBtn) {
        m_jfStartStopBtn->setVisible(!e.jellyfinUnit.isEmpty());
        m_jfStartStopBtn->setText(e.jellyfinActive
                                   ? QString::fromUtf8("停止 Jellyfin")
                                   : QString::fromUtf8("启动 Jellyfin"));
        m_jfStartStopBtn->setEnabled(!busy);
    }
    if (m_jfOpenBtn) m_jfOpenBtn->setVisible(e.jellyfinActive);
    if (m_jfCheckBtn) m_jfCheckBtn->setVisible(!e.jellyfinBinary.isEmpty());
}
// 安装。走页顶通栏那条共用的安装流（同一条 QProcess、同一个日志框、同一套密码 重来规则），所以这里只负责：守卫 → 算计划 → 确认 → 把计划交给那条流。
void NasPage::onJellyfinInstallClicked()
{
    if (m_installProc && m_installProc->state() != QProcess::NotRunning) {
        setStatus("已经有一安装在跑（页底日志看得到过程）。等它结束再点这个按钮。", true);
        return;
    }
    // 确认框里说"缺 ffmpeg"必须照刚探到的状态，不能照上次刷新时的缓存： 用户在页顶装完 ffmpeg 再来装 Jellyfin，缓存会说谎。
    refresh();
    const QString media = jellyfinMediaPath();
    if (media.isEmpty()) {
        setStatus("没有可建议的媒体库目录（本机没有已挂载的非系统分区）。"
                  "先挂载一块数据盘，再装 Jellyfin。", true);
        return;
    }
    const NasController::InstallPlan plan = m_ctl.planJellyfinInstall(m_env, media);
    if (!plan.valid()) {
        setStatus("这一轮没有生成安装计划（计划里没有可执行的脚本）。", true);
        return;
    }
    QString text = QString::fromUtf8("安装 Jellyfin。会改动系统，一次授权，过程在页底日志框。\n\n");
    for (const QString &r : plan.rows)
        text += "  · " + r + "\n";
    text += QString::fromUtf8("\n会执行的命令（set -e：任一条失败就停）：\n");
    for (const QString &c : plan.commands)
        text += "  # " + c + "\n";
    if (!plan.blocked.isEmpty())
        text += QString::fromUtf8("\n这几项这一轮做不了：\n  · ")
                + plan.blocked.join("\n  · ") + "\n";
    text += QString::fromUtf8("\n**首次初始化和建库不在这里做**：装完点「打开 Jellyfin 界面」，"
            "在它自己的向导里建管理员、建库（那要收你的 Jellyfin 密码，本工具不收）。\n"
            "媒体库路径用上面那一行；建库前先点「检查 jellyfin 能不能读」。");
    if (QMessageBox::question(this, "安装 Jellyfin", text,
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes) {
        setStatus("已取消，什么都没装", false);
        return;
    }
    m_installPlan = plan;
    m_installKind = InstallKind::Jellyfin;
    m_installAttempts = 0;
    askInstallPassword();
}
// 起停。只有一条 systemctl，走 Step 队列（一次提权），不进安装流：这一条不装东西。
void NasPage::onJellyfinStartStopClicked()
{
    if (m_installProc && m_installProc->state() != QProcess::NotRunning) {
        setStatus("已经有一安装在跑（页底日志看得到过程）。等它结束再点这个按钮。", true);
        return;
    }
    const bool start = !m_env.jellyfinActive;
    const QVector<NasController::Step> steps =
        confirmSteps(m_ctl.planJellyfinService(start ? "start" : "stop", m_env),
                     start ? QString::fromUtf8("启动 Jellyfin")
                           : QString::fromUtf8("停止 Jellyfin"));
    if (steps.isEmpty()) return;
    m_pendingRun = start ? RunKind::JellyfinStart : RunKind::JellyfinStop;
    m_jfStartStopBtn->setEnabled(false);
    m_jfPill->setText(start ? QString::fromUtf8("启动中…") : QString::fromUtf8("停止中…"));
    ::setRole(m_jfPill, "pill-warn");
    runPrivPlan(steps, privLabel(steps));
}
// 打开 Jellyfin 自己的界面。首次初始化就在这一格里跑（建管理员、建库）。
void NasPage::onJellyfinOpenClicked()
{
    openLocalUrl(NasController::jellyfinLocalUrl(),
                 QString::fromUtf8("第一次用要在里面跑初始化向导（建管理员、建库）。"));
}
// 打开本机服务。这一份被 Jellyfin 与网页文档共用：两条路的"打不开"必须说同一套话。
void NasPage::openLocalUrl(const QString &url, const QString &successNote)
{
    const QString browser = browserExe();
    if (!browser.isEmpty() && QProcess::startDetached(browser, { url })) {
        setStatus(QString::fromUtf8("已用 %1 打开：%2。%3")
                      .arg(QFileInfo(browser).fileName(), url, successNote), false);
        return;
    }
    const QString launcher = QStandardPaths::findExecutable("xdg-open");
    if (!launcher.isEmpty()) {
        auto *p = new QProcess(this);
        p->setProcessChannelMode(QProcess::MergedChannels);
        connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, p, url](int code, QProcess::ExitStatus status) {
                    const QString out = QString::fromUtf8(p->readAll()).trimmed();
                    if (code == 0 && status == QProcess::NormalExit)
                        setStatus(QString::fromUtf8("已交给 xdg-open：%1").arg(url), false);
                    else
                        QMessageBox::warning(this, QString::fromUtf8("打不开"),
                            QString::fromUtf8("xdg-open 没有成功（退出码 %1）。\n\n%2\n\n地址是：%3\n"
                                              "把地址粘到你自己电脑的浏览器里也一样能用。")
                                .arg(code)
                                .arg(out.isEmpty() ? QString::fromUtf8("（它没有输出任何东西）") : out, url));
                    p->deleteLater();
                });
        p->start(launcher, { url });
        setStatus(QString::fromUtf8("正在用 xdg-open 打开：%1").arg(url));
        return;
    }
    QMessageBox::warning(this, QString::fromUtf8("这台机器没有浏览器"),
        QString::fromUtf8("本机找不到浏览器，也没有 xdg-open。地址是 %1，"
                          "粘到你自己电脑的浏览器里就能用（局域网里同一个地址换成 本机IP:端口）。")
            .arg(url));
}
// ── 网页版文档管理：下拉数据源 / 状态 / 安装 / 停止 / 拆除 / 打开 ───── 这一格守的一条：共享根**只能**是 /mnt 下的挂载点。
void NasPage::fillDocsCombo()
{
    QStringList mps;
    for (const NasBoardWidget::Disk &d : m_disks)
        if (!d.mountpoint.isEmpty()) mps << Container::hostViewPath(d.mountpoint);
    const QStringList cands = Nas::docsRootCandidates(mps);
    const QString keep = m_docsRoot->currentData().toString();
    m_docsRoot->blockSignals(true);
    m_docsRoot->clear();
    for (const QString &c : cands)
        m_docsRoot->addItem(c, c);
    if (!keep.isEmpty()) {
        const int k = m_docsRoot->findData(keep);
        if (k >= 0) m_docsRoot->setCurrentIndex(k);
    }
    m_docsRoot->blockSignals(false);
    if (cands.isEmpty() && m_docsStatus)
        m_docsStatus->setText("没有 /mnt 下的挂载点可选。先在「文件挂载」页挂载一个分区 —— "
                              "这一格的下拉只有 /mnt 下的挂载点（/mnt 本身不能当共享根）。");
}
// 服务状态：问 systemd，不缓存。缓存的状态在用户自己 systemctl 之后就是假话。
void NasPage::refreshDocsStatus()
{
    auto *p = new QProcess(this);
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, p](int code, QProcess::ExitStatus status) {
                const QString out = QString::fromUtf8(p->readAllStandardOutput()).trimmed();
                p->deleteLater();
                if (status != QProcess::NormalExit) {
                    m_docsPill->setText("读不到");
                    setRole(m_docsPill, "pill-warn");
                    m_docsStatus->setText("systemctl 没有答话（授权被拒？没有 systemd？）。"
                                          "这一格不猜服务状态。");
                    return;
                }
                QString load, active, frag;
                for (const QString &l : out.split(QChar('\n'))) {
                    const QString t = l.trimmed();
                    if (t.startsWith("LoadState="))     load = t.mid(10);
                    if (t.startsWith("ActiveState="))   active = t.mid(12);
                    if (t.startsWith("FragmentPath="))  frag = t.mid(13);
                }
                if (load == QLatin1String("not-found")) {
                    m_docsPill->setText("未安装");
                    setRole(m_docsPill, "pill");
                } else if (active == QLatin1String("active")) {
                    m_docsPill->setText("运行中");
                    setRole(m_docsPill, "pill-ok");
                } else if (active == QLatin1String("inactive")) {
                    m_docsPill->setText("已停止（单元还在）");
                    setRole(m_docsPill, "pill-warn");
                } else {
                    // activating / failed / 读不出的一律原样写出来，不套进上面三种。
                    m_docsPill->setText("状态：" + (active.isEmpty() ? "读不到" : active));
                    setRole(m_docsPill, "pill-warn");
                }
                QFile f(QString::fromUtf8(Nas::kDocsConfigPath));
                const bool readable = f.open(QIODevice::ReadOnly | QIODevice::Text);
                m_docsConfigPort = 0;
                if (readable) {
                    const QString cfg = QString::fromUtf8(f.readAll());
                    f.close();
                    QString real, pr, au;
                    for (const QString &l : cfg.split(QChar('\n'))) {
                        const QString t = l.trimmed();
                        if (t.startsWith("root =")) real = t.mid(6).trimmed();
                        if (t.startsWith("port =")) pr = t.mid(6).trimmed();
                        if (t.startsWith("auth =")) au = t.mid(6).trimmed();
                    }
                    m_docsConfigPort = pr.toInt();
                    m_docsStatus->setText(QString("配置里实际生效的：共享根 %1，端口 %2，认证 %3。"
                                                  "这一份是从 %4 读出来的，不是从界面填的值推的。")
                                              .arg(real).arg(pr)
                                              .arg(au).arg(QString::fromUtf8(Nas::kDocsConfigPath)));
                    if (au == QLatin1String("none")) {
                        m_docsAuthNote->setText(
                            "<b>当前配置是旧的不认证模式（auth = none）。</b>同网段里知道这个端口的人"
                            "就能读写共享目录。<br>这一页已经没有「不认证」这一档：重新安装一次就会"
                            "换成自研账密（账号与口令经 RSA 加密传输）。");
                    } else if (au == QLatin1String("local")) {
                        m_docsAuthNote->setText(
                            "<b>当前配置是自研账密（auth = local）。</b>未登录只能看到登录页；"
                            "账号与口令经 RSA 加密后传输，配置里只存 SHA-512 crypt 哈希。"
                            "要加/改账号：重新安装并填新账号口令。");
                    } else {
                        m_docsAuthNote->setText(
                            QString("配置写的认证模式是 %1。<b>本服务只实现 local</b>，"
                                    "其余值服务起时会如实打印「未实现，按 none 跑」，"
                                    "等于没有认证 —— 重新安装一次把它改回 local。").arg(au));
                    }
                } else {
                    const QString root = m_docsRoot->currentData().toString();
                    m_docsStatus->setText(QString("这一格现在填的：共享根 %1，端口 %2。配置文件 %3 是 "
                                                  "0640（root 组），普通用户读不到 —— 实际生效的根与端口"
                                                  "这里读不到，我不编。")
                                              .arg(root).arg(m_docsPort->value())
                                              .arg(QString::fromUtf8(Nas::kDocsConfigPath)));
                    m_docsAuthNote->setText(
                        "<b>这一页只有自研账密（auth = local）</b>：账号与口令经 RSA 加密传输，"
                        "配置里只存 SHA-512 crypt 哈希。「跟随系统账密」还没接，是灰的。");
                }
            });
    // 一次 show 拿齐三个属性。
    p->start("systemctl", { "show", QString::fromUtf8(Nas::kDocsUnitName),
                            "-p", "LoadState", "-p", "ActiveState", "-p", "FragmentPath" });
}
// 读这台机器真跑着的 systemd 版本。非提权命令（systemd-analyze --version 普通用户 就能跑），失败就说读不到，不猜一个版本号。
void NasPage::readSystemdVersion()
{
    auto *p = new QProcess(this);
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, p](int code, QProcess::ExitStatus status) {
                const QString out = QString::fromUtf8(p->readAllStandardOutput());
                p->deleteLater();
                m_docsSystemdVersion = Nas::parseSystemdVersion(out);
                if (m_docsSystemdVersion >= 240)
                    m_docsSysd->setText(QString("systemd 版本 %1（本机读出）。单元里的沙盒："
                                                "系统目录只读 + <b>只放开共享目录那一支</b>。")
                                            .arg(m_docsSystemdVersion));
                else if (m_docsSystemdVersion > 0)
                    m_docsSysd->setText(QString("systemd 版本 %1（本机读出）。"
                                                "<b>ReadWritePaths 是 240 才有的</b> —— "
                                                "strict 配上它才会把共享目录留成可写，"
                                                "这一版没有，所以退成 ProtectSystem=yes"
                                                "（只锁 /usr /boot /efi）。少一道防护，"
                                                "比服务起得来、上传悄悄失败好。")
                                            .arg(m_docsSystemdVersion));
                else
                    m_docsSysd->setText("读不到 systemd 版本（systemd-analyze 不在，或没答话）。"
                                        "<b>不猜版本</b>：单元退成 ProtectSystem=yes 那一套"
                                        "（只锁 /usr /boot /efi，共享目录仍可写）。");
            });
    p->start("systemd-analyze", { "--version" });
}
// 本机用哪套防火墙。
void NasPage::readFirewallEnv()
{
    const bool fwRunning = (QProcess::execute("systemctl",
                             { "is-active", "firewalld" }) == 0);
    const bool ufwPresent  = !QStandardPaths::findExecutable("ufw").isEmpty();
    const bool iptPresent  = !QStandardPaths::findExecutable("iptables").isEmpty();
    const bool sysconfig   = QFileInfo(QString::fromUtf8("/etc/sysconfig/iptables")).exists();
    const bool debianDir   = QFileInfo(QString::fromUtf8("/var/lib/iptables")).isDir();
    m_fwEnv = Nas::makeFirewallEnv(fwRunning, ufwPresent, iptPresent, sysconfig, debianDir);
    QString text;
    switch (m_fwEnv.kind) {
    case Nas::FirewallKind::Firewalld:
        text = "防火墙：firewalld 在跑（本机读出）。安装时顺带把这一格填的端口加进"
               "<b>区域配置并 --reload</b> —— 只 --permanent 不 reload，规则不进运行时："
               "界面说已放开而外部连不上、没有任何报错，就是这一条。重启后保持。";
        break;
    case Nas::FirewallKind::Ufw:
        text = "防火墙：ufw（firewalld 没在跑）。加一条规则，立即作用，重启后保持。";
        break;
    case Nas::FirewallKind::Iptables:
        text = m_fwEnv.persistPath.isEmpty()
            ? QString("防火墙：iptables（firewalld 没在跑、ufw 没装）。规则是<b>运行时的</b>，"
                      "而本机没有 iptables 认的持久化位置（/etc/sysconfig/iptables 与 "
                      "/var/lib/iptables 都不存在）—— <b>不承诺重启后保持</b>，"
                      "也不把规则写进没人读的文件。")
            : QString("防火墙：iptables（firewalld 没在跑、ufw 没装）。加规则并保存到 %1"
                      "（本机认的那个持久位置）。重启后保持。").arg(m_fwEnv.persistPath);
        break;
    case Nas::FirewallKind::None:
        text = "防火墙：本机没有防火墙工具（firewalld / ufw / iptables 都没找到）。"
               "端口本来就能连，<b>安装时不改防火墙</b>。";
        break;
    }
    if (m_fwEnv.kind != Nas::FirewallKind::Firewalld &&
        !QStandardPaths::findExecutable("firewall-cmd").isEmpty())
        text += QString(" 注：firewalld 装着<b>但没在跑</b> —— 给它加规则进的是区域配置，"
                        "运行时根本不拦，加与不加一样。所以这一格选的是上面那套。");
    m_docsFw->setText(text);
}
// 用引擎把口令算成 $6$ SHA-512 crypt 哈希。口令走子进程的 stdin（不进命令行参数，
// 进程表里看不到）；输出拿去写配置，配置里不存明文。
static QString docsHashPassword(const QString &password, QString *err)
{
    const QString bin = NasController::nasrsBinaryPath();
    if (bin.isEmpty()) { *err = "找不到 nasrs 引擎"; return QString(); }
    QProcess p;
    p.start(bin, { "docs", "hash" });
    if (!p.waitForStarted(5000)) { *err = "nasrs docs hash 起不来"; return QString(); }
    p.write(password.toUtf8());
    p.closeWriteChannel();
    if (!p.waitForFinished(15000)) { p.kill(); *err = "nasrs docs hash 超时"; return QString(); }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        *err = QString::fromUtf8(p.readAllStandardError()).trimmed();
        if (err->isEmpty()) *err = "nasrs docs hash 退出码非 0";
        return QString();
    }
    const QString h = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    if (!h.startsWith(QStringLiteral("$6$"))) {
        *err = "nasrs docs hash 没有给出 $6$ 哈希：" + h;
        return QString();
    }
    return h;
}
void NasPage::onDocsInstallClicked()
{
    const QString root = m_docsRoot->currentData().toString();
    const int port = m_docsPort->value();
    const QString rErr = Nas::validateDocsRoot(root);
    if (!rErr.isEmpty()) { setStatus("共享目录：" + rErr, true); return; }
    const QString pErr = Nas::validateDocsPort(port);
    if (!pErr.isEmpty()) { setStatus("端口：" + pErr, true); return; }
    if (!m_env.nasrsBinary) {
        setStatus("找不到 nasrs 引擎（本程序的自研引擎，镜像那页用它）。"
                  "这一格不能凭空起服务 —— 先把引擎装上。", true);
        return;
    }
    // 这一页只有自研账密：账号与口令是必填项，安装出来的配置永远是 auth = local。
    const QString auth = QStringLiteral("local");
    const QString user = m_docsUser->text().trimmed();
    const QString pass = m_docsPass->text();
    if (user.isEmpty()) { setStatus("账号不能为空。", true); return; }
    if (user.contains(':') || user.contains('\n') || user.contains('\r')) {
        setStatus("账号里不能有冒号或换行（配置一行一条、按第一个冒号切）。", true);
        return;
    }
    if (pass.isEmpty()) { setStatus("口令不能为空。", true); return; }
    QString herr;
    const QString hash = docsHashPassword(pass, &herr);
    if (hash.isEmpty()) { setStatus("口令哈希失败：" + herr, true); return; }
    const QVector<QPair<QString, QString>> users{ qMakePair(user, hash) };
    const QVector<NasController::Step> steps =
        m_ctl.planDocsInstall(root, port, auth, users, m_docsSystemdVersion, m_fwEnv);
    if (steps.isEmpty()) {
        setStatus("计划没生成（引擎找不到，或共享根/端口不合法），已中止。", true);
        return;
    }
    const auto go = confirmSteps(steps, QString::fromUtf8(
        "安装并启动网页文档服务（自研账号密码，RSA 加密传输）"));
    if (go.isEmpty()) return;
    m_docsPass->clear();
    m_pendingDocsRoot = root;
    m_pendingDocsPort = port;
    m_pendingRun = RunKind::DocsInstall;
    m_docsPill->setText("安装中…");
    setRole(m_docsPill, "pill-warn");
    runPrivPlan(go, privLabel(go));
}
void NasPage::onDocsStopClicked()
{
    const auto steps = m_ctl.planDocsStop();
    if (steps.isEmpty()) { setStatus("计划没生成，已中止。", true); return; }
    m_pendingRun = RunKind::DocsStop;
    m_docsPill->setText("停止中…");
    setRole(m_docsPill, "pill-warn");
    runPrivPlan(steps, privLabel(steps));
}
// 拆除要确认：它删的是这一格自己写的两个文件（单元 + 配置）。共享目录里的 文件一个都不动 —— 这一句写在确认框里，不写在按钮的 tooltip 里。
void NasPage::onDocsRemoveClicked()
{
    const bool hasPort = m_docsConfigPort >= 1024;
    const QString fwLine = (m_fwEnv.kind == Nas::FirewallKind::None)
        ? QString::fromUtf8("本机没有防火墙工具，端口本来就能连，不改防火墙。")
        : (hasPort
            ? QString::fromUtf8("顺带收回端口 %1/tcp（只删这一条，不整表重置）。").arg(m_docsConfigPort)
            : QString::fromUtf8("配置读不到（0640，root 组），<b>端口不收回</b>："
                                "没有依据就不猜端口去删，那条规则留在机器上，"
                                "要收就手动防火墙命令删它。"));
    const auto r = QMessageBox::question(this, QString::fromUtf8("拆除网页文档服务"),
        QString("将停用并停止 %1，删掉单元文件与配置文件，然后 daemon-reload。\n\n"
                "只删这一格自己写的两个文件（%2 与 %3），不碰共享目录里的任何文件。\n"
                "上传落盘的文件属主是 root，拆除服务不会把它们删掉。\n%4")
            .arg(QString::fromUtf8(Nas::kDocsUnitName),
                 QString::fromUtf8(Nas::kDocsUnitPath),
                 QString::fromUtf8(Nas::kDocsConfigPath), fwLine),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (r != QMessageBox::Yes) return;
    const auto steps = m_ctl.planDocsUninstall(m_docsConfigPort, m_fwEnv);
    if (steps.isEmpty()) { setStatus("计划没生成，已中止。", true); return; }
    m_pendingRun = RunKind::DocsRemove;
    m_docsPill->setText("拆除中…");
    setRole(m_docsPill, "pill-warn");
    runPrivPlan(steps, privLabel(steps));
}
// Jellyfin 的 8096。
void NasPage::onJellyfinFirewallClicked()
{
    const int port = 8096;
    const auto steps = m_ctl.planFirewallOpen(port, m_fwEnv);
    if (steps.isEmpty()) {
        setStatus(m_fwEnv.kind == Nas::FirewallKind::None
            ? QString::fromUtf8("本机没有防火墙工具，8096 本来就能连，没有可加的规则。")
            : QString::fromUtf8("计划没生成（端口不合法？），已中止。"), true);
        return;
    }
    const auto go = confirmSteps(steps, QString::fromUtf8("放开 8096/tcp（%1）")
                                        .arg(Nas::firewallOpenLabel(m_fwEnv.kind, port)));
    if (go.isEmpty()) return;
    m_pendingRun = RunKind::FirewallOpen;
    m_pendingFwPort = port;
    runPrivPlan(go, privLabel(go));
}
void NasPage::onDocsOpenClicked()
{
    const QString url = QString("http://127.0.0.1:%1").arg(m_docsPort->value());
    openLocalUrl(url, QString::fromUtf8("端口是这一格填的值；局域网里换成 本机IP:同样的端口。"
                                        "如果配置的是自研账密，页面会先让你登录。"));
}
// jellyfin 能不能读建库要填的那个目录。以 jellyfin 自己的身份问内核， 不是从权限模式推。
void NasPage::onJellyfinCheckClicked()
{
    if (m_installProc && m_installProc->state() != QProcess::NotRunning) {
        setStatus("已经有一安装在跑（页底日志看得到过程）。等它结束再点这个按钮。", true);
        return;
    }
    const QString path = jellyfinMediaPath();
    if (path.isEmpty()) {
        setStatus("没有可检查的路径（本机没有已挂载的非系统分区）。先挂载一块数据盘。", true);
        return;
    }
    const QVector<NasController::Step> steps = m_ctl.planJellyfinReadCheck(path, m_env);
    if (steps.isEmpty()) {
        setStatus(QString::fromUtf8("这一条检查没有生成：路径「%1」不在白名单"
                                    "（只收程序算出来的挂载点下的路径，中文目录名会被拒），"
                                    "或 jellyfin 没装。").arg(path), true);
        return;
    }
    const QVector<NasController::Step> go = confirmSteps(steps,
        QString::fromUtf8("检查 jellyfin 能不能读 %1（只读）").arg(path));
    if (go.isEmpty()) return;
    m_pendingJellyfinPath = path;
    m_pendingRun = RunKind::JellyfinCheck;
    m_jfCheckBtn->setEnabled(false);
    m_jfPill->setText(QString::fromUtf8("检查中…"));
    ::setRole(m_jfPill, "pill-warn");
    setStatus(QString::fromUtf8("正在以 jellyfin 的身份检查 %1…").arg(path));
    runPrivPlan(go, privLabel(go));
}
