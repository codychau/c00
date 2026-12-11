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

static constexpr int kTopbarInset = 52;   // 与 MainWindow 顶栏一致，正文自行让出

// 页顶通栏按钮的文案。抽成常量是因为装完/失败/取消都要把文案**还原**成
// 一模一样的一句，散在三处的字面串迟早会写成三个不同的版本。
static const QString kInstallBtnText = QString::fromUtf8("点击此按钮一键安装依赖的组件");
// Jellyfin 那一格的安装按钮文案。同样抽成常量：装完/失败/取消都要**还原**成
// 一模一样的一句（与上面那条同一个理由）。
static const QString kJellyfinInstallBtnText =
    QString::fromUtf8("安装 Jellyfin（官方 tarball + ffmpeg，一次授权）");
// 装包的兜底超时。取 20 分钟：镜像慢时 apt 装 samba 能到十几分钟，
// 再长就属于"网络或仓库出问题了"，继续挂着只会让人以为程序死了。
static constexpr int kInstallTimeoutMs = 20 * 60 * 1000;

// 镜像的常驻同步间隔。写进 systemd 单元（nasrs --watch --interval），
// 界面不再自己排定时器 —— 创建阵列时生成 nasrs-mirror-<卷名>.service。

// 下拉框下标 → 引擎。三处要用（判定分区可选性、组 Plan、算"还缺什么"），
// 抽成函数而不是每处各写一个三元：漏一处就会出现"分区按镜像的规则挑好了、
// 建阵列时却按 RAID0 生成命令"——两套判据各说各话，是最难查的那类错。
static Nas::Engine engineFromIndex(int i)
{
    switch (i) {
    case 1:  return Nas::Engine::MergerFs;
    case 2:  return Nas::Engine::MirrorRs;
    default: return Nas::Engine::Mdadm;
    }
}

// 标签页的高度只看**当前页**，不取各页最大值。
// QTabWidget 的 sizeHint / minimumSizeHint 取的是「最宽那页」：mergerfs 那页要
// 625，共享页只要 262，于是两页被撑成一样高。多出来的高度要分给页内能吃富余的
// 控件 —— 竖直策略是 Preferred 的告警标签就是那个出口（实测被拉到 242px，正文
// 只占最上面一行），看起来就是「行有的很高、有的正常」、② 导出按钮被挤到整页
// 最底下、中间一片空白。而且页高随引擎变：在 RAID 页切到 mergerfs，共享页跟着
// 长高，用户没碰共享页也中招。
// 这里把两个量都改成按当前页算，切页后标签页高度跟着这一页的内容走。
// 宽度仍取各页最大值：横条按设计是关着的，页宽小于最宽那页时右边直接裁。
class PageSizedTabWidget : public QTabWidget
{
public:
    using QTabWidget::QTabWidget;

    QSize sizeHint() const override        { return forCurrentPage(false); }
    QSize minimumSizeHint() const override { return forCurrentPage(true); }

    // 把高度**钉死**到「当前页 sizeHint + 标签条与边框」。光改 sizeHint 不够：
    // 标签页内部的 QStackedLayout 的 minimumSize 是**各页（包括藏着的页）**的最大值
    // —— mergerfs 那页要 625，共享页只要 262，布局于是把标签页钉在 625 以上，
    // 共享页被拉满整块，② 按钮跟着页底走。setFixedHeight 写的是显式 min_size，
    // 布局量最小值时用的就是它，压得住内部布局那条最小高度。
    void syncToCurrentPage()
    {
        QWidget *cur = currentWidget();
        if (!cur) return;
        setFixedHeight(chrome() + cur->sizeHint().height());
    }

private:
    // 标签条加边框占的高度，用 Qt 自己的算法算（整排标签页的 sizeHint 减去
    // 最宽那页的 sizeHint），不写死像素数 —— 换样式这两个数都会变。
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

// 策略下拉的下标 → MergerPolicy。与 engineFromIndex 同一套理由：三处要用
// （组 Plan、生成 mergerfs argv、状态栏那句后果），各写一遍三元迟早会写成
// "分区按 mfs 选的、命令按 eol 生成"。
static Nas::MergerPolicy policyFromIndex(int i)
{
    switch (i) {
    case 1:  return Nas::MergerPolicy::Ff;
    case 2:  return Nas::MergerPolicy::Lfs;
    default: return Nas::MergerPolicy::Mfs;
    }
}

// 换 role 属性后必须重新 polish。QSS 只在 style 感知到属性变化时才重算配色，
// 光 setProperty 会让控件留着旧配色 —— 表现是"徽标文字变成'已一致'了，
// 颜色还红着"。本页别处的 role 都是构造时设一次，所以没碰到这个问题。
static void setRole(QWidget *w, const char *role)
{
    if (!w) return;
    if (w->property("role").toByteArray() == role) return;   // 没变就别白折腾一遍 polish
    w->setProperty("role", role);
    w->style()->unpolish(w);
    w->style()->polish(w);
    w->update();
}

// ── 小工具 ──────────────────────────────────────────────────
static QString runCapture(const QString &prog, const QStringList &args)
{
    QProcess p;
    p.start(prog, args);
    if (!p.waitForFinished(4000)) { p.kill(); p.waitForFinished(500); return QString(); }
    return QString::fromUtf8(p.readAllStandardOutput());
}

// 从 lsblk 拿分区列表（含 SIZE / AVAIL 需要的信息）
static QByteArray captureLsblk()
{
    QProcess p;
    // -b 强制 SIZE 用字节：不加的话会拿到 "1.8T" 这种字符串，
    // nasmodel 的 toLongLong 会截成 1，容量判断全错。
    p.start("lsblk", {"-J", "-b", "-o",
                      "NAME,TYPE,FSTYPE,MOUNTPOINT,SIZE,LABEL,UUID"});
    if (!p.waitForFinished(6000)) { p.kill(); p.waitForFinished(500); return QByteArray(); }
    return p.readAllStandardOutput();
}

// 容器里的 /proc/mounts 只有容器自己的挂载（根是 overlay），看不到宿主的
// / 与 /boot；"哪些分区承载根/启动"这一条判据要用宿主那一份，走
// Container::hostMountsText() / Container::hostViewPath() —— 和启动时那句容器警告
// 同一套认宿主的逻辑，两处不会各认各的。
// 除此以外全页仍读容器自己的视角：mergerfs 的 source 要用容器里的真实路径。

// 承载 /、/boot、/boot/efi 的设备（含 LVM / LUKS 底下真正的分区）。
// 这些分区永远不该出现在"可加入阵列"的盘位里：根分区进 mergerfs 会把
// 系统目录并进合并卷，/boot 被抹掉机器就起不来。之前它们之所以能选，
// 是因为容器里看不到宿主的挂载点（判据读了容器的 /proc/mounts）。
static QSet<QString> systemPartitionDevices(const QString &mounts)
{
    QSet<QString> out;
    QStringList dmNames;    // 需要展开到底层分区的 dm（dm-0 / 卷名）
    for (const QString &line : mounts.split('\n')) {
        const QStringList f = line.split(' ');
        if (f.size() < 2) continue;
        const QString dev = f[0];
        const QString mnt = Container::hostViewPath(f[1]);
        if (!dev.startsWith(QLatin1String("/dev/"))) continue;   // tmpfs / overlay
        const bool critical = mnt == QLatin1String("/")
                           || mnt == QLatin1String("/boot")
                           || mnt.startsWith(QLatin1String("/boot/"));
        if (!critical) continue;
        out.insert(dev);
        const QString base0 = dev.mid(5);          // 去掉 "/dev/"
        if (base0.startsWith(QLatin1String("dm-")))
            dmNames << base0;
        else if (base0.startsWith(QLatin1String("mapper/")))
            dmNames << base0.mid(7);              // /dev/mapper/<卷名> → 卷名
    }

    // 根落在 LVM 上是最常见的情形：/dev/mapper/xxx 背后是 sda4 这类分区，
    // 只挡 mapper 名字挡不住"选它底下的 PV 分区"。
    const QStringList blocks = QDir(QStringLiteral("/sys/block")).entryList(QDir::Dirs);
    for (const QString &b : blocks) {
        if (!b.startsWith(QLatin1String("dm-"))) continue;
        QFile nameF(QStringLiteral("/sys/block/%1/dm/name").arg(b));
        QString dmName;
        if (nameF.open(QIODevice::ReadOnly | QIODevice::Text))
            dmName = QString::fromUtf8(nameF.readAll()).trimmed();
        if (!dmNames.contains(b) && !dmNames.contains(dmName)) continue;
        const QDir slaves(QStringLiteral("/sys/block/%1/slaves").arg(b));
        // 必须用 AllEntries：sysfs 里的 slave 是**指向目录的符号链接**，
        // 只给 QDir::Files 会一个都列不出来（实测 slaves= 空，于是 LVM 上的
        // 根分区挡不住，sda4 那块 PV 照样出现在盘位上）。
        for (const QString &s : slaves.entryList(QDir::AllEntries | QDir::System
                                                | QDir::NoDotAndDotDot))
            out.insert(QStringLiteral("/dev/") + s);
    }
    return out;
}

NasPage::NasPage(QWidget *parent)
    : QWidget(parent)
{
    // 整页套一层 QScrollArea。理由：这一页的内容只会越来越多（引擎、盘位画板、
    // 阵列参数、同盘告警、导出方式、mergerfs 的说明与依赖表…），而页面高度是
    // 窗口给的固定值 —— 不滚动的话，窗口一矮，QFormLayout 的行就被压成一条缝，
    // 输入框只剩几个像素高（用户报的就是这个）。套上之后高度跟着内容走，窗口再
    // 矮也只是出现滚动条，控件本身的高度不再被挤。
    // 与 StoragePage 同一套路：顶层 QVBoxLayout + 可滚动容器；topbar 的内缩留在
    // 外框上，滚动区域从它下面开始（滚动内容不会钻到顶栏底下）。
    auto *pageLayout = new QVBoxLayout(this);
    pageLayout->setContentsMargins(0, kTopbarInset, 0, 0);
    pageLayout->setSpacing(0);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // 只要竖条，横条关掉。关得掉的依据是量出来的，不是猜的：这页内容的最小
    // 宽度是 876px（最宽的是「实现 + 缺件提示」那一行），而窗口最小宽度被
    // mainCol 的 1000px 顶着 —— 视口再怎么窄也窄不过 989px（1000 减竖条），
    // 内容始终放得下。也就是说横条在这页是一条永远不会出现的条：留着不但没用，
    // 还会在窗口被外部压窄时突然冒出来、白吃掉十几像素高度。
    // 代价要说清：没有横条兜底之后，万一将来某一行把内容顶得比视口宽，右侧就是
    // 被裁掉（不是省略号）。所以缺件提示那种会随机器变长的文字都挂了完整 tooltip。
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *content = new QWidget();
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(10, 0, 10, 8);
    layout->setSpacing(8);
    scroll->setWidget(content);
    pageLayout->addWidget(scroll, 1);

    // ── 页顶通栏：一键安装依赖的组件 ──
    // 摆在这里而不是塞进某一格里，是因为"依赖没装"是这台机器上最常见的
    // 第一道坎，而它原先藏在「挂载目录」那一格的角落里，没人会发现。
    // 颜色走 Theme 的 install 角色（橘黄），不在页面里写死十六进制。
    // 宽度：跟着正文走，占满整行（左右各让出布局的 10px 内缩）。
    m_installAllBtn = new QPushButton(kInstallBtnText);
    m_installAllBtn->setProperty("role", "install");
    m_installAllBtn->setToolTip(QString::fromUtf8("检测缺失组件，用系统自带的包管理器安装。"));
    connect(m_installAllBtn, &QPushButton::clicked, this, &NasPage::onInstallAllDepsClicked);
    layout->addWidget(m_installAllBtn);

    // 安装日志：平时不占地方，点下去才现身。装包动辄几十行输出，塞进单行
    // 状态栏等于没给 —— 装失败的人最需要看到的是包管理器的原话。
    m_installLog = new QPlainTextEdit();
    m_installLog->setReadOnly(true);
    m_installLog->setProperty("role", "mono");
    m_installLog->setFixedHeight(150);
    // 只留最近 400 行：apt 的进度输出能刷上千行，不设上限长跑会一直吃内存
    m_installLog->setMaximumBlockCount(400);
    m_installLog->setVisible(false);
    layout->addWidget(m_installLog);

    // 兜底超时。装包卡在镜像上是常态，没有这道闸，按钮会永远停在"安装中"，
    // 而用户唯一能做的就是关掉重开。
    m_installTimer = new QTimer(this);
    m_installTimer->setSingleShot(true);
    connect(m_installTimer, &QTimer::timeout, this, [this]() {
        if (!m_installProc || m_installProc->state() == QProcess::NotRunning) return;
        m_installTimedOut = true;
        appendInstallLog(QString::fromUtf8("!! 超过 20 分钟没有结束，已中止。"
                                           "通常是镜像源太慢或不可达，可稍后重试。"));
        m_installProc->kill();
    });

    // ── 第一行：引擎选择 + 环境提示 ──
    auto *topRow = new QHBoxLayout();
    topRow->addWidget(new QLabel("实现"));
    m_engine = new QComboBox();
    m_engine->addItem("mdadm（内核 RAID，稳）");
    m_engine->addItem("mergerfs 合并目录（第三方 FUSE）");
    m_engine->addItem("nasrs 镜像 RAID1（文件存两份，读其中一份）");
    // 三条路线的可用性差别很大，下拉框里就要说清。名字也不能骗人：mergerfs
    // 不是 RAID0 —— 一个文件整个落在一个分区上，没有条带，坏盘丢那块盘上的
    // 文件（不是整卷）。原先这一格写着"自研 RAID0 条带"，而那条自研路线的
    // 导出层从来没实现（算完布局就退出码 3），现在整条撤掉了。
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
    // 否则 QComboBox 的 expanding 竖直策略会让这一行(嵌套 HBox)在
    // VBox 里抢走多余空间 —— 实测它 sizeHint 高 32 却被撑到 283，
    // 把画板整块往下推 300px，看起来就像机箱上方一大片空白。
    layout->addLayout(topRow);

    // ── 中间：画板 ──
    m_board = new NasBoardWidget();
    // 不给 stretch：机箱自己定高度，多余竖直空间留给参数区。
    // 之前给 stretch=1，画板吃掉整页剩余高度，
    // 于是 sizeHint 改小也白改，机箱被拉回高个子。
    layout->addWidget(m_board);
    // 面板只报"用户点了哪个盘位"，插入/拔出的语义在这里决定
    connect(m_board, &NasBoardWidget::slotClicked, this, &NasPage::onSlotClicked);
    connect(m_board, &NasBoardWidget::slotRejected, this, &NasPage::onSlotRejected);

    // 盘位下面那些彩线是"哪一套、什么颜色"：一行图例。没有阵列时整行隐藏，
    // 所以平时它不占地方；真有阵列时它就贴在面板正下方，不用悬停也看得见。
    m_arrayLegend = new QLabel();
    m_arrayLegend->setProperty("role", "mute");
    m_arrayLegend->setWordWrap(true);
    m_arrayLegend->setVisible(false);
    layout->addWidget(m_arrayLegend);

    // ── 阵列参数区：这一格说的是"盘怎么拼"，不是"卷怎么交出去" ──
    // 位置紧贴画板，因为它的输入就是画板上点的那几个盘位。
    // 以前「名称」「条带粒度」住在 m_iscsiBox 里（那个框是为 iSCSI 整组显隐
    // 造的），三条路线却都要用「名称」（镜像的副本目录名由它推），于是选镜像
    // 时只能"整框显示 + 逐行藏"，导出页于是亮着一个满是 iSCSI 字样的框，
    // 而 SMB 的共享名/共享路径就在它下面 —— 看着就像 RAID 的参数属于 SMB 配置。
    // 框先占位，内容按各自的初始化顺序在后面填进来（m_mirrorBox 要比
    // m_smbPath 晚建，见 refreshMirrorBox）。
    m_arrayBox = new QWidget();
    m_arrayBox->setObjectName("arrayBox");        // 探针按名字找它
    // 只是容器，不给它吸收页面富余高度（画板和标签页都栽过这个坑）。
    m_arrayBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *arrayV = new QVBoxLayout(m_arrayBox);
    arrayV->setContentsMargins(0, 8, 0, 0);
    m_arrayForm = new QFormLayout();
    m_arrayForm->setContentsMargins(0, 0, 0, 0);
    arrayV->addLayout(m_arrayForm);
    // 不直接挂到页面上：整个阵列区（名称 / 条带 / 写入策略 / 两份目录与同步）
    // 搬进「RAID 带区卷」标签页，见下面建标签的地方。挂在标签外面的话，
    // 它和导出页讲的是两件事，却并排堆在一起 —— 就是"搞在上面太碍眼"。
    m_arrayBox->setVisible(false);   // 0 个成员，还没到拼阵列的时候

    // ── 参数区：导出服务 / 扩展服务 两个标签页 ──
    // 刻意分成两页而不是堆在一起：扩展服务（影视索引）失败或还没装
    // 依赖时，不该连带让人以为导出也用不了。两页失败域隔离。
    //
    // 标签页自己就是分组，不再另套 QGroupBox：外面那层框的标题和第一个
    // 标签同名，同一个词在相邻两级重复一次是噪声而不是信息。
    m_tabs = new PageSizedTabWidget();
    // 按内容高度，不吸收页面多余空间。否则它会吃掉画板下方的全部富余
    // 高度，把画板顶到中间，看起来就是机箱上方一大片空白。
    //
    // 光设 Fixed 策略不够：maximumHeight 默认是 QWIDGETSIZE_MAX，布局有
    // 富余时照样把标签页拉高（实测拉到 651，内容只要 253），多出来的高度
    // 会被摊给页内控件，一行提示文字能被撑到几百像素。画板那边踩过同一个
    // 坑，结论一样 —— 得同时把 maximumHeight 收到 sizeHint。
    // 这里用 PageSizedTabWidget 按当前页给高度，比钉 maximumHeight 稳：
    // 钉死的数在切页、在显隐变化之后一律是过期的。
    m_tabs->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_svcTab = new QWidget();
    auto *outer = new QVBoxLayout(m_svcTab);
    outer->setContentsMargins(0, 8, 0, 0);

    // ── 导出方式：单分区可在 SMB / iSCSI 间选，多盘只能 iSCSI ──
    auto *modeRow = new QHBoxLayout();
    m_modeIscsi = new QRadioButton("iSCSI 块存储");
    m_modeSmb   = new QRadioButton("SMB 文件共享");
    m_modeIscsi->setToolTip("导出为 iSCSI LUN，发起端拿到的是裸块设备，自己格式化。");
    m_modeSmb->setToolTip("用 Samba 把该分区的挂载点作为共享目录导出。只读文件，不碰分区数据。");
    // 「RAID 挂载目录」那个单选撤掉了：它属于"盘怎么拼"，不属于"卷怎么交出去"，
    // 而且只在 mergerfs 引擎下可选 —— 选着 mdadm 时它摆在那儿却点不动，正是
    // "选了两个分区居然不给选 RAID"那团迷惑的来源。挂载合并目录现在在
    // 「RAID 带区卷」标签里，跟 mergerfs 自己的参数放在一起。
    m_modeIscsi->setChecked(true);       // 默认 iSCSI：与既有行为一致，不擅自改默认
    m_modeGroup = new QButtonGroup(this);
    m_modeGroup->addButton(m_modeIscsi);
    m_modeGroup->addButton(m_modeSmb);
    modeRow->addWidget(m_modeIscsi);
    modeRow->addWidget(m_modeSmb);
    outer->addLayout(modeRow);

    // 出口的后果说明：单独一行，并且允许折行。
    // 两句都别小看 —— 以前它和三个单选按钮挤在同一行、又不许折行，mergerfs
    // 那句实测 940px，加上按钮整页最小宽度被顶到 **1302px**，比窗口还宽；
    // 横向滚动条已经关掉了，多出来的部分就是右边被裁，看起来像"内容自己
    // 横向撑开了、又不给滚"。放到下一行之后它能用满整行宽度（989 视口下
    // 一句话正好放得下），再窄才折行。
    // 竖直策略钉成 Fixed。原来写的是 Preferred，注释里那句「Preferred 不吸
    // 富余高度」是错的 —— 布局分富余空间时，Preferred 项照样分（页内没有
    // stretch、没有 Expanding 项时，它就是最高的那个出口）：实测共享页的告警
    // 标签被拉到 242px，正文只占最上面一行。Fixed + wordwrap 的高度由
    // heightForWidth 按实际宽度算，需要两行就两行，不会多留空白。
    m_modeHint = new QLabel();
    m_modeHint->setWordWrap(true);
    m_modeHint->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_modeHint->setProperty("role", "mute");
    outer->addWidget(m_modeHint);

    // iSCSI 那套行整体装进一个容器，好和 SMB 那套互斥显隐。
    m_iscsiBox = new QWidget();
    // 只是给一组控件做显隐的容器，不该吸收页面富余高度；
    // 不设 Fixed 的话它会被拉到内容高度的两倍以上。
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
    // 少了这条，"先点分区、后填名字"这个最常见的顺序会让两条路径标签一直停在
    // 「（先在上方点选第一个分区）」不动 —— 页面显示的路径和真去建的那个不是
    // 同一个东西，比不显示更糟。（镜像页探针抓的就是它）
    connect(m_volName, &QLineEdit::textChanged, this, [this]() {
        refreshMirrorBox();
        // mergerfs 的 SMB 共享路径跟着①「并成一个目录」那一格走，这里重画一次让
        // 标签动（名称改动时那一格只在空着时预填，不覆盖用户打过的字）。
        refreshMergerBox();
    });

    m_chunk = new QSpinBox();
    m_chunk->setRange(4, 16384);
    m_chunk->setValue(512);
    m_chunk->setSuffix(" KiB");
    m_chunk->setToolTip("条带粒度。大文件顺序读：越大越好；小块随机写：越小越好。");
    m_arrayForm->addRow("条带粒度", m_chunk);   // 只对 mdadm 有意义，行按引擎显隐

    // mergerfs 没有条带，所以"条带粒度"这一格对它整行收掉（上面那行是 mdadm 的）。
    // 它唯一真正需要你选的参数是新文件落到哪个分区 —— 这就是策略。
    // 单独一行而不是复用条带那行：两条路线的语义不同，共用一行迟早写成
    // "同一格在不同引擎下是两种东西"，那种界面没人能预期。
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
        // 策略改变的是"新文件写到哪块盘"，这是选完必须当场看见的后果，
        // 不是 tooltip 里的一句话（tooltip 要鼠标停上去才看得到）。
        setStatus(Nas::mergerPolicyNote(policyFromIndex(m_policy->currentIndex())));
    });
    m_arrayForm->addRow("写入策略", m_policy);

    // 成员组合的问题（数量不对、两块盘是同一块）用红字，且只在有问题时出现。
    // 这一行**挂在阵列区**而不是镜像那格：镜像与 mergerfs 都可能撞上"选了两块盘、
    // 其实是一块盘上的两个分区"，分成两行会让用户在一行确认过之后以为另一行也
    // 确认过了。常驻说明走 setStatus，不占这条 —— 常驻的红字看两天就不看了。
    m_membersWarn = new QLabel();
    m_membersWarn->setObjectName("membersWarn");
    m_membersWarn->setWordWrap(true);
    // 纯文本：nasmodel 那两条成员告警本来就是纯文字，没有标签可解。富文本标签的
    // minimumSizeHint 是文档在最小宽度下排出来的高度（两行起跳），布局照这个预留，
    // 于是"只需要一行"的红字底下多出一行空白 —— 页高取各标签页最大值，这一页
    // 高了，别的页下面就多一片空白。同 m_smbWarn 那条是同一个坑。
    m_membersWarn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_membersWarn->setProperty("role", "bad");
    m_membersWarn->setVisible(false);

    // 同盘那条红字右边一个「知道了」：它把"零冗余"从硬性拦截变成**用户显式接受**。
    // 这条不是结构问题（数据是好的），是安全告警 —— 拿两个分区当同一块盘上的
    // 备份目录是正当用法，防误删有用、防坏盘没用；mergerfs 同理，同一块盘上的
    // 大目录照样能装片子，只是没有加速也没有冗余。硬性挡死等于替用户决定他
    // 不需要这个用法，而他只是想要一个目录。
    // 数量那条**不给**「知道了」：谁是主、坏了顶哪份都没定义，
    // 点一下不会让语义变清楚。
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
    // 整行记下来：点过「知道了」之后要连行带按钮一起收掉，而不是只把
    // 文字藏起来留一个空行 —— 空行也是"还在提醒"的样子。
    m_membersWarnRow = warnRowW;
    m_membersWarnRow->setVisible(false);
    connect(m_membersAckBtn, &QPushButton::clicked, this, &NasPage::onMembersAckSameDisk);

    m_iqn = new QLineEdit(Nas::makeIqn("local", "26-11", "01"));
    m_iqn->setToolTip("iqn.<YY-MM>.<反序域名>:<名字>。域名乱填可能与别的 target 撞名。");
    form->addRow("iSCSI IQN", m_iqn);

    // 这一栏**不是**"填了就生效"的开关：LIO 没有 portal 级网段白名单
    // （已查证 rtslib_fb 无此概念）。它只用来算出该把 portal 绑到哪个本机
    // 地址，真正的网段限制必须落到 nftables，见下方 m_portalNote。
    m_portal = new QLineEdit();
    m_portal->setPlaceholderText("本机内网地址，如 192.168.1.10");
    m_portal->setToolTip("portal 绑定地址。留空会让 target 监听 0.0.0.0，等于对全网开放 3260。");
    form->addRow("监听地址", m_portal);

    m_portalNote = new QLabel("网段限制不由这里实现：LIO 只认 initiator IQN。"
                              "要限网段需另配 nftables（页面会给出对应命令）。");
    m_portalNote->setWordWrap(true);
    m_portalNote->setProperty("role", "mute");
    form->addRow("", m_portalNote);

    // 默认**关闭**匿名。之前默认开是错的：demo_mode_write_protect=0 会让
    // 任何能连上 3260 的机器直接读写整个阵列。
    m_anonAcl = new QCheckBox("允许未登记 IQN 的发起端（仅调试，任何能连上端口的主机都能读写）");
    m_anonAcl->setChecked(false);
    form->addRow(QString(), m_anonAcl);
    outer->addWidget(m_iscsiBox);

    // ── SMB 参数（默认隐藏，恰好 1 个分区时才显示）──
    m_smbBox = new QWidget();
    // 只是给一组控件做显隐的容器，不该吸收页面富余高度；
    // 不设 Fixed 的话它会被拉到内容高度的两倍以上。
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
    // 沿用已有卷时这一格是只读的、值是检测来的 —— tooltip 要跟着换，基准文案存下来
    // 才还原得回去（与「创建并挂载」的 baseTip 同一套做法）。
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

    // mergerfs（第三方 FUSE 合并目录）的参数：哪几个分区的挂载点被并起来、
    // 并成哪个目录。写入策略那一行在阵列表单里（与条带粒度同层、按引擎显隐）。
    //
    // 必须排在 buildRaidFsBox 之前：合并目录那一格（m_mountPoint）在①这一框里，
    // 而 buildRaidFsBox 结尾会调 refreshRaidFsStatus，它读的就是这一格 —— 先建③
    // 等于让刷新去读一个还不存在的输入框。
    m_mergerBox = buildMergerBox();
    m_mergerBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    arrayV->insertWidget(0, m_mergerBox);   // ① 选分区在最上，② 名称/策略其次，③ 挂载在 fsBox
    m_mergerBox->setVisible(false);

    // mergerfs 的挂载目录（合并出来的 /mnt 目录）也归「RAID 带区卷」标签：
    // 它说的是"几个分区怎么并成一个目录"，不是"卷怎么交出去"。
    // 只给一组控件做显隐的容器，策略要 Fixed，否则吸收页面富余高度。
    m_fsBox = buildRaidFsBox();
    m_fsBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_fsBox->setVisible(false);   // 默认 iSCSI，挂载框先藏起来

    // 软件镜像（自研 RAID1）的参数：两份目录、读哪一份、同步状态、定时器。
    // 这些全是"盘怎么拼"的事，归「RAID 带区卷」标签，不进导出页 ——
    // 导出页只留共享名、共享路径、可写这三样共享自己的事。它和 m_fsBox 的
    // 语义完全不同（那边是 mergerfs 的合并目录，这边写"副本落后多少"），
    // 所以仍是两个框。
    m_mirrorBox = buildMirrorBox();
    m_mirrorBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    arrayV->addWidget(m_mirrorBox);
    m_mirrorBox->setVisible(false);

    m_smbWarn = new QLabel();
    m_smbWarn->setWordWrap(true);
    // 纯文本，不是富文本 —— 这一句是**为高度写的**。富文本标签的 minimumSizeHint
    // 取的是文档在最小宽度下排出来的高度：实测 976px 宽、只需要一行话的红字，
    // 标签照样占 36px（两行），共享页被多出来的那行空白顶高 18px，整排标签页
    // 跟着变高（页高取各页最大值，共享页最高，RAID 页下面就是一片空白）。
    // 纯文本的 minimumSizeHint 就是一行高，折行照旧由 wordwrap 按实际宽度算。
    // 行内 <b> 也一并撤掉：role="bad" 把整行都上红加粗，行内再加粗没有信息增量。
    m_smbWarn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    outer->addWidget(m_smbWarn);

    // 「装包补不了的」前置条件：configfs 没挂、内核里没有 target 模块、
    // nasrs 引擎不在。它们和"缺组件"是两类事，所以不在右上角那条里，
    // 而是放在真正会被它们挡住的导出页底部，缺了才露出来。
    m_blockNote = new QLabel();
    m_blockNote->setObjectName("blockNote");   // 探针按名字找它：它平时是空的
    m_blockNote->setWordWrap(true);
    m_blockNote->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_blockNote->setProperty("role", "warn");
    m_blockNote->setVisible(false);
    outer->addWidget(m_blockNote);

    m_smbBox->setVisible(false);   // 初始 0 个成员，只显示 iSCSI

    // ── 「文件共享服务」页自己的动作行：② 导出 / 撤销导出 ──
    // 它们只作用于这一页上的那套参数（IQN / 监听地址 / 共享名 / 共享路径），
    // 摆到页底跨标签页共用的那一行，就会在「RAID 带区卷」「扩展服务」页上
    // 照常亮着 —— 那两页的参数框是藏着的，点下去读的是用户看不见的那一套值。
    // 出口两个（iSCSI / SMB）仍走同一个「②」按钮（文案随选中的出口变，
    // 见 syncExportMode）；mergerfs 的「挂载合并目录」在「RAID 带区卷」页里，
    // 跟着它自己的参数走，不占这一行。
    m_exportBtn = new QPushButton("② 导出 iSCSI");
    m_exportBtn->setEnabled(false);
    connect(m_exportBtn, &QPushButton::clicked, this, &NasPage::onExportClicked);
    m_teardownBtn = new QPushButton("撤销导出");
    m_teardownBtn->setEnabled(false);
    connect(m_teardownBtn, &QPushButton::clicked, this, &NasPage::teardownIscsi);
    // 给"导出后发现没密码、当时点了稍后"的人留的入口。可见性由 syncExportMode 管。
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

    // 页内富余高度的去处。竖直策略钉成 Fixed 只保证「控件不会被拉长」，富余
    // 空间本身还得有个落点 —— 没有这一条，布局会把它摊给能长的那几项（本页
    // 曾经摊给告警标签，实测 242px 一行）。有了这一条，标签页万一比本页内容
    // 高，空白一律沉在按钮行下面，按钮紧跟在参数后面，不会被挤到整页最底。
    outer->addStretch(1);

    // ── 「RAID 带区卷」标签：盘怎么拼 ──
    // 放在「文件共享服务」左边：先拼卷，再把卷交出去 —— 顺序跟实际做事一致。
    // 阵列区（名称 / 条带粒度 / 写入策略 / 成员警告）、mergerfs 合并目录、
    // 镜像（RAID1）的两份目录与同步，全在这一页里。这些原来堆在标签页上方，
    // 跟导出设置挨在一起，看着像 SMB 的参数。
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

    // ① 创建阵列 挂在这一页里，和它要用的参数（名称 / 条带粒度 / 写入策略 /
    // 两份目录）同页。它原先住在页底那条跨标签页共用的按钮行里，于是"共享页
    // 不该有创建"这件事只能靠 currentChanged 去藏按钮：切到「文件共享服务」页
    // ① 被藏掉，用户在这一页找不到创建阵列的地方，而② 一直亮着 —— 两页的动作
    // 互相牵制。QTabWidget 自己会藏掉非当前页，按钮放进各自页之后，那段按页
    // 显隐的逻辑整段就不需要了（原来的 syncCreateBtnForTab 已删）。
    // mergerfs 下这一条整条收起来（updateSummary 按引擎隐，不是按页隐）：它那一
    // 条只建空目录、不挂载，而「创建并挂载」把两件事合成一条命令、只弹一次授权。
    m_createBtn = new QPushButton("① 创建阵列");
    // 这句话按引擎不同该不一样：mdadm 会格式化成员分区，镜像只建两份目录
    // （mergerfs 没有这一条按钮了）。统一成中性的一句，具体后果在点下去之后的
    // 确认框里逐条写。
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
    // 高度由 PageSizedTabWidget 按当前页给（见它的注释）。这里不钉 maximumHeight：
    // 钉一个数是过期的 —— 引擎一切换、显隐一变，最宽那页就换了。
    layout->addWidget(m_tabs);

    // ── 页底行：状态栏 + 刷新 ──
    // 页底只留整页共用的两样。① 创建阵列 在「RAID 带区卷」页里，② 导出 /
    // 撤销导出 在「文件共享服务」页里：它们各自只作用于本页那套参数，而跨标签页
    // 共用一条按钮行就要写"在哪一页把哪个按钮藏掉"，藏掉的偏偏正是用户在
    // 那一页要做的动作（共享页里找不到「① 创建」就是这么来的）。
    // 刷新重读 lsblk 与环境，是整页的事，留在页底。
    auto *btnRow = new QHBoxLayout();
    m_status = new QLabel("就绪");
    m_status->setProperty("role", "mute");
    // 状态栏这句话不能决定整页宽度：QLabel 不折行时 minimumSizeHint 就是整句话
    // 的宽度，而点「知道了」之后那句确认有一两百字 —— 它会顺着布局把内容卡片的
    // 最小宽度顶到 1500px 以上，表现就是"页面横向扩展了、右边被裁"（这页的横条
    // 按设计是关着的）。Ignored + minimumWidth(0) 让布局不再按文字量它；真正显示
    // 多少字由 refitStatus 按实际可用宽度做省略，原文进 tooltip。
    m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_status->setMinimumWidth(0);
    m_status->installEventFilter(this);   // 它的宽度一变就重算省略
    btnRow->addWidget(m_status, 1);

    // 模式互斥切换：只刷新显隐与警告，不重算成员。
    // 用 buttonToggled 而不是 idClicked —— 实测程序化 setChecked 时
    // idClicked 一次都不发（toggled=1、buttonToggled=2 才有）。之前自动切
    // SMB / 挂载失效回落都靠别处顺带调 syncExportMode 兜住，一旦没有就
    // 漏刷新：出口框残留、② 按钮文案停在旧出口。buttonToggled 两种来源都覆盖。
    // syncExportMode 内部还会 setChecked，会再触发本槽 —— 但那只会重算成
    // 同一状态，收敛不循环；为稳妥加一层再入保护。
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

    // 页面剩余高度全部沉到底部。之前没有这一句，VBox 会把富余高度
    // 按 stretch 摊给各个 stretch=0 项（实测参数框被撑到 283），
    // 于是画板被推到 y=343，机箱上方出现约 200px 空白。
    layout->addStretch(1);

    // 名称只有非空才允许创建，所以每次按键都要重算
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
    // mdadm 那一项在"选中了合并卷成员"时是禁用的；下拉框的 view 会挡住点击，
    // 但程序性 setCurrentIndex 不看 item 的 enabled 标志，这里兜一次。
    if (index == 0 && !mdadmAllowedForSelection()) {
        m_engine->setCurrentIndex(1);
        setStatus(QString::fromUtf8("这些分区已经在合并卷里：mdadm 会抹掉它们。"
                                    "可以继续用 mergerfs 扩容，或改用 nasrs 镜像复制到别的盘。"),
                  true);
        return;
    }
    const Nas::Engine e = engineFromIndex(index);
    m_board->setEngine(e);
    // 换引擎 = 换"能不能用"的判据，必须重新判定，
    // 否则界面上还停留在上一个引擎的可选性
    refresh();
    // 三条路线的危险程度不同，这里只切视图：
    //  mdadm  会抹掉所选分区的文件系统（mdadm --create 写 superblock）
    //  nasrs  只在分区已有的文件系统里放东西（镜像放一个目录），mergerfs 更干脆：
    //         不碰分区本身
    // 卡口数量：mergerfs 至少 2 个成员才有意义，镜像必须正好 2 个（一主一备）。
    updateSummary();
}

// 装包补不了的几样前置条件。每条都带上"那你自己该怎么补"，因为这条链的
// 尽头没有按钮可点 —— 不给处置办法的红字只会让人去搜错误。
//
// 按当前出口过滤：configfs 与内核 target 模块是 LIO/iSCSI 才需要的，
// 选 SMB 或挂载目录时摆出来就是无关噪音；nasrs 只服务镜像那格，所以只在那格相关。
// mergerfs **不在这里**：它是发行版的包（apt 家有），走页顶的一键安装那条链，
// 混进来会变成"按钮说装不了、红字又叫你自己补"，而你自己补不了包名。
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
    // 一条一行话、用「·」连着写，不用 \n：纯文本标签里有 \n 时 minimumSizeHint
    // 是整句话的宽度（本页 m_status 那段就是为这个写的），会把整页最小宽度顶爆，
    // 而这页的横条按设计是关着的。折行交给 wordwrap 按实际宽度做。
    m_blockNote->setText(QString::fromUtf8
        ("下面这几项一键安装管不了（不是缺软件包），用到 iSCSI 导出前得先处理： · ")
        + b.join(QString::fromUtf8(" · ")));
    m_blockNote->setVisible(true);
    syncTabHeight();
}

// 把"环境探测结果"翻译成界面上的两处提示：右上角的缺失标签 + 页顶通栏按钮。
// 单独成函数只为了让它们**必须**同一次算完 —— 这两处说的是同一件事（还缺
// 什么组件），分两处更新就会出现在中间状态下互相打脸的机会。
// 探针也走这一条（见 setEnvForTest），线上和测试看到的是同一段代码。
void NasPage::syncEnvAndInstallUi()
{
    // 右上角只说一件事：还缺哪些**组件**（一键安装能装的那种）。
    // 判据与按钮同源，所以装完必然一起消失。早先这里还混着 configfs 和
    // 内核模块，结果"包装齐了、按钮没了、红字还挂着"，看着就像程序坏了 ——
    // 那两类现在归导出页底部那条说明（见 refreshBlockNote）。
    const QStringList lack = m_env.missingDepLabels;
    const QStringList installable = Nas::packagesToInstall(m_env.pkg, m_env.missingDeps);
    // mergerfs 在这两家没有包，但能从源码编（见 Nas::mergerfsSourceInstallable）。
    // 按钮的判据要把它算进"装得动"，否则 dnf 系永远看不见这个按钮 —— 而那边
    // 恰恰是唯一需要它的地方。
    const bool canBuildMerger = Nas::mergerfsSourceInstallable(m_env.pkg, m_env.missingDeps);
    if (lack.isEmpty()) {
        m_envLabel->setVisible(false);
    } else {
        QString hint = "缺少：" + lack.join("、");
        // 认不出包管理器时通栏按钮不存在（它无能为力），这句"缺什么"就成了
        // 唯一的信号，得在这里说清"该自己装"，不然用户会以为少了个本该有的按钮。
        if (m_env.pkg == Nas::Pkg::None)
            hint += QString::fromUtf8("（系统里没有 dnf / apt-get / pacman，得自己装）");
        else if (installable.isEmpty() && !canBuildMerger)
            // 表里有这一项、这家仓库里却没有对应的包（mergerfs 在 dnf/pacman 系
            // 就是这种）：按钮点了也不会有确认框，只有一行红字容易被当成"程序卡了"。
            // 这里把"按钮帮不上"写在同一个标签里，不留"看着像坏了"的观感。
            hint += QString::fromUtf8("（%1 的官方仓库里没有这些的包，页顶按钮帮不上，要自己装）")
                        .arg(Nas::pkgManagerName(m_env.pkg));
        m_envLabel->setText(hint);
        // 整页的横向滚动条已关（见构造函数）：万一这句被列到比窗口还宽，右侧是
        // 直接裁掉、不是省略号，鼠标停一下能读全。正常情况下这句不会长到那么宽。
        m_envLabel->setToolTip(hint);
        m_envLabel->setStyleSheet("color:" + Theme::bad().name());
        m_envLabel->setVisible(true);
    }

    refreshBlockNote();

    // 通栏按钮：只在该出现的时候出现。装齐了就收起来（用户要的"装好就消失"），
    // 下次任何一次刷新（页面上的「刷新」、换引擎、重开程序）若又缺了会自己回来，
    // 所以这不是"永久消失"，只是"没事别占地方"。
    //
    // 判据只有"还有没有包可装"，不含 configfs / 内核模块 —— 那两样包管理器
    // 补不了，按钮对它们无能为力，留着只会让人点了个空。
    //
    // 装到一半不许隐藏：进程还活着的时候按钮消失，比留着更让人慌。
    if (m_installAllBtn) {
        const bool busy = m_installProc && m_installProc->state() != QProcess::NotRunning;
        // 判据是"还有没有**这家能装的**包"，不是"有没有缺的东西"。
        // 早先写的是后者，后果是：mergerfs 在 dnf/pacman 系永远缺、永远没有
        // 对应的包，按钮永远摆在那儿，点下去只有一行红字 —— 用户读成"程序没反应"。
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
    // Jellyfin 那一格跟着同一份 Env 重画：判据只有 refreshJellyfinBox 一处，
    // 页顶通栏、setEnvForTest（离线探针）与刷新按钮都从这里过，三处不会各说一套。
    refreshJellyfinBox();
}

// 仅供离线探针：塞进一个假的环境结果，然后走**与线上完全相同**的那段同步
// 代码。刻意不复用探针自己的判断，否则测的是探针而不是页面。
void NasPage::setEnvForTest(const NasController::Env &env)
{
    m_env = env;
    syncEnvAndInstallUi();
}

// 仅供离线探针：见 naspage.h 上的说明。这里不调 refresh()，因为 refresh 会
// 重跑 lsblk 把灌进去的盘覆盖掉；要重算的只有画板与出口区这两件事。
//
// 尾部与 refresh() 里 setDisks 之后那一段保持一致（彩线 → 汇总 → 出口 → 回填），
// 并且重开两个"只回填一次"的标志：构造时的 refresh() 已经拿真盘回填过一轮，
// 标志不重开的话，灌假盘永远回填不了，测到的只是构造那轮的残留。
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

    // 分区列表
    const QByteArray js = captureLsblk();
    const QVector<Nas::Block> tree = Nas::parseLsblk(js);
    const QVector<Nas::Block> all = Nas::flatten(tree);

    QFile mnt("/proc/mounts");
    QString mounts;
    if (mnt.open(QIODevice::ReadOnly | QIODevice::Text))
        mounts = QString::fromUtf8(mnt.readAll());
    const QVector<QString> sysDisks = Nas::systemDiskNames(mounts);

    m_disks.clear();
    // 面板位子是有限的、要像机箱盘位，所以不能把 lsblk 的每一项都摆上去。
    // 整盘若已经有分区被列出，就**不再单独占一个盘位** ——
    // 之前 sda 和 sda1 各占一格，看着像两块盘，且整盘那格永远是灰的，
    // 用户会以为是坏盘。整盘的判决仍在 tooltip 里，只是不占位。
    QSet<QString> parentWithPart;
    for (const Nas::Block &b : all)
        if (b.type == "part") parentWithPart.insert(Nas::parentDiskOf(b.name));

    // 承载 / 与 /boot 的设备：整格不摆出来。容器里 lsblk 的挂载点带着
    // "/host" 前缀、容器的 /proc/mounts 又看不到宿主的 /，所以判据要用
    // 宿主那份挂载表（见 systemPartitionDevices）。
    const QSet<QString> sysParts = systemPartitionDevices(Container::hostMountsText());

    for (const Nas::Block &b : all) {
        // NBD（网络块设备）不是本机磁盘，整条不摆出来。内核 nbd 模块一加载就凭空
        // 多出 16 个设备节点（nbd0..nbd15）：没连上的那些是 0 字节的空槽，占着盘位
        // 又永远选不了；连上的也多是 nasrs 早先那条已撤掉的 RAID0 路线（nbd.rs +
        // serve 子命令）留下的残骸 —— 只读、客户端进程早就没了，分区大小还和设备
        // 对不上（nbd0 40G，nbd0p1 却报 3.5T）。本工具现在没有任何功能用到 NBD。
        if (b.name.startsWith(QLatin1String("nbd"))) continue;

        if (sysParts.contains(b.path)) continue;   // 根分区 / 启动分区
        // 裸机上 mountpoint 直接就是 "/boot"，这条兜住 systemPartitionDevices
        // 认不出的边角（比如 bind 挂载到 /boot 的整盘）。
        const QString mp = Container::hostViewPath(b.mountpoint);
        if (mp == QLatin1String("/") || mp == QLatin1String("/boot")
            || mp.startsWith(QLatin1String("/boot/")))
            continue;

        const Nas::Engine eng = engineFromIndex(m_engine->currentIndex());
        const Nas::Verdict v = Nas::judge(b, sysDisks, eng);
        if (b.type != "part" && b.type != "disk") continue;   // loop/rom 由 judge 拒
        if (b.type == "disk" && parentWithPart.contains(b.name)) continue;

        NasBoardWidget::Disk d;
        d.device = b.path;
        d.label = b.name;
        d.fstype = b.fstype;
        d.mountpoint = b.mountpoint;
        d.bytes = b.size;
        d.selectable = v.selectable;
        d.blockReason = v.reason;
        // 系统盘与真故障要分开画：一律画红斜纹会让整机看起来像坏了
        d.systemDisk = (v.risk == Nas::Risk::FileSystemRoot);
        d.faulty     = (v.risk == Nas::Risk::ExistingRaid
                        || v.risk == Nas::Risk::Crypto);

        // 可用容量：挂载中的分区用 QStorageInfo，没挂载的只能退回总容量
        if (!b.mountpoint.isEmpty()) {
            QStorageInfo si(b.mountpoint);
            if (si.isValid() && si.bytesAvailable() > 0)
                d.freeBytes = si.bytesAvailable();
        }
        m_disks.append(d);
    }
    m_sysMounts = Nas::systemMountPoints(all, mounts);
    m_board->setDisks(m_disks);
    // 盘位拿到之后才能把"已经存在的阵列"映射到盘位上（成员是设备名或挂载点）
    refreshArrayMarks();
    updateSummary();
    syncExportMode(m_board->members().size());

    setStatus(QString("已枚举 %1 个设备，其中可选 %2 个")
                  .arg(m_disks.size())
                  .arg(std::count_if(m_disks.cbegin(), m_disks.cend(),
                                     [](const NasBoardWidget::Disk &x) { return x.selectable; })));

    // 元数据回填放在最后：它要的是已经建好的 m_disks（挂载点→盘位映射）与
    // 刚摆好的盘位，早于 setDisks 就选不到成员。只在启动后第一次刷新生效。
    // 先 merger 后 mirror：镜像的主副本可以是"整个合并卷"，它要把合并卷的成员并进
    // 自己的成员列表，所以合并卷那套先落位（引擎、挂载点、策略），镜像再覆盖引擎。
    restoreMergerFromMeta();
    restoreMirrorFromMeta();

    // 共享根的下拉要在 m_disks 建好之后填：挂载点是它的唯一来源。
    fillDocsCombo();
}

// 盘位下面的彩线：哪些分区已经在某个阵列/合并卷里。
//
// 动机是实际会发生的错：先做了一份镜像（副本目录就在分区里，而分区本身
// 仍然是"已挂载、可写"，judge() 据此照放），再切到 mergerfs 时那两个分区
// 照样能被选中 —— 于是同一份数据既在镜像里又被合并卷算了一遍容量，而
// mergerfs 的删除会作用到镜像目录上。judge() 不该因此把它们判成"不可选"
// （镜像与合并卷本来就可以共用分区），但用户必须看得见"这块盘已经有主了"。
//
// 所以这里只画、只说明，不拦人。拦不拦是 judge() 的事，别把两件事混在一起。
void NasPage::refreshArrayMarks()
{
    if (!m_board) return;

    QStringList mountPoints;
    for (const NasBoardWidget::Disk &d : m_disks)
        if (!d.mountpoint.isEmpty()) mountPoints << d.mountpoint;

    // 缓存下来：共享页要拿它认"这批分区已经挂在哪儿"（adoptedMergerMount）。
    // 这里扫一次（读 /proc/<pid>/cmdline 与 /proc/mdstat），共享页再扫一次就是
    // 在同一次刷新里翻两遍 /proc —— 两次的结果会因为进程起止而不一致。
    m_arrays = m_ctl.existingArrays(mountPoints);

    // 同色 = 同一个阵列。黄色排第一（最常见的是"我做过了，忘了"），
    // 刻意不用主色青（那是"本次选中的成员"描边）也不用红（那是故障）。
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
                // mdadm 的成员是设备路径，mergerfs / 镜像的成员是挂载点
                if (d.device == m || (!d.mountpoint.isEmpty() && d.mountpoint == m)) {
                    hit = &d;
                    break;
                }
            }
            if (!hit) continue;      // 面板上没有这块盘（例如整盘上的 md 成员）
            marks.insert(hit->device, { col, a.note });
            if (!labels.contains(hit->label)) labels << hit->label;
        }
        // 一个成员都不在面板上：不分配颜色。图例里出现一条面板上根本看不到的
        // 颜色，只会让人对着盘位找一条不存在的线。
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
// 目录名只能说出"哪些挂载点有镜像"，主/副顺序与定时要靠 sidecar 的元数据，
// 所以这里读 existingArrays（③ 段已解析元数据），按主→副自动选中关联分区。
// 只做一次：之后用户手动改成员、改勾选，不该被一份上次保存的元数据悄悄覆盖。
//
// 底部 RAID 页是**单份视图**。未挂载的合并卷占了这一格时这里要让位：重挂 mergerfs
// 只有这一格那两条按钮（「重新挂载」挂回记录里的目录、「创建并挂载」挂①那一格填的
// 目录），镜像的同步在共享页有按钮，点它的盘位也会整组选上。
// 谁后跑谁赢是实测现象：机器上同时有镜像与合并卷时，镜像回填盖掉合并卷的回填，
// 界面显示成镜像（主/副选上、引擎 nasrs），未挂载的池没有入口，用户对着那两块盘
// 只能重新点一遍 —— 正是这次要修的"看不到已建立的关系"。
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

        // 主、副都要在面板上有盘位，才谈得上"自动选上"；只有一端、或同一块盘，
        // 回填出来的成员是假的，不如不填。
        QString pdev, sdev;
        QVector<QString> mergeDevs;
        for (const NasBoardWidget::Disk &d : m_disks) {
            if (d.mountpoint == a.primaryMount)   pdev = d.device;
            else if (d.mountpoint == a.secondaryMount) sdev = d.device;
        }
        // 主副本 = 合并卷的挂载点（整个合并目录当主副本）：回填成那套卷的
        // 全部成员盘。那套卷的挂载点不是分区挂载点，上面那轮找不到它。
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

        m_engine->setCurrentIndex(2);   // nasrs 镜像 RAID1
        m_volName->setText(a.name);
        // 常驻同步由 systemd 服务负责，界面不再恢复"每 5 分钟"那个开关。
        m_mirrorDeleteExtras->setChecked(a.deleteExtras);

        QVector<QString> members = mergeDevs;           // 主 → 副，顺序即成员序号
        if (members.isEmpty()) members << pdev;
        if (!members.contains(sdev)) members << sdev;
        m_board->setMembers(members);
        updateSummary();
        syncExportMode(members.size());
        setStatus(QString::fromUtf8("已自动载入镜像「%1」：主 %2 / 副 %3").arg(
            a.name,
            mergeDevs.isEmpty() ? pdev : QString::fromUtf8("%1（合并卷）").arg(a.primaryMount),
            sdev));
        return;   // 底部 RAID 页是单份视图，一次只回填一份
    }
}

// 启动后第一次刷新，把"已经建立过的 mergerfs 卷"回填进底部 RAID 页。
//
// 这一条是未挂载的卷唯一的重启入口。重启后进程与挂载表都没了（程序挂载走 pkexec，
// 从不写 fstab），面板上画得出彩线（检测读 xattr / fstab / sidecar），界面上却没有
// "接着用这一套"的地方：用户得自己一块块点盘位、自己找引擎、自己敲挂载点。而①
// 「并成一个目录」那一格必须是**真挂载点** —— 「创建并挂载」对着随机 vault-xxxx
// 推出来的空目录跑，卸载按钮也对着那个空目录，真挂载点从界面上碰不到。
// 「重新挂载」补上那一格装不下的那半边：它照记录挂，挂载点不是 /mnt 直接子目录
// （/data/merged 那种）时，①那一格填不出它，那一套卷挂回原处只有这一条路。
//
// 只回填一次（同 restoreMirrorFromMeta）：之后用户手动改成员与勾选，不该被启动时
// 读到的记录悄悄覆盖。引擎下拉的 setCurrentIndex 会触发 refresh() → refreshArrayMarks()，
// 它整份重写 m_arrays —— 所以先拷一份再用（同 selectExistingArrayFor 里那条）。
void NasPage::restoreMergerFromMeta()
{
    if (m_mergerRestoredDone) return;
    m_mergerRestoredDone = true;

    for (const Nas::ExistingArray &ref : m_arrays) {
        if (ref.engine != Nas::Engine::MergerFs) continue;
        const Nas::ExistingArray a = ref;          // 下面 setCurrentIndex 会重写 m_arrays
        if (a.members.size() < Nas::kMergerMinMembers) continue;

        // 全部 source 都要在面板上有盘位：只认到一半的话，挂上去的卷缺一支 source，
        // 界面却显示成"这套齐了" —— 那是骗人，不如不回填。挂载点要按宿主视角比
        // （容器里 lsblk 的挂载点带 /host 前缀，mergerfs 记录的宿主路径没有，
        // 同 adoptedMergerMount 那段）。
        QVector<QString> devs;
        for (const QString &mp : a.members) {
            const QString d = deviceForMountPoint(Container::hostViewPath(mp));
            if (d.isEmpty()) { devs.clear(); break; }
            devs << d;
        }
        if (devs.isEmpty()) continue;

        // ①「并成一个目录」这一格只收 /mnt 的直接子目录（validateMountPoint）。别人挂在
        // /data/merged 那种装不进来的形状：那格对着一个非法路径，「创建并挂载」会
        // 一路报"挂载目录不合法"。这一形状要挂回原处走「重新挂载」（照记录，不读
        // 那一格）。成员照回填（彩线与"整套选中"仍然成立），话要说清。
        const bool usable = Nas::validateMountPoint(a.name).isEmpty();

        // 策略按记录值选。记录值不在界面那三条里（pfrd/ep/xhtml…）就不动下拉：
        // 那三条都是实测过的，把"没得选"写成"选了 mfs"是说谎。
        for (int i = 0; i < m_policy->count(); ++i) {
            if (Nas::mergerPolicyOption(policyFromIndex(i)) == a.policyOption) {
                m_policy->setCurrentIndex(i);
                break;
            }
        }

        // ①「并成一个目录」（合并目录）与卷名由 updateSummary 里那条既有规则填：成员正好是
        // 某个 mergerfs 卷的全部 source 时，这一格沿用它的真挂载点（那条覆盖是有意
        // 的，它决定「卸载该目录」umount 谁）。这里不重复写一遍，只补 updateSummary
        // 给不了的两件事：引擎与策略（它只看成员，不看记录的策略值）。
        //
        // 占位标记必须**先于** setCurrentIndex：引擎一切换会走 onEngineChanged → refresh()，
        // refresh() 结尾跑镜像回填。镜像后跑会把这一格抢走（实测：机器上有镜像时，界面
        // 显示成镜像的主/副，未挂载的池又没有入口了 —— 正是这次要修的现象）。
        m_mergerTookView = true;
        m_board->setMembers(devs);
        m_engine->setCurrentIndex(1);   // mergerfs（下标口径见 engineFromIndex）
        updateSummary();
        syncExportMode(devs.size());
        // 挂载点装不进这一格时不能说"点「创建并挂载」重挂回它"：那格填的是别的目录，
        // 点下去挂的是**新**挂载点，不是它原来那个。这一句要点名「重新挂载」（它照
        // 记录挂回原处），话必须说清，否则用户以为两条都会回到原样，实际只有一条
        // 回得到，另一条是同一批分区多出一个入口。
        // 同一台机器上往往还有一份自研镜像（盘位共用是允许的）。这一格只有一份视图，
        // 占了它的必须是"没有别的入口"的那套：未挂载的合并卷只有这里能重挂，镜像的
        // 同步按钮在共享页，点它的盘位也会整组选上（selectExistingArrayFor）。所以
        // 这里不抢镜像，只把镜像的存在说出来，让它留在彩线与图例里。
        QString otherMirror;
        for (const Nas::ExistingArray &b : m_arrays)
            if (b.engine == Nas::Engine::MirrorRs) { otherMirror = b.note; break; }
        const QString leaf = a.name.section(QLatin1Char('/'), -1);
        // 两条重挂路都点名说：「重新挂载」挂回它记录的那个目录（策略照记录），
        // 「创建并挂载」挂①那一格现在填的目录（①已填成它时两条是同一个目录；
        // 装不进那一格的形状，只有「重新挂载」挂得了原处）。只说一条会让人以为
        // 另一条也能挂回原处。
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
        return;   // 底部 RAID 页是单份视图，一次只回填一套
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
//
// 为什么要有这一条：盘位上那条彩线只说明了"这块盘已经有主"，但用户点它的时候
// 想的是"接着调这套卷"。只选这一块，程序就会拿它单干（mergerfs 缺 source、
// 镜像缺另一半），而下拉框还停在上一个引擎 —— 用户得自己一块一块点回来、
// 再自己找是哪个引擎。这一步就是把这个来回省掉。
//
// mdadm 阵列不在这条里：它的成员在 judge 里是"已是 RAID 成员、不可选"，
// 把它们塞进选择只会让创建按钮看起来能做一件会毁阵列的事。
bool NasPage::selectExistingArrayFor(const QString &device)
{
    for (const Nas::ExistingArray &a : m_arrays) {
        if (a.engine == Nas::Engine::Mdadm) continue;
        bool hit = false;
        for (const QString &mp : a.members)
            if (deviceForMountPoint(mp) == device) { hit = true; break; }
        if (!hit) continue;

        // 必须先拷一份：下面 setCurrentIndex 会触发 refresh() → refreshArrayMarks()，
        // 而它整份重写 m_arrays —— 引用 a 在那之后就悬空了（实测崩在 QString::arg）。
        const Nas::ExistingArray arr = a;
        QVector<QString> sel = m_board->members();
        QStringList added;
        for (const QString &mp : arr.members) {
            const QString dev = deviceForMountPoint(mp);
            if (dev.isEmpty() || sel.contains(dev)) continue;   // 面板上没有这块盘 / 已选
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

// 选中的分区里只要有一个属于现存的 mergerfs 卷，mdadm 就不能选：
// mdadm --create 会写 superblock、抹掉这些分区上的文件系统 —— 而它们正被
// 那个合并目录当着 source 用。可选的只有 mergerfs（扩容）与 nasrs 镜像
// （把合并出来的目录复制到别的盘）。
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
        // 再点一次 = 拔出。成员顺序就是条带顺序，删中间一个会让后面的
        // 序号整体前移，所以这里必须整体重发而不是就地清空。
        m.removeAt(i);
        m_board->setMembers(m);
        updateSummary();
        syncExportMode(m.size());
        setStatus(QString("%1 已移出阵列（其余盘条带序号已前移）").arg(device));
        return;
    }

    // 上限：mdadm 走内核，理论很宽；这里按常见控制器给 8，
    // 超过 8 路的条带任一盘故障即整卷失效，收益早就不对了。
    // 话里不写"RAID0"：这一格现在是 mergerfs，它没有条带，任一盘故障只丢
    // 那块盘上的文件。写 RAID0 会让用户以为 mergerfs 也是"坏一块全完"。
    if (m.size() >= 8) {
        setStatus("最多 8 个成员；盘再多也不建议继续加", true);
        return;
    }

    // 点中的是已入卷的分区：先按"整套选中"处理（见 selectExistingArrayFor）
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
    // 已入卷的分区在别的引擎下会被判"不可选"（例如 mdadm 眼里的已挂载分区）。
    // 这时点它不该只回一句拒绝 —— 用户的意图是"接着调这一套"，先试试把那套
    // 整组选中并把引擎切过去。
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

    // members() 是有序的：下标即条带序号，绝不能在这里排序或去重
    const QVector<QString> chosen = m_board->members();

    // 镜像有一个特殊组合：选中的是某个 mergerfs 卷的**全部**成员，另外还有
    // 卷外的盘。这时那个合并卷在镜像里算**一个**成员 —— 主副本 = 合并挂载点
    // 本身（A+B 的合并内容整份同步到 C），而不是某一成员的挂载点。
    // 折叠之后成员数才是 2（一主一备）；不折叠的话 A+B+C 会被当成 3 个成员，
    // 创建按钮永远点不亮 —— 用户看到的"要么扩容、要么镜像"就断在镜像这头。
    QString mergePrimary;         // 合并卷挂载点；空 = 这次不折叠
    QString mergeRep;             // 代表盘（成员数/同盘判定用它，仍必须是 /dev/x）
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
            // 卷外还得有盘，否则折叠完只剩一个成员（1 个没有副本）
            bool extra = false;
            for (const QString &d : chosen)
                if (!devs.contains(d)) { extra = true; break; }
            if (!extra) continue;
            mergePrimary = a.name;
            mergeRep = devs.first();
            for (const QString &d : devs) mergedDevs.insert(d);
            break;   // 一次只折叠一套
        }
    }

    for (const QString &dev : chosen) {
        if (dev.isEmpty()) continue;
        if (!mergedDevs.isEmpty() && mergedDevs.contains(dev) && dev != mergeRep)
            continue;   // 其余成员并进代表那一条
        Nas::Member m;
        m.device = dev;
        for (const NasBoardWidget::Disk &d : m_disks) {
            if (d.device != dev) continue;
            m.capacity = d.freeBytes > 0 ? d.freeBytes : d.bytes;
            break;
        }
        if (plan.engine == Nas::Engine::MergerFs) {
            // mergerfs 的 source 就是分区**已有的挂载点**：不建文件、不碰分区。
            // 没挂载就没有 source —— 这也是这一路线对"已挂载"的判定与 mdadm
            // 完全相反的原因（见 nasmodel.cpp::judge）。
            m.kind = Nas::MemberKind::SourceDir;
            for (const NasBoardWidget::Disk &d : m_disks)
                if (d.device == dev) m.filePath = d.mountpoint;
        } else if (plan.engine == Nas::Engine::MirrorRs) {
            // 镜像目录同样落在挂载点里，由模型层拼（它顺手处理了卷名清洗与
            // "挂载点为空就返回空串"）。这里不自己拼字符串：拼法有两份，
            // 迟早和创建/同步那几处对不上，而对不上的表现是"同步的是另一个目录"。
            m.kind = Nas::MemberKind::MirrorDir;
            if (!mergePrimary.isEmpty() && dev == mergeRep)
                m.filePath = mergePrimary;   // 整个合并目录当主副本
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

// 按成员数刷新导出区。核心是那条跳变判断：
// 只有「上一帧 >1 且这一帧 ==1」才自动切到 SMB。
// 写成「当前 ==1 就切」是错的 —— 那样连改引擎下拉框（成员数不变）
// 都会把用户显式选好的 iSCSI 翻成 SMB，等于跟用户抢方向盘。
void NasPage::syncExportMode(int memberCount)
{
    // 本函数内部会 setChecked，触发 buttonToggled -> 又回到这里。加一层
    // 再入保护，保证一次用户/成员变化只重算一遍。
    if (m_syncingExportMode) return;
    m_syncingExportMode = true;
    struct G { bool &f; ~G(){ f = false; } } guard{ m_syncingExportMode };

    // 三条路线的出口各不相同，先把引擎算出来再谈成员数：
    //   mdadm    块设备 → iSCSI；单分区也能直接共享它的挂载点
    //   mergerfs 目录 → 只有 SMB 与"挂到 /mnt 的目录"，没有块设备可导 iSCSI
    //   镜像     目录 → 只有 SMB
    const Nas::Engine eng = engineFromIndex(m_engine->currentIndex());
    const bool mirror = eng == Nas::Engine::MirrorRs;
    const bool merger = eng == Nas::Engine::MergerFs;

    // 两个出口的合法成员数各不相同，这是本函数唯一真正的规则来源：
    //   iSCSI  ≥1 且只属于 mdadm —— 块级，单盘也能导（只是没条带）
    //   SMB    mdadm 要正好 1；两条目录路线恒真 —— 文件级，Samba 不跨盘条带
    // 「挂到目录」不再是出口：它是 mergerfs 自己的动作，在「RAID 带区卷」页里，
    // 这里不再参与三选一，也就没有"点不动的那一格"了。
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

    // 成员数或引擎变化可能让当前选中的出口失效，此时回落到本引擎下总是合法的那条：
    // 两条目录路线回 SMB（mergerfs 的 SMB 永远说得通），mdadm 回 iSCSI。
    const auto fallback = [this, eng] {
        if (eng == Nas::Engine::Mdadm) m_modeIscsi->setChecked(true);
        else                           m_modeSmb->setChecked(true);
    };
    if (!iscsiAllowed && m_modeIscsi->isChecked())   fallback();
    if (!smbAllowed && m_modeSmb->isChecked())   fallback();

    // 只有"从多盘掉到 1 盘"时主动建议 SMB，不做每敲一下都跳；
    // 用户手动选过别的就不抢。镜像不参与：它没有得选。
    const bool droppedToOne = (memberCount == 1 && m_lastMemberCount > 1);
    if (!mirror && smbAllowed && droppedToOne && !m_modeSmb->isChecked()) {
        m_modeSmb->setChecked(true);
        setStatus("只剩 1 个分区，已切到 SMB 文件共享（可手动切回别的出口）");
    }

    // 提示语按当前引擎与成员数说明"还能选哪些"，而不是只说选中的那个
    if (mirror)
        m_modeHint->setText(QString::fromUtf8(
            "镜像引擎：出口只有 SMB —— 它给的是目录，不是块设备。"
            "两份目录与「访问哪一份」在「RAID 带区卷」页"));
    else if (merger)
        m_modeHint->setText(QString());   // merger 不需要这段长解释，留着会把下面控件挤走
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

    // 出口显隐 + 按钮文案
    const bool smb = m_modeSmb->isChecked();
    m_mirrorBox->setVisible(mirror);
    m_mergerBox->setVisible(merger && memberCount >= 2);
    // 阵列区（名称 / 条带 / 写入策略 / 两份目录与同步）：真在拼阵列时才出现。
    // 镜像永远要（两份目录和名字是它的定义）；其余引擎只有 ≥2 个成员才有
    // 阵列 —— 单分区是直接导出那个分区，没有"拼"这一步，就不该有名字栏。
    m_arrayBox->setVisible(mirror || memberCount >= 2);
    // 阵列区藏起来时给一句"为什么这里空着"，别让标签页看起来像没做完。
    if (m_raidHint) m_raidHint->setVisible(!m_arrayBox->isVisible());
    // 条带粒度只对 mdadm 有意义；mergerfs 不条带，它那行是写入策略。
    m_arrayForm->setRowVisible(1, eng == Nas::Engine::Mdadm && memberCount >= 2);
    m_arrayForm->setRowVisible(2, merger && memberCount >= 2);
    // iSCSI 框现在真的只有 iSCSI 的事了（IQN / 监听地址 / 匿名 ACL）。
    m_iscsiBox->setVisible(!smb && !mirror && !merger);
    m_smbBox->setVisible(smb);
    m_smbWarn->setVisible(smb);
    // 合并目录：mergerfs 且 ≥2 个成员时出现在「RAID 带区卷」页
    m_fsBox->setVisible(merger && memberCount >= 2);
    // 那条"装包补不了的"说明按出口过滤（configfs / target 模块只有 iSCSI 用得着），
    // 所以换出口就要重算一次，不能等下一次整页刷新。
    refreshBlockNote();
    m_exportBtn->setText(smb ? "② 导出 SMB 共享" : "② 导出 iSCSI");
    // 「②」的可用条件：有成员就允许点。之前唯一的开关藏在 onAllFinished 里、
    // 判据是"已经成功导过 iSCSI"，于是纯 SMB 与纯镜像的用法永远点不动它 ——
    // 那两个出口连 IQN 都没有。缺什么（Samba 没装、目录不存在、IQN 非法）
    // 由各自的出口给出具体错误，比把按钮一直灰着说得更清楚。
    m_exportBtn->setEnabled(memberCount >= 1);
    // 「设 Samba 密码」只有"需账号密码"的 SMB 共享才有这回事：匿名共享没有账号可设。
    if (m_smbPassBtn)
        m_smbPassBtn->setVisible(smb
            && Nas::SmbAuth(m_smbAuth->currentData().toInt()) == Nas::SmbAuth::Password);

    // SMB 表单预填：只在没被用户改过时填默认值，别覆盖用户输入
    //
    // mergerfs 且 ≥2 个成员时**不预填**：那一格的共享路径与共享名都由合并目录
    // 推（refreshMergerBox）。在这里按"第一个成员"预填，等于先把名字写成某个
    // 分区的挂载点名（本机实测 "vol1"），随后路径被改成合并目录 /mnt/vault-6585，
    // 名字与路径各说各话 —— 用户在 smb.conf 里看到的是 [vol1] 指向合并目录。
    // 单分区的 mergerfs（<2 个成员）没有合并目录这回事，照旧按分区预填。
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
    // merger 且选了两块盘时，若名字还空着就预填一个卷名（已有卷的叶子，没有就随机）：
    // 卷名只用来命名 SMB 共享，挂载路径归①「并成一个目录」那一格，两者不再互相推导。
    // 只在空时填、只在 merger 下填 —— 不覆盖用户输入、不干扰 mdadm/镜像。
    //
    // **已挂载的卷优先于随机名**：这批分区正好是某个 mergerfs 卷的全部成员时，
    // 沿用那个真挂载点，卷名用它的叶子，于是共享名与目录名对得上（共享页探针抓过
    // "共享名与目录名不是同一个"）。随机名是"还没挂的目录名"，它回答不了
    // "这台机器上 mergerfs 挂在哪"—— 重启后卷每轮换一个名，共享页的共享路径
    // 指向一个不存在的目录，点② 只会报"不存在"（本机实测）。
    m_adoptedMount = (merger && memberCount >= 2) ? adoptedMergerMount() : QString();
    if (merger && memberCount >= 2) {
        // 这一格只收 /mnt 的直接子目录，所以"能沿用"要求真挂载点是那个形状。
        // /data/merged 这种（别人挂的）装不进来：那时装载/卸载都谈不上，只把
        // 真路径喂给共享页，挂载格保持用户填的那个。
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
        // 挂载点这一格跟着真挂载点走（这里覆盖用户输入是有意的）：它决定
        // 「卸载该目录」umount 谁。指向凭空推的 /mnt/<随机名>，卸载按钮对着一个
        // 没挂过的空目录，真挂载点从界面上卸不掉。
        // 没有可沿用的挂载点时，只在**这一格空着**时预填一次：不覆盖用户打过的字
        // （自定义的合并目录名就是这一格，被名称盖掉等于把自定义抹掉）。
        // 预填的是写死的 /mnt/mfs（Nas::kMergerDefaultMount），不是 "/mnt/" + 卷名：
        // 卷名默认是随机 vault-xxxx，推出来的目录每启动一次换一个名字，而这一格是
        // 卸载目标与共享路径的唯一来源 —— 跟着随机名走，界面上摆的就是一个这轮
        // 不存在的空目录。固定名对用户是零代价（名字他自己填），对界面是让三条链
        // 落在一个说得出的地方。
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

// SMB 的红字警告。刻意「不过度报警」：正常配置只说清授予了什么权限，
// 不做每敲一个字都变红那种，否则用户会无视所有警告。
void NasPage::refreshSmbWarning()
{
    if (!m_smbBox || !m_smbBox->isVisible()) {
        m_smbWarn->clear();
        m_smbWarn->setVisible(false);   // 空标签照旧占一行高（18px），藏掉才不占
        syncTabHeight();
        return;
    }

    const int authIdx = m_smbAuth->currentData().toInt();
    const Nas::SmbAuth auth = Nas::SmbAuth(authIdx);
    const QString path = m_smbPath->text();
    // 用 refresh() 时算好的那一份。这里不重算：
    // 本函数由每次按键触发，重读挂载表既浪费，也可能与
    // 面板的可用性判定给出不同答案。
    const QStringList &sysMounts = m_sysMounts;

    // 纯文本（见构造函数里 m_smbWarn 的注释）：行内 <b> 撤掉，整行已经是红的。
    QStringList msgs;
    if (auth == Nas::SmbAuth::GuestRW)
        msgs << "匿名可写：局域网内任何设备无需密码即可写入、删除这里的文件。";
    else if (auth == Nas::SmbAuth::GuestRO)
        msgs << "匿名只读：局域网内任何设备都能浏览并下载，无需密码。";
    // 需密码 + 可写 原来这里有一句"记得先 smbpasswd -a"。删掉了：那是一条
    // 条件提醒，不是异常，占一整行红字只让人紧张。真缺密码这件事现在由 ②
    // 的脚本查出来，查到了当场问"现在设一个吗"，不需要用户记命令。

    if (Nas::isRiskySharePath(path, sysMounts))
        msgs << QString("路径 %1 命中系统或家目录挂载点，会暴露不该暴露的内容。")
                    .arg(path.isEmpty() ? "(空)" : path);

    const QString nameErr = Nas::validateShareName(m_smbName->text());
    if (!nameErr.isEmpty()) msgs << QString("共享名：%1").arg(nameErr);
    const QString pathErr = Nas::validateSharePath(path);
    if (!pathErr.isEmpty()) msgs << QString("路径：%1").arg(pathErr);

    // 主配置缺 include 那一行时，② 的计划里带两步：备份主配置、把索引的
    // include 加进 [global]。这一条要在点② **之前**露出来：改的是这台机器
    // 上所有共享的入口，用户得知道自己马上要点的是这个，而不是在填共享。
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
    // 多条合并成一行话、用「｜」分隔，不用 \n：纯文本里有 \n 时 minimumSizeHint
    // 是整句话的宽度（本页 m_status 那段就是为这个写的），会把整页最小宽度顶爆，
    // 而这页的横条按设计是关着的，多出来的部分右边直接裁掉。折行交给 wordwrap
    // 按实际宽度做 —— 宽度够就是一行，窄了才变成两三行。
    m_smbWarn->setText(QString::fromUtf8("⚠ ") + msgs.join(QString::fromUtf8(" ｜ ")));
    setRole(m_smbWarn, "bad");   // 换 role 要重新 polish，见 setRole 上的注释
    m_smbWarn->setVisible(true);
    syncTabHeight();
}

void NasPage::updateSummary()
{
    const Nas::Plan plan = currentPlan();
    const Nas::ArrayInfo info = Nas::evaluateArray(plan);
    // 容量与告警由画板底部的汇总条显示（drawSummary 里同样调 evaluateArray），
    // 这里不再放第二个 QLabel —— 曾经两个都显示 info.note，同样的话出现两遍。
    //
    // 镜像的成员数是定义的一部分（一主一备），不是偏好：1 个没有副本、
    // 3 个以上语义未定（谁是主、坏了顶哪份），所以按钮在这里就卡住，
    // 而不是等用户填完名字、按过确认之后才告诉他数量不对。
    // mergerfs 的下限是 2：1 个 source 就是直连单盘，没有"合并"这件事。
    bool canCreate = info.members >= 1 && !plan.volumeName.isEmpty();
    if (plan.engine == Nas::Engine::MirrorRs)
        canCreate = info.members == Nas::kMirrorMembers && !plan.volumeName.isEmpty();
    if (plan.engine == Nas::Engine::MergerFs)
        canCreate = info.members >= Nas::kMergerMinMembers && !plan.volumeName.isEmpty();
    m_createBtn->setEnabled(canCreate);
    // mergerfs 下把「① 创建阵列」整条收起来：它这一条只建那个空目录，不挂任何东西，
    // 而「创建并挂载」那一条把建目录与挂载合成一次授权、一次点完。留着它，用户在
    // mergerfs 页上会看到两个动作，第一个点完只多一个空目录（还得再点第二个才有
    // 东西），第二个又已经把第一件事一并做掉了 —— 一条"半个动作"的按钮摆在这儿
    // 只会让人点完发现没挂上。mdadm 与镜像各自还需要它（建阵列 / 建两份目录），
    // 所以按引擎藏、不删：QTabWidget 之外没有按页显隐的坑，这一条只跟引擎走。
    m_createBtn->setVisible(plan.engine != Nas::Engine::MergerFs);

    // 选择里带上合并卷的成员时，mdadm 那一项禁掉（理由见 mdadmAllowedForSelection）。
    // 引擎正好停在 mdadm 就先切到 mergerfs —— 不能让界面停在一个已经禁用的
    // 选项上，那样用户点"创建阵列"做的正是我们刚禁止的事。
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
        // 这句话要放在 setCurrentIndex 之后：切引擎会 refresh()，而 refresh()
        // 结尾会把状态栏改成"已枚举 N 个设备"，先说就被它盖掉了。
        setStatus(QString::fromUtf8("这些分区已经在合并卷里：mdadm 会抹掉它们，"
                                    "已切到 mergerfs（扩容）—— 或改用 nasrs 镜像复制到别的盘。"),
                  true);
        return;   // 切引擎会 refresh()，本帧余下的计算作废
    }

    syncTabHeight();
}

// 标签页的高度按当前页算（PageSizedTabWidget）。高度是布局量出来的，页内显隐
// 一变 sizeHint 就变，布局不会自己重新量 —— 必须显式通知它。挂在刷新链的末端：
// 这条链的终点（updateSummary / syncExportMode）覆盖所有改显隐与折行的入口，
// 不用在每个 setter 后面各补一句。
void NasPage::syncTabHeight()
{
    if (!m_tabs) return;
    // m_tabs 只由本页的构造函数创建成 PageSizedTabWidget，这一眼就能看全，
    // 所以用静态转换而不是 dynamic_cast（后者在 offscreen 探针里也一样成立，
    // 但写出来像是"这里可能有别的类型"，而这里没有）。
    static_cast<PageSizedTabWidget *>(m_tabs)->syncToCurrentPage();
    m_tabs->updateGeometry();
}

QVector<NasController::Step>
NasPage::confirmSteps(const QVector<NasController::Step> &steps, const QString &title)
{
    if (steps.isEmpty()) return steps;

    // 只列**步骤**，不列命令行。
    // 早先这里把每条 argv 全摊开（包括 SELinux 那段 sh -c 脚本），真机上对话框
    // 高到把按钮挤出屏幕 —— 按钮看不见的确认框等于没有。命令原文不是没地方看：
    // 执行时 run() 会把 program+args 逐条写进「日志」页，出问题去那里查。
    // 合成一条提权脚本的步（subs 非空）逐条摊开子步骤，标题里数的是子步骤数，
    // 不是脚本条数 —— 不然列表 7 行、标题写"1 条"，用户会以为程序在撒谎。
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
        // 这里进的是 QMessageBox 的纯文本，写 **加粗** 只会让用户看见两颗星，
        // 反而把这句最要紧的话弄脏了。
        text += "\n\n其中含「破坏性」操作，可能不可逆。";
        const auto ret = QMessageBox::warning(this, "确认执行", text,
                                              QMessageBox::Yes | QMessageBox::No,
                                              QMessageBox::No);
        if (ret != QMessageBox::Yes) return {};

        // 第二道闸：手输名字。RAID 建错盘是救不回来的，
        // 让"手滑回车"这一类失误在这里断掉。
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
    // 建阵列要的是**引擎本身**。configfs 和内核 target 模块是导出 iSCSI 才
    // 需要的，原先一并挡在这里，会出现"两个按钮都点不动，理由却是 iSCSI 的
    // 前置条件"这种八竿子打不着的提示。
    if (plan.engine == Nas::Engine::Mdadm && !m_env.mdadm) {
        setStatus("缺 mdadm，建不了内核阵列（用页顶的一键安装）", true);
        return;
    }

    // mergerfs 到不了这里：「① 创建阵列」这一条在 mergerfs 下是藏起来的
    // （updateSummary 按引擎隐），它原来在这儿做的事（建那个合并目录）现在在
    // 「创建并挂载」那一条命令里一次做完（建目录 + 挂载合成一条、一次授权），
    // mergerDirs 那套守卫跟着搬去 onMountFsClicked，这里不再守第二遍。
    // 留着这条守卫等于把同一套判据写在两个入口，两处迟早对"缺什么"给出不同答案。

    m_pendingConfirmName  = plan.volumeName;
    m_pendingConfirmLabel = QString::fromUtf8("卷名");   // 显式写：不让上一次 SMB 导出的"共享名"留在这儿

    QVector<NasController::Step> steps;
    if (plan.engine == Nas::Engine::MirrorRs) {
        // 镜像这条路在这里只做一件事：建两个目录。它不抹任何东西，所以
        // 上面那些"会抹分区"的守卫一条都不适用（mdadm 的、losetup 的都不是）。
        // 守卫用的是 mirrorDirs —— 和「同步」「查询」同一套，三处不会各说各话。
        QString p, s, why;
        if (!mirrorDirs(&p, &s, &why)) { setStatus(why, true); return; }
        steps = m_ctl.planMirrorCreate(plan, true);   // 服务总是自动同步；meta 里记 auto_sync=true
        if (steps.isEmpty()) {
            setStatus("生成建目录命令失败（卷名或路径不合法）", true);
            return;
        }
        const QVector<NasController::Step> go =
            confirmSteps(steps, QString::fromUtf8("创建镜像阵列（建两个副本目录）"));
        if (go.isEmpty()) return;
        m_pendingRun = RunKind::MirrorCreate;   // 建目录 + 登记元数据，完成时给一条点名卷的说明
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
    // 两个出口，跟着当前单选走。合并目录那个动作不在这儿了 ——
    // 它是 mergerfs 自己的事，按钮在「RAID 带区卷」页里。
    if (m_modeSmb->isChecked()) exportSmb();
    else                        exportIscsi();
}

// 导出 SMB 共享。这条路径**不会**碰分区上的数据，风险全在"暴露范围"，
// 所以护栏集中在：环境是否齐备、共享名/路径是否合法、是否命中敏感路径、
// 是否匿名可写。密码永远不在这条链里改（不含 smbpasswd）。
void NasPage::exportSmb()
{
    if (!m_env.readyForSmb()) {
        QStringList need;
        if (!m_env.smbd) {
            // 装法的措辞按本机认出的包管理器走。写死 apt 是本机实测出来的坑：
            // 这台 openEuler 只有 dnf，提示"apt install samba"等于给一条跑不通的命令。
            const QString mgr = Nas::pkgManagerName(m_env.pkg);
            need << (mgr.isEmpty()
                ? QString::fromUtf8("smbd（Samba 没装，用系统的包管理器装 samba 包）")
                : QString::fromUtf8("smbd（先装 Samba：%1 install samba）").arg(mgr));
        }
        if (!m_env.testparm)   need << "testparm（smbclient 包里，用来校验配置）";
        if (!m_env.smbService) need << QString::fromUtf8(
            "Samba 的 systemd 单元（smbd.service 与 smb.service 都没找到）");
        // 主配置读不到是硬挡：程序不知道往哪儿加 include 那一行。缺 include
        // 本身不挡 —— ② 的计划里带补那一步（界面先说明，逐条确认）。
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

    // 路径必须真的存在且是目录，否则共享出去是个死链接
    QFileInfo fi(path);
    if (!fi.exists())          { setStatus(QString("%1 不存在").arg(path), true); return; }
    if (!fi.isDir())           { setStatus(QString("%1 不是目录").arg(path), true); return; }

    const Nas::SmbAuth auth = Nas::SmbAuth(m_smbAuth->currentData().toInt());
    const QString user = m_smbUser->text().trimmed();
    // 需密码模式必须有映射用户：Samba 无法把匿名请求映射到"没有的用户"
    if (auth == Nas::SmbAuth::Password && user.isEmpty()) {
        setStatus("需密码模式必须指定映射用户", true);
        return;
    }
    if (user.isEmpty() || user == "root") {
        setStatus("映射用户不能为空或 root：那会让访客以 root 权限读写文件", true);
        return;
    }

    // 敏感路径 / 匿名可写：单独一道强确认，不能只靠那条常驻警告。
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

    // 主配置缺 include 那两步是破坏性的（改的是整机共享配置），会走手输核对：
    // 核对的是共享名，不是卷名 —— SMB 这条路全程和卷名无关。
    m_pendingConfirmName  = name;
    m_pendingConfirmLabel = QString::fromUtf8("共享名");

    const QVector<NasController::Step> go =
        confirmSteps(steps, QString("导出 SMB 共享 \\\\主机\\%1  →  %2").arg(name, path));
    if (go.isEmpty()) return;
    m_currentSmbShare = name;
    m_pendingSmbShare = name;
    m_pendingSmbPath  = path;
    m_pendingSmbUser  = user;   // pdbedit 的结果按这个账号核对
    m_pendingRun = RunKind::SmbExport;   // 完成时点名共享，失败时弹诊断框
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

// 缺 Samba 密码时就地问、当场设。密码进子进程 stdin，不进 argv / 日志。
// 两次输入必须一致：打错的密码比没有密码更难查（用户会以为客户端有问题）。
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
    // 不再过 confirmSteps：这条链只有 `pkexec smbpasswd -s -a <user>`，没有路径、
    // 没有删除，给谁设、密码是什么已经在上面两个框里明确问过了。再摆一张
    // "将依次执行 1 条命令" 的确认框，只会把人训练成闭眼点"是"。
    m_pendingSmbUser = user;
    m_pendingRun = RunKind::SmbPasswd;
    runPrivPlan(steps, privLabel(steps));
}

void NasPage::exportIscsi()
{
    const Nas::Plan plan = currentPlan();
    if (plan.volumeName.isEmpty()) { setStatus("先填名称", true); return; }

    // targetcli 不在就注定失败（modprobe 那几步倒是能过），在这里说清楚比
    // 让进程 FailedToStart 好。**不**在这里挡 configfs：python-rtslib 启动时
    // 会自己把 /sys/kernel/config 挂上，挡在门口反而拦住了一本来能成的导出。
    // configfs / target 模块的情况由导出页那条说明提示，不挡路。
    if (!m_env.targetCli) {
        setStatus("缺 targetcli，导不了 iSCSI（用页顶的一键安装）", true);
        return;
    }

    const QString iqn = m_iqn->text().trimmed();
    if (iqn.isEmpty()) { setStatus("IQN 不能为空", true); return; }

    // 监听地址：空 = targetcli 默认建 0.0.0.0:3260 的 portal，等于全网开放。
    // 这里不放行，要求显式填写或显式确认。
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
    // 导出对象取决于引擎：
    //   mdadm    → /dev/md-<卷名>（mdadm --create 建出来的就是这个名字）
    //   mergerfs → 一个目录，没有块设备，没有 LUN 可导 —— 这里必须明说，
    //              不能拿 source 路径冒充块设备（自研 RAID0 那条曾想这么接 loop）
    //   镜像     → 同上，两份都是目录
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
    // SMB 与 iSCSI 共用这一个撤销按钮：按最近一次导出的类型分派。
    // 判据用 m_currentSmbShare 是否非空，而不是看单选按钮 ——
    // 用户可能导出 SMB 后又把单选切回 iSCSI，那时该撤销的仍是 SMB。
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
    if (index == 0) m_lastStepOut.clear();   // 新一批开始：上一批的输出不许留在这儿
    if (!ok) m_lastStepFail = output.trimmed();
    else m_lastStepOut = output;             // 成功步的输出也要留：SMB 那条 pdbedit 的
                                             // 结果就是从这儿读的（见 onAllFinished）
    setStatus(QString("步骤 %1：%2").arg(index + 1).arg(ok ? "完成" : "失败"), !ok);
}

// 把失败输出翻成一句"疑似原因"。创建镜像与挂载 mergerfs 共用这一份判据 ——
// 分开写必漂（本文件已因"两处各说各话"吃过几次亏）。
QString NasPage::failureDiagnosis(const QString &out) const
{
    // 提权走 sudo，所以这一格只说 sudo 会说的话。**不要再写 pkexec 的分支**：本程序
    // 已经不调 pkexec（它自己起文本 agent 要 /dev/tty，非桌面会话里必挂，见
    // nascontroller.cpp privPrefix 的注释），留一条永远不触发、还把人的注意力引向
    // 一个用不到的工具，比不写更糟。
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
    // 注意这里**不再**是「②」的唯一开关：判据是 m_currentIqn 非空，而 SMB
    // 与镜像这条流压根没有 IQN，于是原来的写法让 ② 在纯 SMB 用法下永远是灰的
    // —— 只有先成功导一次 iSCSI，② 才会亮。真正的开关在 syncExportMode：
    // 有成员就允许点，具体缺什么由 exportSmb / exportIscsi 自己给出逐条错误。
    if (m_createBtn && !m_currentIqn.isEmpty())
        m_exportBtn->setEnabled(true);

    if (kind == RunKind::MirrorSync) {
        if (success) {
            // 同步进程自己说"拷完了"不算数，回查一次两份的差值再说"已一致"。
            // 多扫一遍目录的代价换来的是：这句话不是承诺，是实测。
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
        // 建目录那步过去只报一句笼统"完成"，用户分不清建了什么、算不算成了。
        // 这里点名卷与两端目录，并说清"重开本页会自动选中盘位"，创建这件事才有落点。
        const QString vol = m_volName->text().trimmed();
        if (success)
            setStatus(QString::fromUtf8("✅ 已创建镜像「%1」：建好两个目录并登记了元数据，"
                                        "重开本页会自动选中主/副盘位。要拷数据请点「同步到副本」。")
                      .arg(vol));
        else {
            setStatus(QString::fromUtf8("❌ 创建镜像「%1」没完成").arg(vol), true);
            // 建目录那步走 pkexec 提权，最容易在这里断。失败必须弹窗说清"到哪一步、
            // 疑似为什么"，光靠状态栏那句会被忽略 —— 尤其第一次用的人不知道要授权。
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

    // MergerCreate 那一段已删：mergerfs 没有"只建目录、不挂载"这一步了。建目录在
    // 「创建并挂载」那条命令里跟挂载一起做完（一次授权），所以「建好目录了，下一步
    // 去挂载」这句说明在原处是一句误导 —— 点完那条命令，目录和挂载一起成了。

    // ② 导出 SMB：一条提权脚本里 7 条命令，一次授权。失败要说清"到哪一步"，
    // 因为 set -e 的语义是"任一条断，后面的不跑" —— 主配置/片段可能只改到一半，
    // 而那条备份文件正是恢复的入口。
    if (kind == RunKind::SmbExport) {
        const QString share = m_pendingSmbShare;
        if (success) {
            setStatus(QString::fromUtf8("✅ 已导出共享 %1 → %2。从局域网用 \\\\本机\\%1 打开。")
                          .arg(share, m_pendingSmbPath), false);
            // 最后那条 pdbedit -L 的输出：一行一个 Samba 账号（`用户:uid:...`）。
            // 只在"本地 tdbsam 读得到"时下结论；ldap/winbind/AD/读不到 → 不猜。
            // 查到账号不在，就当场问一句"现在设一个吗" —— 不让用户去开终端敲
            // smbpasswd。设密码的整条流程就在本页，见 askSambaPassword。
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
            // 两步：设密码 → 用这个密码在本机登录一次。分清是哪一步断的：
            // 「设了但登不上」和「根本没设上」对用户是两种完全不同的下一步。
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
            m_currentSmbShare.clear();   // 撤销成功就没有这个共享了，撤销按钮不该再能点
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

    // Jellyfin 起停：这一条只有一条 systemctl，成功与失败都说点名的事。
    // 停止那条要说"开机自启还开着"—— 只说"已停止"会让人以为重启后它也停了。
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

    // jellyfin 能不能读这个目录。答话的是 jellyfin 自己的身份（su + test -r），
    // 不是从权限模式推的 —— jellyfin 属于哪些组不是能从模式算出来的（见
    // planJellyfinReadCheck 的注释：本机 vol3 的媒体文件正是这种）。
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
                    .arg(port)                              // 数字与字符串不能混在同一次多参数 .arg 里
                    .arg(failureDiagnosis(m_lastStepFail))
                    .arg(m_lastStepFail.isEmpty() ? QString::fromUtf8("（无输出）") : m_lastStepFail));
        }
        return;
    }

    if (kind == RunKind::JellyfinCheck) {
        const QString path = m_pendingJellyfinPath;
        const QString out = success ? m_lastStepOut : m_lastStepFail;
        const bool canRead = out.contains("CANREAD") && !out.contains("CANNOTREAD");
        // ls -ld 那行是"读不到"时唯一能看懂的一行（属主/组/模式都在里面）。
        QString modeLine;
        const QStringList outs = out.split(QChar('\n'), Qt::SkipEmptyParts);
        for (const QString &l : outs)
            if (l.contains(path)) { modeLine = l; break; }

        if (!success) {
            setStatus(QString::fromUtf8("❌ 检查 %1 没跑完（授权被拒？jellyfin 用户不存在？）")
                      .arg(path), true);
        } else if (out.contains("MISSING")) {
            // 目录还没有。这不是"读不到"：建目录是安装那一步的事，读检只负责说
            // 现状。把两句分开，用户才不会以为权限有问题。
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

    // 网页文档服务：完成时点名"哪个目录、哪个端口"，并说清这一版没有认证。
    // 徽标在这里重新问一次 systemd —— 那批命令退出码 0 只意味着 is-active 那条
    // 当时过了，重开页面时它未必还在跑（别人会 systemctl）。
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
                               "局域网里换成 本机IP:%2。\n这一版没有认证：同网段知道端口的人"
                               "就能读写这个目录。上传落盘的文件属主是 root。")
                       .arg(m_pendingDocsRoot).arg(m_pendingDocsPort);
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

    // 通用"完成/中途失败"只给没有被上面任一条点名处理的动作兜底，否则会把
    // 镜像与 mergerfs 那句"点名了什么"的具体说明盖掉（曾经就是被它盖掉的）。
    if (kind == RunKind::None)
        setStatus(success ? "完成" : "中途失败，后面的步骤已跳过", !success);
    refresh();
}

void NasPage::setStatus(const QString &text, bool bad)
{
    m_statusText = text;
    // 原文进 tooltip：省略掉的尾巴必须有个地方能看全，否则"确认了什么"就丢了
    m_status->setToolTip(text);
    m_status->setStyleSheet(bad ? ("color:" + Theme::bad().name()) : QString());
    refitStatus();
}

// 状态栏按当前可用宽度做省略。为什么不在 setText 时就算了：那一刻标签的宽度
// 还是上一次的（布局还没跑），量出来的可用宽度是错的 —— 所以挂在自己的
// Resize 上，宽度落定之后再算。
void NasPage::refitStatus()
{
    if (!m_status || m_statusFitting) return;
    m_statusFitting = true;
    struct G { bool &f; ~G(){ f = false; } } guard{ m_statusFitting };

    // 留 2px 余量：省略号算窄了一丁点就会刚好放不下，反而一个字符都不显示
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
        return false;   // 不是拦下这个事件，只是跟着重算
    }
    return QWidget::eventFilter(watched, e);
}

// 说明标签的宽度上限。**这页没有横滚动条**（构造里刻意关掉的），所以标签的整句
// 宽度会顶成整页的最小宽：带 wordWrap 的 QLabel，sizeHint 在第一次布局时按
// "未折行的整句话"算（那一刻它还没有宽度），QTabWidget 的 sizeHint 取各页最大值，
// 布局再把这条 sizeHint 当成最小宽钉住 —— 顶过视口之后右边就是被**裁掉**，不是
// 省略号。实测过：mergerfs 页的说明行（①选分区 / 限定 / 合并卷那三条 / ③ 的说明与
// 依赖）整句宽 897 / 1700 / 2130px，视口只有 969（mainCol 1000 − 竖条 11 −
// 内容内缩 20），所以那一页的按钮排（靠右）被切掉一截。
// 上限压在 940：留 29px 余量给竖条与内缩，量出来整页最小宽 964 ≤ 969。折行照旧
// 由 wordWrap 按实际宽度做 —— 这一条只挡住"整句话把页顶宽"，不改变文字本身。
static void capNoteLabel(QLabel *l)
{
    l->setWordWrap(true);
    l->setMaximumWidth(940);
}

// ── mergerfs 挂载目录 ──────────────────────────────────────
//
// 用户要的出口：把几个分区并成一个 /mnt 下的目录，让影视服务直接扫。
// iSCSI 那条走到块设备就结束了，Jellyfin 这类服务拿不到文件，所以需要这一格。
//
// 这一格原来是自研 nasrs 的 RAID0，那条的导出层从来没实现（算完布局就退出码 3），
// 所以徽标曾写"引擎未实现"。现在换成第三方 mergerfs，命令真能跑 —— 徽标改写成
// 环境状态，**别再挂"未实现"**：那句话在新的事实上会说谎，也会把能用的东西
// 说成不能用。同时不叫它 RAID0：没有条带、没有冗余，可用容量是各分区之和。
QWidget *NasPage::buildRaidFsBox()
{
    // 这是「RAID 带区卷」页里的一个出口框，不是独立标签页。所以不再自带整页标题和
    // 尾部 stretch —— 那些是标签页才需要的；出口框只负责"挂载目录"这块
    // 表单本身，显隐由 syncExportMode 统一管（与 m_iscsiBox/m_smbBox 一致）。
    auto *box = new QWidget();
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 8, 0, 0);

    auto *step3 = new QLabel(QString::fromUtf8("③ 创建并挂载：把①里填的那个目录建出来，再把选中的分区并成它（建目录+挂载合成一条命令、只弹一次授权）"));
    capNoteLabel(step3);
    step3->setStyleSheet("font-weight:bold;");
    v->addWidget(step3);

    // 合并目录那一格在①（「并成一个目录」），这里不再重复一遍：两处各有一个挂载点
    // 输入，就会各算一套路径 —— 挂载挂这一格的、共享共享那一格的、卸载卸第三个。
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
    // 一键安装按钮：默认隐藏。是否显示完全由 refreshRaidFsStatus 按
    // Env::canInstallFuse() 决定（apt 系 + apt 在 + fusermount3 缺）。
    // 装的是 fusermount3 这个挂载助手，不碰 /dev/fuse（那是内核模块，apt 帮不上）。
    m_installFuseBtn = new QPushButton("一键安装 fuse");
    m_installFuseBtn->setToolTip("用系统包管理器安装 fuse3（提供 fusermount3）。需要管理员授权。");
    m_installFuseBtn->setVisible(false);
    connect(m_installFuseBtn, &QPushButton::clicked, this, &NasPage::onInstallFuseClicked);
    pillRow->addWidget(m_installFuseBtn);
    form->addRow("依赖", pillRow);
    v->addLayout(form);

    m_fsNote = new QLabel();
    // 这一格是整页最宽的那一条：说明随机器变（缺件那一段是整段话），文字越写越长，
    // 整句宽度就顶过视口 —— 上限见 capNoteLabel。
    capNoteLabel(m_fsNote);
    m_fsNote->setProperty("role", "note");
    v->addWidget(m_fsNote);

    // 挂载 / 卸载内联在这里、且排在说明之后：它们是"合并目录"这一格自己的动作，
    // 跟着 mergerfs 走，不放进页底那一行（页底只留整页共用的状态栏与刷新）。
    // 挂载按钮原先由「RAID 挂载目录」那个单选触发，单选撤掉之后就搬到这里 ——
    // 少一个出口单选，但动作本身不能丢。
    auto *row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->addStretch(1);
    m_mountBtn = new QPushButton("创建并挂载");
    m_mountBtn->setObjectName("mountBtn");   // 按名字定位：按钮的启禁用是这条链的结论
    m_mountBtn->setToolTip("建挂载目录 + mergerfs 挂载合成一条命令（只弹一次授权）。把选中的几个分区并成①「并成一个目录」里填的那个。不碰分区数据。");
    // 禁用的原因有好几种（缺依赖 / 已挂载），tooltip 要跟着换。基准文案存下来，
    // 换完之后能还原 —— 这里刻意用属性而不是把整句在 refreshRaidFsStatus 里
    // 重抄一遍：两处文案迟早会写成两个版本，而 hover 时用户看到的是同一行。
    m_mountBtn->setProperty("baseTip", m_mountBtn->toolTip());
    m_mountBtn->setEnabled(false);    // 由 refreshRaidFsStatus 跟着真实状态开
    connect(m_mountBtn, &QPushButton::clicked, this, &NasPage::onMountFsClicked);
    row->addWidget(m_mountBtn);
    // 「重新挂载」紧跟在「创建并挂载」旁边：两条是同一片参数上的两个动作，摆远了
    // 就会让人以为它们属于不同的地方。两条的分别必须写进 tooltip，不能靠用户猜：
    // 「创建并挂载」挂①那一格填的目录、用②选的那条策略；这一条挂元数据里记着的
    // 挂载点、用记录里那条策略，①那一格和②那三条都不参与。记录里的挂载点不是
    // /mnt 直接子目录时（/data/merged 那种）①那一格装不下它，这一条是那种形状
    // 唯一能挂回原处的路 —— 那一格空着、写着别的目录，都不能挂回它自己那个目录。
    m_remountBtn = new QPushButton("重新挂载");
    m_remountBtn->setObjectName("remountBtn");   // 按名字定位：启禁用与 tooltip 同一条链
    m_remountBtn->setToolTip("按元数据里记着的那套挂回去：挂载点、成员、策略三样照记录，"
                             "①那一格填的目录和②选的策略都不参与。要记录里那批分区此刻都已挂载。");
    m_remountBtn->setProperty("baseTip", m_remountBtn->toolTip());
    m_remountBtn->setEnabled(false);   // 由 refreshRaidFsStatus 跟着真实状态开
    connect(m_remountBtn, &QPushButton::clicked, this, &NasPage::onRemountFsClicked);
    row->addWidget(m_remountBtn);
    m_umountBtn = new QPushButton("卸载该目录");
    m_umountBtn->setObjectName("umountBtn");   // 按名字定位
    m_umountBtn->setToolTip("umount 挂载点。目录里原有的内容会重新显现。");
    m_umountBtn->setEnabled(false);   // 由 refreshRaidFsStatus 跟着真实状态开
    connect(m_umountBtn, &QPushButton::clicked, this, &NasPage::onUmountFsClicked);
    row->addWidget(m_umountBtn);
    v->addLayout(row);

    refreshRaidFsStatus();
    return box;
}


// 把"能不能挂"讲清楚。这一格现在是 mergerfs（第三方 FUSE 合并目录），
// 自研 RAID0 那条已经整条撤掉，所以这里不再写"引擎未实现" —— 那句话在
// 这一格上挂了很久，它说的事实是真的（nasrs 只算布局、退出码 3），现在
// 事实变了，界面必须跟着改：命令真能跑，缺的就只剩环境。
//
// 环境层三样：mergerfs 二进制、/dev/fuse、fusermount3。前一样靠包管理器，
// 后两样属内核与 fuse 包。mergerfs **在 openEuler / Fedora 的仓库里没有**
// （实测 dnf 报 No matching Packages），所以这一格对 dnf 系只可能显示
// "检测不到"，不能摆一个必然失败的安装按钮 —— 表里那条 dnf 空列表就是为此。
void NasPage::refreshRaidFsStatus()
{
    if (!m_fsPill) return;

    struct Row { const char *name; bool has; const char *why; };
    const QList<Row> rows = {
        { "mergerfs",     m_env.mergerfsBinary, "第三方联合文件系统，本程序只检测、不捆绑" },
        { "/dev/fuse",    m_env.fuseDevice,  "内核 FUSE 支持" },
        { "fusermount3",  m_env.fuseMount,   "非 root 挂载助手（apt install fuse3）" },
    };
    // 与电视墙那页同一套画法：逐项 ✓/✗ 上色，缺什么一目了然。
    // 不用 <ul>/<li> —— QLabel 的富文本支持很窄，列表标签不会生效，
    // 只会把项目符号原样显示出来（这里踩过：整页出现一堆 •）。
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

    // 安装按钮：三条件全真才露脸（Env::canInstallFuse 已经合并判定）。
    // 装好之后 probe() 会重跑、fuseMount 变真，这里下次刷新就自动收起 ——
    // 不需要单独写"用完就消失"的逻辑，可见性永远跟着真实环境走。
    if (m_installFuseBtn)
        m_installFuseBtn->setVisible(m_env.canInstallFuse());

    // 徽标只写状态本身。mergerfs 缺是"环境缺"，不是"未实现"：这条区别必须
    // 保住 —— 未实现时徽标写未实现，环境齐了也不会变绿。
    if (m_env.readyForMerger()) {
        setRole(m_fsPill, "pill-ok");
        m_fsPill->setText(QString::fromUtf8("mergerfs 已就位"));
    } else {
        setRole(m_fsPill, "pill-warn");
        m_fsPill->setText(m_env.mergerfsBinary
            ? QString::fromUtf8("缺 FUSE 挂载助手")
            : QString::fromUtf8("检测不到 mergerfs"));
    }
    // 纯文本，同 m_membersWarn / m_smbWarn：整段一行话、条与条之间用「｜」连，
    // 段内的 \n 撤掉。富文本标签的 minimumSizeHint 是文档在最小宽度下排出来的
    // 高度（两行起跳），布局照这个预留，于是"两行话"的说明底下多一行空白，
    // 整页高度取各标签页最大值，这一页高了共享页下面就多一片空白。
    // 纯文本里带 \n 更是把 minimumSizeHint 的宽度顶成整句话 —— 这页的横条按设计
    // 是关着的，顶爆之后右边直接裁。折行交给 wordwrap 按实际宽度做。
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

    // 卸载按钮跟着"这一格在不在、挂载点合不合法"走。它以前在构造时置灰之后
    // 就再没人动过 —— 这一格换成真能跑的 mergerfs 之后，那条灰就说谎了：
    // 用户挂上了，却找不到撤销的地方。
    if (m_umountBtn)
        m_umountBtn->setEnabled(m_env.mergerfsBinary
            && Nas::validateMountPoint(m_mountPoint->text().trimmed()).isEmpty());
    // 挂载按钮的条件与它对称：环境齐、挂载点合法、成员数够 mergerfs 的下限。
    // 真正能不能挂仍由 onMountFsClicked 里的 mergerDirs() 守卫说了算 ——
    // 这里只负责"看起来就能点"和"点了会告诉你缺什么"之间不打架。
    if (m_mountBtn) {
        const bool ready = m_env.readyForMerger()
            && Nas::validateMountPoint(m_mountPoint->text().trimmed()).isEmpty()
            && m_board->members().size() >= Nas::kMergerMinMembers;
        // 沿用已有卷时禁用，但**只禁挂载着的那套**：挂着的卷，mergerfs 技术上能把
        // 同一批 source 再挂一处，那等于同一份数据两个入口，"写哪份"要看挂载顺序 ——
        // 不是这一格该替用户做的决定，所以禁掉并说明先卸载才能挂到别处。禁用而不
        // 解释，用户只会以为按钮坏了。
        // 没挂着的卷（重启后 fuse 没起来）不禁：这一格是它唯一的重挂入口，禁掉等于
        // 把路封死 —— 那正是本次要修的"看不见已建立的卷、没法重新启动它"。
        // 沿用一个不在 /mnt 下的卷时也不禁用：这一格挂的是新目录，与那个卷无关。
        const bool mountedAdopt = adoptedMountUsable() && adoptedArrayMounted();
        m_mountBtn->setEnabled(ready && !mountedAdopt);
        m_mountBtn->setToolTip(mountedAdopt
            ? QString::fromUtf8("这批分区已经挂在 %1。要挂到别的目录，先「卸载该目录」再挂。")
                  .arg(m_adoptedMount)
            : m_mountBtn->property("baseTip").toString());
    }

    // 「重新挂载」：元数据里记着、此刻没挂着的那套，挂回它自己记的挂载点。
    // 判据只在 remountBlock 里写一份：这里算启禁用（连 tooltip），点击时算同一句
    // 守卫，两处不会各说各话（同 mergerDirs / mirrorDirs 那两条的写法）。按钮
    // 亮了点下去哑掉，是这一格最不能接受的事 —— 重启后最需要它的正是这一格。
    if (m_remountBtn) {
        Nas::ExistingArray rec;
        const bool have = recordedMergerRecord(&rec);
        const QString why = have ? remountBlock(rec)
            : QString::fromUtf8("这一格选中的分区对不上任何合并卷记录：没有可重挂的那套");
        m_remountBtn->setEnabled(have && why.isEmpty());
        m_remountBtn->setToolTip(why.isEmpty()
            ? m_remountBtn->property("baseTip").toString() : why);
    }

    // SMB 共享路径跟着「并成一个目录」那一格走。这里只**重算**、不覆盖：m_mountPoint
    // 是唯一的来源，从它自己触发的刷新里回写自己会吃掉用户正在打的字（textChanged
    // 套 textChanged）。沿用到真挂载点时那条覆盖在 updateSummary 里做（有意覆盖）。
    const QString merged = m_mountPoint->text().trimmed();
    if (m_modeSmb->isChecked() && !merged.isEmpty() && m_smbPath->text() != merged)
        m_smbPath->setText(merged);
}

void NasPage::onMountFsClicked()
{
    const QString mp = m_mountPoint->text().trimmed();

    // 沿用已有卷时这一格指向的就是真挂载点，挂上去等于把同一批分区挂两遍。
    // 按钮已经禁用，这里再守一道：探针或以后别的入口直接调它，也要说出同一句话。
    // 只拦**挂着的**那套。没挂着的那套（重启后 fuse 没起来），这一格是它唯一的
    // 重挂入口：拦住就是把"看不见已建立的卷、没法重新启动它"写进代码里。
    // （沿用的卷不在 /mnt 下时不拦：那一格此时指向的是它自己推出来的新目录，
    // 挂的是另一份视图，与检测到的那个卷无关，拦下来会把正常用法封死。）
    if (adoptedMountUsable() && adoptedArrayMounted() && mp == m_adoptedMount) {
        setStatus(QString::fromUtf8("这批分区已经挂在 %1，先卸载才能挂到别处")
                      .arg(m_adoptedMount), true);
        return;
    }

    // 1) 路径合法性（纯字符串，不碰磁盘）
    const QString mpErr = Nas::validateMountPoint(mp);
    if (!mpErr.isEmpty()) { setStatus("挂载目录：" + mpErr, true); return; }

    // 2) 与现有挂载的关系。这一步必须在生成命令之前：挂到已挂载的目录上
    //    会直接失败，而挂到"位于某个分区挂载点之内"的目录则会把数据写到
    //    意料之外的盘上 —— 后者不报错，属于最难发现的那类问题。
    const QString conflict = Nas::mountPointConflict(mp, m_sysMounts);
    if (!conflict.isEmpty()) { setStatus("挂载目录：" + conflict, true); return; }

    // 3) 目录若非空，挂载会把它遮住。这里读一次真实目录：遮内容不是损坏，
    //    卸载就恢复，所以是"要让人知道"而不是"拒绝"。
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

    // 4) mergerfs 的守卫：source 列表、确认闸（同盘要显式接受）、写入策略、
    //    mergerfs 二进制、/dev/fuse、fusermount3。「① 创建阵列」在 mergerfs 下
    //    整条收掉了（它只建空目录，那条按钮点完只多一个目录、没挂上），所以这一
    //    套守卫现在只有这一个入口读它 —— 重挂不读：重挂照记录，不读①那一格与②。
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

    // 引擎没实现，所以这里不走 confirmSteps 真的执行 —— 那是骗人。
    // 改成把命令逐条列出来给人看并明说跑不通：流程可审，但不假装能用。
    // 这一条是**真执行**的。自研 RAID0 那条的导出层从来没实现（nasrs 算完布局
    // 就退出码 3），所以这一格原先只列命令、明说不会跑。mergerfs 是现成的
    // 第三方二进制，命令形状清楚，走 confirmSteps 真跑。
    const QVector<NasController::Step> go =
        confirmSteps(steps, QString::fromUtf8("mergerfs：把 %1 个分区并成 %2")
                                  .arg(srcs.size()).arg(mp));
    if (go.isEmpty()) return;
    // 挂载是异步的：这句"已挂"过去在进程跑完之前就写出去，等于先承诺。
    // 改成把挂载点交给 onAllFinished 点名，成功/失败都有实测后的说法。
    m_pendingRun = RunKind::MergerMount;
    m_pendingMergerMount = mp;
    runPrivPlan(go, privLabel(go));
}

// 「重新挂载」：照元数据里那份记录挂回去 —— 挂载点、成员、策略三样都取记录里的值。
//
// 与「创建并挂载」的分别必须说清，不能让用户猜：那条挂①那一格填的目录、用②选的
// 策略、用面板上此刻选中的分区；这一条三样全照记录，①那一格和②那三条都不参与。
// 这一格只收 /mnt 的直接子目录，记录里的挂载点是别人挂的形状（/data/merged）时
// 装不进来，「创建并挂载」只能挂到用户现在填的那个新目录 —— 那一套卷挂回原处的
// 路只有这一条。重启后 fuse 没起来（卷只在 sidecar / fstab 里记着）也一样靠它。
//
// 守卫复用 remountBlock 那一份，不在这儿重写：按钮的启禁用与点击守卫两处各写一套
// 判据，迟早对"能不能挂"给出不同答案（这一页漂出来过一次：按钮亮了，点下去才说缺）。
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
    // 复用 MergerMount 这一条收尾：成功/失败都点名挂载点说，重挂与首挂要说的
    // 是同一句话（"挂上了没有"），不需要为它写第二套说法。
    m_pendingRun = RunKind::MergerMount;
    m_pendingMergerMount = rec.name;
    runPrivPlan(go, privLabel(go));
}


// 卸载。只撤我们自己挂的那个目录，且必须由用户点：
// umount 一个正在被影视服务读取的目录会让对方的 IO 报错。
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

// 一键装 fuse。这里再判一次 canInstallFuse 不是冗余：按钮虽然只在为真时才
// 显示，但从显示到点击之间环境可能变（比如用户自己在别处装了）。守卫放这，
// 保证真正跑 pkexec 的入口永远先过一遍条件。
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

// ── 软件镜像（nasrs RAID1）──────────────────────────────────
//
// 这一格是本页少数"点下去真的会动数据、但不要 root"的地方。措辞因此全部
// 围绕两个数字：差几个文件、差多少字节。不写"已实现/未实现"那种工程话
// （raidfs 那格才需要写那个），也不写"同步成功"这种还没跑就先承诺的话。
//
// ── mergerfs（第三方 FUSE 合并目录，RAID0 那格现在用它）───────
//
// 三个决定，与镜像那格同一套理由：
//   · source 与合并挂载点只显示、不给输入：这两个值会进 mergerfs 的 argv。
//     给输入框就等于允许把一个 source 写成 / 或某个挂载点本身。
//   · 顺序 = 用户点分区的先后。mergerfs 的 source 列表顺序**有意义**
//     （eol 策略下排第一的先被写满），不是摆设，所以不提供"交换"按钮。
//   · 这一格不写"可用容量 = 各分区之和"之外的承诺：没有条带、没有冗余。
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
    // 成员列表随机器变长（挂载点越多这行越长，实测 12 支 source 时整句 1100px），
    // 所以这一条也带上限：上限见 capNoteLabel。
    capNoteLabel(m_mergerSources);

    // 「并成一个目录」这一格是**输入框**：它填什么，mergerfs 就并成什么，那里就是
    // 挂载点。它同时是挂载目标、SMB 共享路径、卸载目标的唯一来源，不能换成由别处
    // 推出来的展示值（实测踩过：换成纯展示后，整页唯一能输入的名字格只剩共享页那格，
    // 这一格的名字只能从检测到的挂载叶子推，用户没法自定义，卷名一路是 fnos）。
    m_mountPoint = new QLineEdit();
    m_mountPoint->setObjectName("mountPoint");   // 按名字定位：三条链的同一个来源
    // 占位写默认值本身（Nas::kMergerDefaultMount），不另编一个名字：这一格的默认值
    // 就是它，占位写第二套名字会让人以为有一个"/mnt/raid"是推荐去处，而代码里
    // 没有任何地方会填它。
    m_mountPoint->setPlaceholderText(QString::fromUtf8(Nas::kMergerDefaultMount));
    m_mountPoint->setToolTip("只接受 /mnt 的直接子目录。这一格就是合并目录本身："
                             "mergerfs 把选中的分区并成它。挂到会遮内容：原目录里的东西"
                             "在挂载期间看不见，卸载后回来。");
    // 用户边打字边要看到结论：共享路径、两个按钮的启禁用都跟着它。少这条，按钮的
    // 可用性停在旧路径上 —— 格子清空了「创建并挂载」还亮着，点下去才报
    // "挂载目录不合法"（同类问题抓过：格子清空后创建按钮仍可用）。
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

    // 沿用已有卷时的那一句：路径从哪儿来、为什么「创建并挂载」点不动。只在这里
    // 说，共享页不重复 —— 共享页显示的就是这条算出来的路径。
    // 纯文本 + (Expanding, Fixed)：与 m_smbWarn 同一套（见构造里那段注释）。富文本
    // 标签的 minimumSizeHint 按最小宽度排文档，会凭空多占一行，整页高度取各标签页
    // 最大值，于是共享页底下多一片空白。
    m_mergerAdopt = new QLabel();
    m_mergerAdopt->setObjectName("mergerAdopt");   // 探针按名字找它
    // 沿用那一段是整页最长的文字（挂载点、成员数、策略、两条重挂路的分别都要说），
    // 整句实测 2130px —— 这一条是这一页溢出最厉害的一处，上限见 capNoteLabel。
    capNoteLabel(m_mergerAdopt);
    m_mergerAdopt->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_mergerAdopt->setProperty("role", "note");
    m_mergerAdopt->setVisible(false);
    v->addWidget(m_mergerAdopt);

    // "这不是 RAID0"写在选它的地方，不藏进 tooltip：坏盘时丢什么，是这一格
    // 唯一真正的风险，必须常驻可见。状态栏那句策略后果说的是新文件落哪，
    // 这句说的是丢什么 —— 两件不同的事，各占一行。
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
//
// 动机是本机实测：mergerfs 卷在上一轮挂上、重启后由 fstab/系统自己重挂，程序
// 启动时看见的是一批"已在 mergerfs 里"的分区（盘位图上的彩线和图例说得清清楚楚）。
// 而共享页的共享路径由卷名凭空推：卷名每启动一次换一个随机 vault-xxxx，于是共享
// 路径指向一个磁盘上根本不存在目录，点② 只会报"不存在"，真挂载点从界面上碰不到，
// 卸载按钮也对着那个空目录。检测数据一直在（existingArrays 从 mergerfs 进程 argv
// 读得出挂载点与成员），只是没人把它喂给输入框。
QString NasPage::adoptedMergerMount() const
{
    QStringList srcs;
    for (const QString &dev : m_board->members()) {
        for (const NasBoardWidget::Disk &d : m_disks)
            if (d.device == dev && !d.mountpoint.isEmpty()) srcs << d.mountpoint;
    }
    if (srcs.size() < Nas::kMergerMinMembers) return QString();

    // 归一到宿主视角再比：容器里 lsblk 的挂载点带 /host 前缀（"/host/mnt/vol1"），
    // mergerfs 的 argv 是宿主路径（"/mnt/vol1"），直接比会整批不命中 —— 在宿主上
    // 修好了、容器里照旧凭空生成目录。宿主直跑时 hostViewPath 是恒等的，不改变结果。
    QStringList norm;
    for (const QString &s : srcs) norm << Container::hostViewPath(s);
    return Nas::mergerMountForSources(m_arrays, norm);
}

// 「挂载目录」这一格只收 /mnt 的直接子目录，所以非那个形状的挂载点装不进来
// （/data/merged 是别人挂的形态）。这条区别决定按钮该不该禁、说明该说哪句：
// 能表达的形态 → 「先卸载才能挂到别处」；不能表达的形态 → 「这一格管不到它」。
bool NasPage::adoptedMountUsable() const
{
    return !m_adoptedMount.isEmpty() && Nas::validateMountPoint(m_adoptedMount).isEmpty();
}

// 沿用的那一套**此刻挂在不在**。这条决定两条重挂路该不该禁：挂着的卷不能
// 把同一批分区再挂一遍（同一份数据两个入口，"写哪份"要看挂载顺序）；没挂着的
// 卷，「创建并挂载」（挂①那一格填的目录）与「重新挂载」（挂记录里的目录）是
// 它仅有的两条重挂路，禁掉等于把路封死 —— 重启后 fuse 没起来正是这种状态
// （检测读得到 sidecar，进程与挂载表都没有）。
bool NasPage::adoptedArrayMounted() const
{
    if (m_adoptedMount.isEmpty()) return false;
    for (const Nas::ExistingArray &a : m_arrays)
        if (a.engine == Nas::Engine::MergerFs && a.name == m_adoptedMount)
            return a.mounted;
    return false;
}

// 元数据记着、且与当前选中成员**正对上**（m_adoptedMount 就是它）的那套 mergerfs 卷。
// 拷一份出来，不返回引用：m_arrays 每次刷新整份重写，攥着它的引用会悬空
// （selectExistingArrayFor 里那条实测崩溃就是它，QVector 重写在 QString::arg 上炸）。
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

// 「重新挂载」的判据，只写在这一处：refreshRaidFsStatus 用它算按钮的启禁用与
// tooltip，onRemountFsClicked 用同一句做点击守卫（同 mergerDirs / mirrorDirs 的
// 约定：返回空 = 可以，非空时它一定是要显示给用户看的那句话）。
//
// 这一条不读①那一格填的目录、也不读②选的策略 —— 重挂用的是记录里那三样。所以
// 判据只有两类：记录本身合不合用，以及那批盘此刻在不在。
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

    // 记录里每一支 source 都必须此刻挂在盘上：缺一支就不能说"挂上去"——那会挂出
    // 一个少一支 source 的卷，界面上看是挂好了，里面少一个盘的内容，比不挂更糟。
    // 挂载点按宿主视角比：容器里 lsblk 给的是 /host/mnt/vol1，记录里是宿主路径
    // （同 adoptedMergerMount 里那段，宿主直跑时 hostViewPath 是恒等的）。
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

    // 挂载点落在任何 source 里面（含正好等于一支 source）不能挂：mergerfs 会把刚
    // 挂出来的那支读进 srcmounts，union 自己套自己，读一次目录就递归爆开。
    // 控制器里同样守这一条（planMergerfsRemount），这里先把它说出来。
    for (const QString &s : rec.members) {
        const QString p = QDir::cleanPath(s);
        if (clean == p || clean.startsWith(p + "/"))
            return QString::fromUtf8("记录里的挂载点 %1 在 source %2 里面：那会让 mergerfs "
                                     "自己套自己，不挂").arg(rec.name, s);
    }

    // 策略照记录。记录里没写策略时给 mergerfs 的默认（mfs，由 safeMergerPolicyOption
    // 兜）；形状不对（别人手写的怪值）不挂也不猜：把一条 ep 的重挂改成 mfs，等于
    // 改掉"当初新文件落哪"，用户看到的现象是"重挂完写入行为变了"。
    if (Nas::safeMergerPolicyOption(rec.policyOption).isEmpty())
        return QString::fromUtf8("记录里的策略值「%1」不是 mergerfs 认的形状，不猜 —— "
                                 "要挂就在②里选一条策略，用「创建并挂载」")
                    .arg(rec.policyOption);
    return QString();
}

// mergerfs 的 source 列表与合并挂载点，带全部守卫。与 mirrorDirs 同一套形状：
// 返回 false 时 *why 一定是要显示给用户看的那句话。「创建并挂载」是现在唯一的
// 入口（「① 创建阵列」在 mergerfs 下整条收掉）；重挂不走这里，它照记录。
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
    // 挂载点原样带回：调用方是 raidfs 那栏（用户可改），这里不改它。
    // 为什么签名里 *sources 是指针、挂载点是 const 引用：挂载点由调用方给、
    // 这里只校验，source 列表才是这里算出来的东西。
    *sources = out;
    return true;
}

void NasPage::refreshMergerBox()
{
    if (!m_mergerSources) return;
    const Nas::Engine eng = engineFromIndex(m_engine->currentIndex());
    if (eng != Nas::Engine::MergerFs) {
        // 换走引擎就把这两条恢复成普通可编辑：mergerfs 模式下 SMB 路径是
        // 程序算出来的只读值，别的模式下它归用户。
        m_smbPath->setReadOnly(false);
        m_smbPath->setToolTip(m_smbPath->property("baseTip").toString());
        m_smbWrite->setEnabled(true);
        // 沿用的说明也跟着清掉：这一格在 mdadm 下是藏着的，藏着的标签留着上一句
        // "沿用检测到的挂载 /mnt/…"，探针与以后别的读取方会被它骗到。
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

    // 「并成一个目录」那一格（用户自定义的输入框）是挂载点、共享路径、卸载目标的
    // 唯一来源。沿用到真挂载点时它已被填成那个真挂载点，所以三条说的都是同一个目录；
    // 名称（卷名）只用来命名 SMB 共享，不再另推一个路径出来。这里不重算它：格子自己
    // 就是显示，从它触发的刷新里回写会吃掉用户正在打的字。
    const QString mp = m_mountPoint->text().trimmed();

    if (m_mergerAdopt) {
        const bool show = !m_adoptedMount.isEmpty();
        m_mergerAdopt->setVisible(show);
        m_mergerAdopt->clear();     // 不沿用时清空：藏着的标签留着上一句"沿用 /mnt/…"，
                                    // 探针和以后别的读取方会被它骗到
        if (show) {
            QStringList srcs;
            for (const Nas::ExistingArray &a : m_arrays)
                if (a.engine == Nas::Engine::MergerFs && a.name == m_adoptedMount)
                    srcs = a.members;
            const QString who = QString::fromUtf8("沿用检测到的挂载 %1（mergerfs 认出的成员：%2）")
                                    .arg(m_adoptedMount, srcs.join(QString::fromUtf8("、")));
            const bool mounted = adoptedArrayMounted();
            // "这一格"指的是①「并成一个目录」那个输入框。沿用时它已被填成真挂载点，
            // 所以话要说"这一格就是它"，不能写成"按名称推 /mnt/<名称>"：名称与这一格
            // 现在是两样东西，写错方向会让人以为改名称能换挂载点。
            // 三条话各说一件事，都得说：挂着的（两条重挂路都禁，先卸载）、
            // 没挂着且形状合用的（①已填成它，两条挂的是同一个目录）、
            // 没挂着且形状装不进①那一格的（只有「重新挂载」挂得了原处）。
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

    // SMB 共享路径 = 合并出来的那个目录。这里覆盖 m_smbPath 是有意的：
    // mergerfs 模式下它是只读的，被覆盖的只能是程序自己填的值。
    const bool smb = m_modeSmb->isChecked();
    m_smbPath->setReadOnly(true);
    m_smbPath->setToolTip(m_adoptedMount.isEmpty()
        ? m_smbPath->property("baseTip").toString()
        : QString::fromUtf8("这一格只读：共享的就是①「并成一个目录」那一格填的目录，跟着"
                            "那一格走，不跟着名称走。检测到已有挂载 %1 时那一格填的就是它，"
                            "所以两边是同一个目录。要改共享别的目录，换 mdadm 或单分区。")
              .arg(m_adoptedMount));
    if (smb && !mp.isEmpty() && m_smbPath->text() != mp) m_smbPath->setText(mp);
    // 共享名跟卷名走：mergerfs 的共享就是那个合并目录，名字用第一个分区的
    // 挂载点推出来的话，共享名会和目录名对不上，用户在 smb.conf 里找不到自己
    // 刚配的东西。这里只填空的，不覆盖用户改过的名字。
    if (smb && m_smbName->text().isEmpty()) {
        const QString n = plan.volumeName;
        // validateShareName 返回空 = 合法（全页都是这个约定），别写反
        if (!n.isEmpty() && Nas::validateShareName(n).isEmpty()) m_smbName->setText(n);
    }
    refreshMembersWarn();
}

// 成员组合告警行（阵列区那一行）：镜像与 mergerfs 共用，只在这里算一次。
// 放行判据 membersGateOpen 也在这里读，红字与按钮可用性不会各说各话。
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

    // 点过「知道了」之后整行收起来：确认这件事已经落进状态栏那句话里
    // （"坏盘时两份一起没，这条不会因为确认而变"），红字和按钮留着只会占地方。
    // 换分区组合 → pairKey 变 → acked 变假 → 这一行自己回来。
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

// 放行判据只写一份：镜像的按钮、mirrorDirs、定时器、mergerfs 的挂载与创建，
// 全都问它。分开写必漂 —— 之前漂出来过一次：按钮亮了、定时器过了确认闸，
// mirrorDirs 照旧把同盘当硬拒绝，用户看到"已放行"却同步不了。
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
    // 只接受同盘这一条。数量不对时按钮本来就不出现，这里再挡一次：
    // 万一将来某个调用路径让按钮在数量不对时可见，确认也不该放行"一主一备
    // 凑不齐""一个分区没有合并意义"这类语义未定的组合。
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

// 三个决定，改界面之前先看：
//   · 路径只显示不给输入：这个值会进 nasrs 的 argv，而那条命令带删除能力。
//   · 顺序 = 用户在面板上点分区的先后：先点的是主副本（可写），后点的是副本。
//     不提供"交换"按钮，因为重排成员会影响 RAID0 的条带序号，一个控件两件事。
//   · 访问副本网时共享强制只读：副本会被下一次同步覆盖，访客写进去的东西
//     会在下一轮消失 —— 那比不给写危险得多。

QWidget *NasPage::buildMirrorBox()
{
    auto *box = new QWidget();
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 8, 0, 0);

    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);

    m_mirrorPrimary = new QLabel();
    m_mirrorPrimary->setObjectName("mirrorPrimary");   // 探针按名字找它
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

    // 常驻同步不再由界面的 QTimer 负责：创建阵列时生成
    // nasrs-mirror-<卷名>.service，systemd 拉起 `nasrs mirror --watch`。
    // 两个调度器同时写同一份副本会互相踩固定的临时文件名，所以这里只显示、不给开关。
    auto *svcNote = new QLabel(QString::fromUtf8(
        "常驻同步：由 systemd 服务负责（创建阵列时生成 nasrs-mirror-<卷名>.service，"
        "每 5 分钟一轮，只增不删；开机自启，崩了自动拉起）"));
    svcNote->setObjectName("mirrorServiceNote");
    svcNote->setWordWrap(true);
    svcNote->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(QString(), svcNote);
    v->addLayout(form);

    // 成员组合的告警行（红字 +「知道了」）不在这里 —— 它挂在阵列区，镜像与
    // mergerfs 共用一行。见构造函数里的 m_membersWarn。

    // 同步按钮排最后：它是"上面都填好之后"才成立的动作，和 mergerfs 那格里的
    // 「创建并挂载 / 卸载该目录」同一层级 —— 动作跟着自己的参数走，不占 ① 创建
    // 那一行（那一行是阵列区共用的主流程，在「RAID 带区卷」页里）。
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

// 算出并校验两个副本目录。三个入口（同步、查询、定时器）共用同一套守卫，
// 免得其中一处漏了"目录正好等于挂载点"这种检查，另两处挡住了。
// why 一定带回给用户看的那句话 —— 返回 false 却不说话，按钮就成了哑弹。
bool NasPage::mirrorDirs(QString *primary, QString *secondary, QString *why) const
{
    const Nas::Plan plan = currentPlan();
    if (plan.engine != Nas::Engine::MirrorRs) {
        *why = QString::fromUtf8("当前不是镜像引擎");
        return false;
    }
    QVector<QString> devs;
    for (const Nas::Member &m : plan.members) devs << m.device;

    // 这里用放行判据，不是"有没有警告"：确认过的那对分区就是要让它过。
    // 判据与确认记的是同一对分区，所以换组合自动失效（见 naspage.h 注释）。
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

    // 与真实挂载表比一次。validateMirrorDir 只看形状，看不出
    // "这个路径恰好就是某个分区的挂载点" —— 而那种情况下删除多余文件
    // 清掉的是整个副本分区上原有的东西。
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
        // 换走引擎就不再显示"常驻同步"那行提示文字；服务本身归 systemd 管，
        // 这里不碰它（拆服务是单独的入口）。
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
        // 主副本可能是整个合并卷（filePath 就是合并挂载点）：这时再报"· /dev/sdb5"
        // 会让人以为副本只落在一块盘上。
        for (const Nas::ExistingArray &a : m_arrays)
            if (a.engine == Nas::Engine::MergerFs && a.name == m.filePath)
                return QString::fromUtf8("合并卷");
        return m.device;
    };
    const QString p = plan.members.size() > 0 ? plan.members.at(0).filePath : QString();
    const QString s = plan.members.size() > 1 ? plan.members.at(1).filePath : QString();

    // 两条路径长得几乎一样（都是 …/<卷名>.nas-mirror），只报路径分不清谁是谁，
    // 所以各自带上它所在的那个分区名。
    m_mirrorPrimary->setText(p.isEmpty()
        ? QString::fromUtf8("（先在上方点选第一个分区）") : p + "　· " + labelFor(0));
    m_mirrorSecondary->setText(s.isEmpty()
        ? QString::fromUtf8("（再点选第二个分区）") : s + "　· " + labelFor(1));
    Q_UNUSED(devs);

    // 告警行与「知道了」在阵列区那一行，由 refreshMembersWarn 统一算（两条路线
    // 共用），这里只读放行判据。
    refreshMembersWarn();
    QVector<QString> devList;
    for (const Nas::Member &m : plan.members) devList << m.device;
    const bool gateOpen = membersGateOpen(Nas::Engine::MirrorRs, devList);
    m_mirrorSyncBtn->setEnabled(gateOpen && !m_ctl.busy());
    m_mirrorCheckBtn->setEnabled(gateOpen && !m_ctl.busy());

    // 访问哪一份 → 决定共享路径。这里覆盖 m_smbPath 是有意的：镜像模式下
    // 那个框是只读的，被覆盖的只能是程序自己填的值，不会盖掉用户的手输。
    const bool accessSecondary = (m_mirrorAccess->currentIndex() == 1);
    const QString acc = accessSecondary ? s : p;
    m_smbPath->setReadOnly(true);
    if (!acc.isEmpty() && m_smbPath->text() != acc) m_smbPath->setText(acc);
    // 副本网强制只读：下一次同步会把主副本整份盖回来，
    // 访客写进去的东西会在下一轮无声消失 —— 那比根本不给写更危险。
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
    // 这句话就是"访问哪一份"这个下拉框的全部后果，放在这里说而不是写进
    // tooltip：tooltip 要鼠标停上去才看得到，而这里选错一次的代价是
    // "别人读到的是昨天的文件"，得让他当场看见。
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
        // 会删文件 → 走完整确认（逐条列命令 + 手输卷名），和建阵列同一档。
        m_pendingConfirmName  = m_volName->text().trimmed();
        m_pendingConfirmLabel = QString::fromUtf8("卷名");
        go = confirmSteps(steps, QString::fromUtf8("同步到副本（含删除多余文件）"));
    } else {
        // 只增不删不弹框：这一步不会让任何文件消失。每次同步都弹一框，
        // 用户学会的唯一一件事就是看都不看按回车 —— 那会把真要他看的那几次也一起废掉。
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
    // 查询本身是同步遍历磁盘的（见 queryMirrorStatus 的超时说明），
    // 就地跑的话这两句永远看不到 —— 用户只会觉得按钮点了没动静。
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

// ── 提权密码（sudo + 程序自己的密码框）────────────────────────
//
// 这一页的 root 步骤一律经**一次** sudo。为什么不用 pkexec（这一条是改过的）：pkexec 找
// 授权 agent 有两条路 —— ① 会话里的 polkit D-Bus agent（弹 GUI 框，不需要终端）；② 它自己
// 起一个文本 agent，那条要打开调用者的控制终端 /dev/tty。本程序实际的起法（ssh 里的会话、
// VNC 桌面、容器、start.sh 拉起来的进程）没有会话总线、没有 polkit agent，两条都不成立。
// pkexec 的原话（本机复现）是："Error creating textual authentication agent: Error opening
// current controlling terminal for the process (`/dev/tty'): No such device or address" ——
// 既弹不了框，也直接失败，界面只能报"提权授权连不上"。sudo -S 从 stdin 读密码：不需要终端、
// 不需要 agent，框由程序画。密码在整批里共用一次（合成一条脚本的理由，见 bundlePrivSteps），
// 由 NasController 喂给 sudo 的 stdin（见 startStep 的注释）。
//
// 代价要说清：这一条要求**这个账号在 sudoers 里**，密码是它自己的密码 —— 不在 sudoers 的人
// 这一条必挂，界面会说"sudo 说这个账号没有权限"。以 root 起程序（部署的 start.sh 那套）时
// 提权前缀为空，整段跳过：不弹框、不碰授权。
bool NasPage::askSudoPassword(const QString &title, QString *pw)
{
    // 判据在 AdminHelper（文件挂载页共用同一条）。这一格只负责把"取消"与"格子空着"
    // 翻成页面里的说法。空密码不喂：sudo 读不到密码会自己报，程序不替它编失败。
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
    return NasController::privLabel(steps);   // 判据在控制器（文件挂载页共用同一条）
}

void NasPage::runPrivPlan(const QVector<NasController::Step> &steps, const QString &title)
{
    // 只问有提权步的批：nasrs 那几条以普通用户跑才有正确的文件属主，问密码是白问。
    // 这一条判据在控制器（文件挂载页共用），页面只负责把自己的措辞写在状态栏。
    QString pw;
    if (NasController::needsPriv(steps) && !askSudoPassword(title, &pw)) return;   // 取消
    m_ctl.setSudoPassword(pw);
    m_ctl.run(steps);
}

// ── 页顶通栏：一键安装依赖的组件（dnf / apt-get / pacman）─────
//
// 为什么这一条走 sudo + 密码框，而本页其余 root 步骤走 pkexec：
// pkexec 只给一个授权对话框，装包那几十行输出（哪个在下、哪个装不上）没有
// 落点，失败了也只剩"退出码 1"一句。sudo -S 把进程留在我们自己手上，输出能
// 直接流进页面里的日志框。两条都是提权，没有另起第三套 —— 免密判定与
// "密码错了再问一次"的判据都复用 AdminHelper。
void NasPage::onInstallAllDepsClicked()
{
    if (m_installProc && m_installProc->state() != QProcess::NotRunning) {
        setStatus("上一次安装还在跑，等它结束再点", true);
        return;
    }
    // 重探一次再用：从页面刷到现在，用户可能自己装了包，也可能刚接上网络。
    // 要紧的是「确认框里看到的缺失项」和「真去装的那批」来自同一次探测。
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
        // 这条必须弹窗，不能只写状态栏。这里曾经只写状态栏：点一个大通栏按钮
        // 期待一个确认框，结果只有一行小字，用户读成"程序没反应"（实测用户就是
        // 这么报的）。状态栏在按钮那一行里，容易被当成进度提示。
        QMessageBox::warning(this, "一键安装帮不上", msg
                             + QString("\n\n这一格（mergerfs 合并目录）在检测不到 mergerfs 时"
                                "只会显示「检测不到 mergerfs」，创建与挂载都会停在那一句，"
                                "不会假装成功。"));
        return;
    }
    m_installPlan = plan;

    // 确认框：把「缺什么 → 装哪个包」和「会跑哪几条命令」都摊开。
    // 装包会改整个系统的状态，看过命令再点确认才算真确认。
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

// 取 sudo 密码。免密（sudo -n 直接过）就不问 —— 已经能免密的人还弹框，
// 只会教会用户"随手回车"，那比不弹更危险。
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
        // 合流：apt/dnf 的进度和报错本来就交错出现，分成两栏就看不出先后。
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

    // 免密就走 -n：不加 -S，sudo 就不会去读 stdin，也不会等不到密码挂在那儿。
    if (password.isEmpty()) {
        m_installProc->start("sudo", { "-n", "bash", "-c", m_installPlan.script });
    } else {
        // -p "" 让 sudo 别打印提示语，否则那句"请输入密码"会混进日志第一行，
        // 看起来像是我们输出给用户的字。
        m_installProc->start("sudo", { "-S", "-p", "", "bash", "-c", m_installPlan.script });
        m_installProc->write((password + "\n").toUtf8());
        // 密码只经这一次 stdin：不落盘、不进日志、不存成成员变量
    }
    m_installProc->closeWriteChannel();

    m_installAllBtn->setEnabled(false);
    m_installAllBtn->setText("安装中…（输出见下方日志）");
    setStatus("安装中…");
    m_installTimer->start(kInstallTimeoutMs);

    // Jellyfin 那一格的安装按钮与页顶通栏共用同一条进程、同一个日志框、同一套
    // 密码重来规则。收尾也共用（见 onInstallFinished），所以这里要一起按住，
    // 不然装 Jellyfin 时页顶按钮亮着，点下去会并发起第二条安装。
    if (m_installKind == InstallKind::Jellyfin && m_jfInstallBtn) {
        m_jfInstallBtn->setEnabled(false);
        m_jfInstallBtn->setText("安装中…（输出见下方日志）");
    }
    refreshJellyfinBox();   // 徽标跟着说"安装中"，按钮显隐照 busy 重算
}

void NasPage::appendInstallLog(const QString &chunk)
{
    // \r 也算换行：包管理器用回车刷新同一行进度，不切开的话整个下载过程会
    // 变成一条几万字符的"单行日志"，在框里根本翻不动。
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
    // 状态行报最后一行非空输出：包管理器的进度就靠它说话，
    // 比"安装中…"三个字有用。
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
        refresh();     // 重新探测：装完就该看到缺的少了几项
        if (m_installKind == InstallKind::Jellyfin) {
            // 安装脚本的末尾两条是 is-active 与 curl 8096，所以退出码 0 意味着
            // "真在服务"，不是"文件落位了"。这里照重探后的状态说，不照退出码说。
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

    // 密码错：只给重来一次的机会。判据是 AdminHelper 那张英文串表 —— sudo
    // 被本地化成中文时这里认不出来，表现是"不重试、直接报错"，而日志里仍是
    // sudo 的原话，不会把人引向错误结论。
    if (m_installAttempts < 1 && AdminHelper::isAuthFailure(m_installLog->toPlainText())) {
        ++m_installAttempts;
        setStatus("sudo 密码不对，再输一次", true);
        askInstallPassword();
        return;
    }

    if (!normal) { setStatus("安装进程异常结束（被信号杀死？）", true); return; }
    setStatus(QString("安装失败（退出码 %1），完整输出见下方日志").arg(exitCode), true);
}



// ── 扩展服务页 ────────────────────────────────────────────
//
// v1 的「电视墙」只做只读索引：扫目录、认视频文件、读已有 nfo。
// 不重命名、不删除、不改任何媒体文件，也不写任何用户目录。
// 刮削的在线部分本机不可用（TMDB 不可达、omdb 需 API key、无 ffmpeg），
// 所以这里一律如实标注来源，绝不显示编造的标题或封面。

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

    // ── 网页版文档管理 ──
    // 位置在电视墙上面：这一格是"装一个常驻服务"，电视墙是"扫一次目录"，
    // 前者的后果（写 /etc、起 root 进程、开一个网络端口）比后者重。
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
    m_docsPort->setToolTip("1024–65535。这一版没有认证，端口只在内网里暴露。");
    dRow->addWidget(m_docsPort);
    docsv->addLayout(dRow);

    // 三个模式都摆出来，是为了把"后面要接哪一种"写清楚。只有第一项被实现，
    // 另两项是灰的 —— 一个点了会生效、而实际不生效的按钮是假的安全感。
    m_docsAuthNone = new QRadioButton("暂时不认证（占位）");
    m_docsAuthNone->setChecked(true);
    m_docsAuthSystem = new QRadioButton("跟随系统账密（验 /etc/shadow 里的 SHA-512 crypt）");
    m_docsAuthSystem->setEnabled(false);
    m_docsAuthSystem->setToolTip("未实现。算法在 nasrs 里已经对着 openssl 验过，"
                                 "登录链路还没接。这一项点了不会生效，所以是灰的。");
    m_docsAuthLocal = new QRadioButton("本工具自研账密（nasrs 自己保存哈希）");
    m_docsAuthLocal->setEnabled(false);
    m_docsAuthLocal->setToolTip("未实现。同上。");
    docsv->addWidget(m_docsAuthNone);
    docsv->addWidget(m_docsAuthSystem);
    docsv->addWidget(m_docsAuthLocal);

    m_docsAuthNote = new QLabel();
    m_docsAuthNote->setWordWrap(true);
    m_docsAuthNote->setTextFormat(Qt::RichText);
    m_docsAuthNote->setProperty("role", "note");
    docsv->addWidget(m_docsAuthNote);   // 文案由 refreshDocsStatus 写：必须与后端真跑的模式同源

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

    // systemd 版本写在安装之前看得见：这一格的单元正文是按它裁的，
    // 老 systemd 上少的那一道防护要提前说，不能等上传失败再倒推。
    m_docsSysd = new QLabel("正在读 systemd 版本…");
    m_docsSysd->setWordWrap(true);
    m_docsSysd->setTextFormat(Qt::RichText);
    m_docsSysd->setProperty("role", "mute");
    docsv->addWidget(m_docsSysd);

    // 防火墙这一行写"用哪套、重启后保不保持"，在安装之前就能看见：开端口是
    // 这台机器上的公共改动，不是这一格私有的事。三种工具的持久化语义各不相同
    // （firewalld 要 --reload、ufw 自带、iptables 要另存到本机认的路径），
    // 写死任何一种都会在换机器时变成假话。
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
    // 这一格要真的摆进布局。只建 QGroupBox 和它的内部布局、不 addWidget，
    // 它就是一个没有父的顶层控件 —— 页面上根本不存在，而代码看起来"写完了"。
    // （我第一版就是这样，探针里 10 条断言全挂，包括"徽标不存在"这种看着像
    // 断言写坏了的现象。）
    v->addWidget(docs);

    // ── 电视墙 ──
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

    // 依赖自检：本机实测缺什么就写什么。这栏存在的意义是让人不必
    // 猜「为什么没有封面」—— 不说清楚就会被当成程序坏了。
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
    // 不设固定高度：给 stretch 让它吸收富余空间，这样扩展页的整体高度
    // 会随窗口收缩，导出页那边同高的空白也就跟着变小。写死 190 会让
    // 扩展页始终占 700px，标签页同高后导出页只剩一片空白。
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

    // ── 接外部媒体服务：装、起停、把路径交出去。明确「不实现 API」，理由写在这里 ──
    //
    // 这一格原来是一段写死的 apt 命令，本机实测它是假的：openEuler 26.09 的源里
    // 没有 jellyfin（`dnf list --available 'jellyfin*'` 直接 No matching Packages），
    // Jellyfin 官方的 RHEL/Fedora dnf 仓库已经撤掉（返回 410），apt 系也要自己加源
    // 才有包。所以这里给的是真能跑的那条：官方 tarball（见 planJellyfinInstall 的注释）。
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

    // 徽标 + 状态行：徽标只说"这一格现在能不能用"，具体缺哪样在状态行里。
    auto *jfMeta = new QHBoxLayout();
    m_jfPill = new QLabel("检查中…");
    m_jfPill->setProperty("role", "pill-warn");
    m_jfStatus = new QLabel();
    m_jfStatus->setWordWrap(true);
    m_jfStatus->setProperty("role", "mute");
    jfMeta->addWidget(m_jfPill);
    jfMeta->addWidget(m_jfStatus, 1);
    jfv->addLayout(jfMeta);

    // 建库路径：这一格真正的交接物。它由程序从挂载表算，不是输入框 —— 给输入框
    // 就等于允许把库路径写成 / 或某个挂载点本身（与镜像那两栏同一理由）。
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

    // 放开 8096 走的是和文档服务同一条公共组件。Jellyfin 装完之后局域网连不上，
    // 十有八九是这一条 —— 而这一格原来只说"局域网里 http://本机:8096"，把
    // 防火墙的事留给用户自己猜。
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
    // 起页面时读一次真状态（不缓存），并填一次共享根候选。这两条放在最后：
    // 徽标与状态行这时已经建好，读到的东西才有落点。
    fillDocsCombo();
    readSystemdVersion();
    readFirewallEnv();
    refreshDocsStatus();
    // 滚动包一层。不包的话扩展页内容多高就占多高（实测 700px），而标签页
    // 必须同高，导出页（258px）下面就只剩一片空白。包了之后窗口给多高用
    // 多高，超出才出滚动条 —— 标签页高度不再被最高那页顶起来。
    //
    // 不给导出页硬塞内容：没有真实信息可放时，留白比编一块面板好。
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
        // 在线源是运行期才知道的，这里只说明状态，不下结论说永久不可用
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
    // 只扫成员分区自己的挂载点，不去遍历整块盘，更不去碰 /。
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
    QHash<QString, int> dirCounts;   // 目录 → 这一轮扫出的影视文件数
    qint64 visited = 0;
    // 两个上限都要能被区分出来：扫到一半停手 和 真的扫完了，
    // 对用户是两个完全不同的结论。混报会让缺文件的分区看起来像没影视。
    bool truncatedWalk = false;
    bool truncatedRows = false;
    constexpr qint64 kMaxVisit = 60000;   // 再大会让界面假死几分钟
    for (const QString &rootDir : roots) {
        QDirIterator it(rootDir, QDir::Files,
                        QDirIterator::Subdirectories | QDirIterator::FollowSymlinks);
        while (it.hasNext()) {
            const QString path = it.next();
            if (++visited > kMaxVisit) { truncatedWalk = true; break; }
            const QFileInfo fi(path);
            const qint64 sz = fi.size();
            if (!Nas::isVideoFile(path, sz)) continue;   // .ts 歧义在模型层处理

            Nas::NameGuess g = Nas::guessFromFileName(fi.fileName());
            // 同目录同名 .nfo 才认，避免把别的条目的元数据张冠李戴
            QString nfoPath = fi.absolutePath() + "/" + fi.completeBaseName() + ".nfo";
            QFile nf(nfoPath);
            Nas::NfoInfo n;
            if (nf.open(QIODevice::ReadOnly | QIODevice::Text))
            {
                // Qt6 的 readAll() 没有 maxSize 重载。nfo 正常只有几 KB，
                // 但扫描的是用户目录，得防一个超大文件把界面冻住。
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
                // 来源如实标：把推断包装成"已刮削"是骗人
                r.src = g.title.isEmpty() ? "未识别" : "文件名推断";
            }
            r.file = fi.fileName() + " · " + Nas::humanSize(sz);
            rows << r;
            // 顺手记下**目录**（建库要的是目录，不是文件）。不额外扫盘：
            // 这一份是扫描的副产品，Jellyfin 那一格直接读它。
            dirCounts[fi.absolutePath()]++;
            if (rows.size() >= 400) { truncatedRows = true; break; }
        }
    }

    // 目录按"这一轮扫出的文件数"从多到少，同数按路径字典序。顺序必须稳定：
    // 重扫一次就换一批目录，用户会以为是扫描在随机取。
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
        // 空结果就说空结果。继续挂着「文件名推断不可信」那段，
        // 会让人以为有条目被藏起来了。
        m_tvNote->setText(QString::fromUtf8(
            "所选分区下没有找到影视文件。若影视放在别的目录，"
            "把那个目录所在的分区选上再扫。"));
        setStatus(QString::fromUtf8(
            "电视墙：所选分区下没有影视文件（只读，未改动任何文件）"));
    } else if (truncatedWalk || truncatedRows) {
        // 说清楚没扫完，而不是给一个看起来完整的数字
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
    syncTabHeight();   // 这段说明的折行数变了，标签页高度要跟着重算
}

// ══════════════════════════════════════════════════════════════════════════
// Jellyfin（影视那格）：装、起停、把建库路径交出去
// ══════════════════════════════════════════════════════════════════════════

// 与 PortalPage::browserExecutable() 同一份候选表，同一理由：起浏览器时不经过
// mime 数据库（那条在没配置过的机器上会静默失败），直接起一个真存在的可执行文件。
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

// 建库要填的路径：由程序从挂载表算，**不是输入框**。给输入框就等于允许把库根
// 写成 / 或某个挂载点本身（与镜像那两栏同一理由：那会把系统目录交给媒体服务扫）。
// 顺序：① 本工具已经认领的 mergerfs 挂载点（这一格的工作区，与 SMB 导出同源）
// ② 面板上选中的第一块已挂载分区 ③ 最大的非系统已挂载分区。三条都落空就返回
// 空串 —— 这一格会说"没有可建议的挂载点"，不会猜一个路径。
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

// 这一格重画的唯一入口。徽标只说"整不整体"，缺的每一项在状态行里点名 ——
// "已装"三个字盖住"缺 web"这种状态，是这一格最难查的那种坑（服务起得来、界面空白）。
void NasPage::refreshJellyfinBox()
{
    if (!m_jfPill) return;   // 扩展页还没建（构造顺序）；按钮建好后才有东西可画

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

    // 状态行：逐条说缺哪样。三样缺的表现完全不同（缺 web 界面空白、缺 ffmpeg
    // 扫库报错、没跑连不上），所以不合并成"已装"。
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

    // 建库路径。这是这一格真正的交接物：Jellyfin 的建库向导里要填的就是这一行。
    const QString media = jellyfinMediaPath();
    m_jfPath->setText(media.isEmpty()
        ? QString::fromUtf8("<b>没有可建议的媒体库路径</b>：本机没有已挂载的非系统分区。"
                            "先挂载一块数据盘（页面上那一排盘位），这一行才会给出路径。")
        : QString::fromUtf8("Jellyfin 建库要填的路径：<b>%1</b>"
                            "（从挂载表算。已存在的目录只建不删，不动里面任何东西。）")
              .arg(media.toHtmlEscaped()));

    // 上一次扫描扫出来的目录（扫描的副产品，不额外扫盘）。没扫过就说没扫过。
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

    // 按钮显隐照状态算：装了还摆"安装"、没单元还摆"起停"，都是把这一格画成
    // "程序坏了"的样子。安装进行中一律按住（与页顶通栏共用同一条进程）。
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

// 安装。走页顶通栏那条共用的安装流（同一条 QProcess、同一个日志框、同一套密码
// 重来规则），所以这里只负责：守卫 → 算计划 → 确认 → 把计划交给那条流。
void NasPage::onJellyfinInstallClicked()
{
    if (m_installProc && m_installProc->state() != QProcess::NotRunning) {
        setStatus("已经有一安装在跑（页底日志看得到过程）。等它结束再点这个按钮。", true);
        return;
    }

    // 确认框里说"缺 ffmpeg"必须照刚探到的状态，不能照上次刷新时的缓存：
    // 用户在页顶装完 ffmpeg 再来装 Jellyfin，缓存会说谎。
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
    if (steps.isEmpty()) return;   // 没有单元文件，或用户在确认框里说了不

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
// ① 有浏览器就直接起它，不经过 mime 数据库（那条在没配置过的机器上静默失败）
// ② 退到 xdg-open，收它的 stderr —— 失败必须说出来，不能点了没动静
// ③ 两条都没有就把地址报出来：粘到任何一台能连这台机器的电脑上都一样用。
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

// ── 网页版文档管理：下拉数据源 / 状态 / 安装 / 停止 / 拆除 / 打开 ─────
//
// 这一格守的一条：共享根**只能**是 /mnt 下的挂载点。所以界面不给自由文本输入框，
// 只给下拉 —— 判据只有做成"人只能照做的形状"才守得住（服务端 canon_root 再判
// 一次，因为配置文件是人在终端里改得动的东西）。

void NasPage::fillDocsCombo()
{
    QStringList mps;
    for (const NasBoardWidget::Disk &d : m_disks)
        if (!d.mountpoint.isEmpty()) mps << Container::hostViewPath(d.mountpoint);
    const QStringList cands = Nas::docsRootCandidates(mps);

    // 保留当前选择：refresh 在安装/停止之后会再跑，把用户刚选的目录弹回第一项，
    // 等于在点安装之前偷偷改掉"我选的是哪个"。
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
                // 判据不是 is-active 的输出。本机实测：对**不存在**的单元，
                // is-active 也回 "inactive"（退出码 4）。所以"没装过"与"装过、
                // 停着"在 is-active 里是同一个词 —— 而这两个的下一步动作不一样
                // （重装 vs 启动）。用 LoadState 分：not-found = 单元不在，
                // loaded 才看 ActiveState。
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
                    // activating / failed / 读不出的一律原样写出来，不套进上面三种
                    m_docsPill->setText("状态：" + (active.isEmpty() ? "读不到" : active));
                    setRole(m_docsPill, "pill-warn");
                }

                // 配置里的实际值：0640、root 组 —— 普通用户读不到。读不到就明说，
                // 绝不显示"配置里的端口是 8097"（那是编出来的）。
                QFile f(QString::fromUtf8(Nas::kDocsConfigPath));
                const bool readable = f.open(QIODevice::ReadOnly | QIODevice::Text);
                m_docsConfigPort = 0;   // 读不到就是"没有依据"，拆除时不生成收回端口的命令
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
                    // 拆除时要收回的是配置里这一条端口规则，不是界面填的那个数
                    // （装完之后改过界面端口不重启服务，配置才是真相）。
                    m_docsConfigPort = pr.toInt();
                    m_docsStatus->setText(QString("配置里实际生效的：共享根 %1，端口 %2，认证 %3。"
                                                  "这一份是从 %4 读出来的，不是从界面填的值推的。")
                                              .arg(real).arg(pr)
                                              .arg(au).arg(QString::fromUtf8(Nas::kDocsConfigPath)));
                    // 后端真跑的模式只认配置这一个来源。界面那三个单选是说明
                    // "后面要接哪一种"，不能拿它当"当前是什么"。
                    m_docsAuthNote->setText(au == QLatin1String("none")
                        ? QString("<b>这一版没有认证（auth = none）。</b>同网段里知道这个端口的人"
                                  "就能读写共享目录。<br>「跟随系统账密」用的 SHA-512 crypt 已对着 "
                                  "openssl 逐字符验过（nasrs 的 cargo test），登录链路还没接，"
                                  "所以那两项是灰的。")
                        : QString("配置写的认证模式是 %1。<b>本服务只实现 none（不认证）</b>，"
                                  "服务起时会如实打印「未实现，按 none 跑」。").arg(au));
                } else {
                    const QString root = m_docsRoot->currentData().toString();
                    m_docsStatus->setText(QString("这一格现在填的：共享根 %1，端口 %2。配置文件 %3 是 "
                                                  "0640（root 组），普通用户读不到 —— 实际生效的根与端口"
                                                  "这里读不到，我不编。")
                                              .arg(root).arg(m_docsPort->value())
                                              .arg(QString::fromUtf8(Nas::kDocsConfigPath)));
                    m_docsAuthNote->setText(
                        "<b>这一版没有认证（后端只实现 auth = none）。</b>同网段里知道这个端口的人"
                        "就能读写共享目录。<br>「跟随系统账密」用的 SHA-512 crypt 已对着 openssl "
                        "逐字符验过（nasrs 的 cargo test 全过），登录链路还没接，所以那两项是灰的。");
                }
            });
    // 一次 show 拿齐三个属性（is-active 的单词分不出"没装过"与"停着"，见上）
    p->start("systemctl", { "show", QString::fromUtf8(Nas::kDocsUnitName),
                            "-p", "LoadState", "-p", "ActiveState", "-p", "FragmentPath" });
}

// 读这台机器真跑着的 systemd 版本。非提权命令（systemd-analyze --version 普通用户
// 就能跑），失败就说读不到，不猜一个版本号。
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

// 本机用哪套防火墙。"装了"与"在跑"必须分开读 —— 装了 firewalld 而没跑时给它
// 加规则，规则进的是区域配置文件，运行时根本不拦，加与不加外部都能连上，
// 界面会显示已放开而什么都没改。is-active 对普通用户就能跑（本机实测），
// 退出码 0 = 在跑。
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
    // 传给控制器的是 none。页面就算点了 system 也不传 system：那会写一份
    // "界面上写着跟随系统账密、服务按不认证跑"的配置 —— 假的安全，比没有安全更糟。
    const QString auth = "none";
    const QVector<NasController::Step> steps =
        m_ctl.planDocsInstall(root, port, auth, m_docsSystemdVersion, m_fwEnv);
    if (steps.isEmpty()) {
        setStatus("计划没生成（引擎找不到，或共享根/端口不合法），已中止。", true);
        return;
    }
    // 确认框的标题里带着"没有认证"这一句：这一格开的是整一个网络端口，
    // 授权闸上写的必须是真状态，不能只写在页面上面一行小字里。
    const auto go = confirmSteps(steps, "安装并启动网页文档服务（这一版没有认证）");
    if (go.isEmpty()) return;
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

// 拆除要确认：它删的是这一格自己写的两个文件（单元 + 配置）。共享目录里的
// 文件一个都不动 —— 这一句写在确认框里，不写在按钮的 tooltip 里。
void NasPage::onDocsRemoveClicked()
{
    // 顺带收回这一格开的那一条端口规则。端口从配置读（m_docsConfigPort）：
    // 配置读不到时是 0，计划不生成任何防火墙命令 —— 没有依据时猜一个端口去删，
    // 删掉的是别人开的规则。这一句写在确认框里，人在按"是"之前要看到它。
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

// Jellyfin 的 8096。计划走公共组件（Nas::firewallOpenRule），这一格不重写
// ufw/iptables 的细节：三份各自实现的话，第三份的 --reload/持久化一定与
// 前面两份不一致（这是把开端口做成公共组件的全部理由）。
void NasPage::onJellyfinFirewallClicked()
{
    const int port = 8096;   // Jellyfin 的默认端口。这一格只讲 Jellyfin，写死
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
    // 地址用这一格填的端口。实际生效的端口读不到（配置 0640），所以这一句要说清
    // 是"这一格填的"，不能让人以为打不开是服务的问题。
    const QString url = QString("http://127.0.0.1:%1").arg(m_docsPort->value());
    openLocalUrl(url, QString::fromUtf8("这一版没有认证。端口是这一格填的值；"
                                        "局域网里换成 本机IP:同样的端口。"));
}

// jellyfin 能不能读建库要填的那个目录。以 jellyfin 自己的身份问内核，
// 不是从权限模式推（见 planJellyfinReadCheck 的注释：本机 vol3 的媒体文件正是这种）。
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
        // 两种空计划都点名，不点下去没反应：白名单外的路径（中文目录名）与
        // 没装 jellyfin。后者本来按钮就不摆，这里兜住"刚探测完被卸了"这种。
        setStatus(QString::fromUtf8("这一条检查没有生成：路径「%1」不在白名单"
                                    "（只收程序算出来的挂载点下的路径，中文目录名会被拒），"
                                    "或 jellyfin 没装。").arg(path), true);
        return;
    }

    const QVector<NasController::Step> go = confirmSteps(steps,
        QString::fromUtf8("检查 jellyfin 能不能读 %1（只读）").arg(path));
    if (go.isEmpty()) return;

    // 记下这一条路径：完成时要点名它。进程跑着的时候用户换了分区，
    // 说明就会指向没检查过的那个目录（SMB 那几条同一套理由）。
    m_pendingJellyfinPath = path;
    m_pendingRun = RunKind::JellyfinCheck;
    m_jfCheckBtn->setEnabled(false);
    m_jfPill->setText(QString::fromUtf8("检查中…"));
    ::setRole(m_jfPill, "pill-warn");
    setStatus(QString::fromUtf8("正在以 jellyfin 的身份检查 %1…").arg(path));
    runPrivPlan(go, privLabel(go));
}
