#ifndef NASPAGE_H
#define NASPAGE_H

#include <QWidget>
#include <QVector>
#include <QStringList>
#include <QLabel>
#include <QPushButton>
#include <QComboBox>
#include <QLineEdit>
#include <QSpinBox>
#include <QVector>
#include <QProcess>          // 槽签名里要用 QProcess::ExitStatus
#include "nasmodel.h"
#include "nasboardwidget.h"
#include "nascontroller.h"

class QCheckBox;
class QLabel;
class QButtonGroup;
class QTabWidget;
class QFormLayout;
class QTableWidget;
class QPushButton;
class QRadioButton;
class QWidget;
class QPlainTextEdit;
class QTimer;

// ─────────────────────────────────────────────────────────────
//  NAS 页面：挑分区 → 拖线组 RAID → 导出 iSCSI
//
//  分工：
//   NasBoardWidget  只管画与报"用户想连谁"，无副作用
//   NasController   只管生成/执行命令，不碰界面
//   NasPage         夹在中间：拦下危险操作、把结论翻译给人看
//
//  安全线（改动前请先读）：
//   - 拖线本身**不碰磁盘**，随便试
//   - 「创建阵列」和「导出 iSCSI」是两条独立确认：阵列建成了还不一定对外
//   - 破坏性命令必须逐条展示给用户，不接受一次性"我确认了全部"
// ─────────────────────────────────────────────────────────────
class NasPage : public QWidget
{
    Q_OBJECT
public:
    explicit NasPage(QWidget *parent = nullptr);

public:
    // 仅供离线行为探针使用：设定成员并走与点击完全相同的同步路径。
    // 刻意复用 onSlotClicked 之外的同一段逻辑，避免测试走的是另一条代码
    // 路径（那样测试通过也说明不了线上行为）。
    void setMemberDevicesForTest(const QVector<QString> &devices);
    // 探针没有"用户在卷名格里打字"这条路径，给它一个直通入口
    void setVolumeNameForTest(const QString &name);

    // 同样是探针专用：塞进一个假的探测结果，然后走与 refresh() 完全相同的
    // 那段同步代码（右上角缺失提示 + 页顶通栏按钮的显隐）。装齐之后按钮该
    // 消失这种结论，只有能喂出"装齐了"这个状态才测得到 —— 真机上不一定缺
    // 东西，靠真机状态去断言等于让探针看机器脸色。
    void setEnvForTest(const NasController::Env &env);

    // 同样是探针专用：塞进一组假的盘，绕开 lsblk。
    // 没有这个钩子，镜像那几条断言就得看跑探针这台机器的磁盘布局脸色 ——
    // 本机所有分区都在同一块系统盘上，"两份在不同盘"这条正常路径根本无法出现。
    // 刻意与 setMemberDevicesForTest 分开：先灌盘、再灌成员，顺序反了会被
    // refresh() 用真 lsblk 覆盖掉。
    void setDisksForTest(const QVector<NasBoardWidget::Disk> &disks);

protected:
    // 整页是 QScrollArea 里的一张内容卡片，宽度跟着视口走。状态栏那句长确认语
    // （点「知道了」之后的"已确认：…坏盘时两份一起没…"）如果不做省略，
    // QLabel 的 minimumSizeHint 就是整句话的宽度 —— 它会顺着布局把内容卡片的
    // 最小宽度顶到 1500px 以上，页面于是"横向扩展了"、右侧被裁（这页的横条按
    // 设计是关掉的）。这里盯状态栏标签自己的尺寸变化，一变就重算省略：
    // 用 NasPage::resizeEvent 读不到它的新宽度（那一刻子控件还没排完）。
    bool eventFilter(QObject *watched, QEvent *e) override;

private slots:
    void refresh();                       // 重新枚举分区与环境
    void onSlotClicked(const QString &device, int slotIndex);
    void onSlotRejected(const QString &device, int slotIndex, const QString &why);
    // 点中的分区属于某个现存的合并卷/镜像：把那套的成员一起选上，并把引擎
    // 切到对应的路线。返回 true = 已处理（调用方不要再走"单个加入/拒绝"）。
    bool selectExistingArrayFor(const QString &device);
    // 挂载点 → 盘位上的设备路径（面板上没有这块盘时返回空串）
    QString deviceForMountPoint(const QString &mountPoint) const;
    // 现存 mergerfs 卷的成员被选中时，mdadm 必须禁用（会抹掉这些分区）
    bool mdadmAllowedForSelection() const;
    void onEngineChanged(int index);
    void createArray();
    void exportIscsi();
    void onExportClicked();            // 按当前模式分派到 iSCSI / SMB
    void exportSmb();                  // 写 SMB 片段并 reload
    void removeSmb();    void teardownIscsiInternal();                  // 删除片段并 reload
    void teardownIscsi();
    void showStepLog(int index, bool ok, const QString &output);
    void onAllFinished(bool success);
    // 缺 Samba 密码时当场问、当场设（两次输入一致 → smbpasswd -s -a）。
    // 密码只走子进程 stdin，不进命令行、不进日志。
    void askSambaPassword(const QString &user);

    // ── 页顶通栏「一键安装依赖的组件」（dnf / apt-get / pacman）──
    // 分四步是因为提权可能失败要重来，而装包是异步的：
    // 点击（确认） → 取密码 → 起进程 → 收输出/收尾。
    // 刻意**不走** NasController 那条 Step 队列：它按条 pkexec，
    // 而装包要"一次授权 + 全程输出可见"。
    void onInstallAllDepsClicked();
    void askInstallPassword();                  // 弹 sudo 密码框（可能要重来）
    void startInstall(const QString &password); // 真正起进程；空密码 = 免密
    void onInstallOutput();                     // 流式追加包管理器的输出
    void onInstallFinished(int exitCode, QProcess::ExitStatus status);

private:
    // 把画板上的连线收集成可执行的 Plan
    Nas::Plan currentPlan() const;
    void updateSummary();
    // 按成员数刷新导出区：恰好 1 个才允许 SMB；从 >1 掉到 1 时自动切 SMB
    void syncExportMode(int memberCount);
    void refreshSmbWarning();
    // 标签页高度按当前页重算（见 PageSizedTabWidget）。任何改变页内显隐或
    // 折行的刷新之后都要调 —— sizeHint 变了不通知布局，布局不会重新给高度。
    void syncTabHeight();
    QWidget *buildExtensionsTab();
    void refreshTvDeps();
    void onTvScanClicked();
    // Jellyfin 那一格要用的两个小工具：
    //   jellyfinMediaPath()  建库该填哪个路径。mergerfs 卷的**真挂载点**优先
    //     （它是从挂载表读来的，不是用户打的字），没有就退回所选分区的挂载点。
    //   browserExe()         浏览器候选，与门户那一套同源（见 portalpage.cpp 的
    //     browserExecutable）。不引 QDesktopServices：起浏览器要走 mime 数据库，
    //     失败在界面上是"没反应"，这里要收 stderr 把失败说出来。
    QString jellyfinMediaPath() const;
    QString browserExe() const;
    QWidget *buildRaidFsBox();  // 「RAID 带区卷」页里 mergerfs 的合并目录框
    void refreshRaidFsStatus();
    // 已经在阵列/合并卷里的分区 → 盘位下面的彩线 + 一行图例。
    // 只画不拦：能不能选是 Nas::judge 的事，这里只解决"他看不见"。
    void refreshArrayMarks();
    // 启动后第一次刷新时，把 nasrs 元数据里的镜像组合回填进底部 RAID 页：
    // 自动按主→副选中关联分区、填卷名、恢复删除与定时勾选。只回填一次。
    void restoreMirrorFromMeta();
    // 同一时刻把"已建立的 mergerfs 卷"回填进底部 RAID 页：引擎切 mergerfs、成员 =
    // 全部 source 的分区、挂载点 = 真挂载点、策略 = 记录值。只回填一次。
    // 未挂载的卷靠这个回填才能重挂（两条按钮：「重新挂载」照记录挂回它自己那个
    // 目录、「创建并挂载」挂①那一格填的目录），彩线与条带序号也是这么出来的。
    void restoreMergerFromMeta();
    void onMountFsClicked();
    // 「重新挂载」：把元数据里记着的那套（挂载点 + 成员 + 策略）原样挂回去。
    // 与「创建并挂载」的分别全在参数从哪儿来：那条用①那一格填的目录和②选的那条
    // 策略，这一条用记录里的值。记录里的挂载点不是 /mnt 直接子目录时（/data/merged
    // 那种），①那一格装不下它，这一条是唯一能挂回原处的路。
    void onRemountFsClicked();
    void onUmountFsClicked();
    void onInstallFuseClicked();

    // ── Jellyfin 那一格（扩展服务页）──
    // 装 / 起停 / 打开界面 / 读检，四条各自一条确认，不合并：
    // 「装」是改系统（一次授权 + 全程输出），「起停」是 systemctl 一条命令，
    // 「打开界面」零副作用，「读检」是只读查询。合并成一条会让最轻的那条
    // 也走强确认，最重的那条反而看不见输出。
    void onJellyfinInstallClicked();
    void onJellyfinStartStopClicked();
    void onJellyfinOpenClicked();

    // ── 网页版文档管理（nasrs docs serve）──
    // 三个动作分开：安装并启动（写配置+单元、enable --now）、停止（只停，
    // 单元与配置留着）、拆除（禁用+删单元+删配置）。"停一下"与"以后开机
    // 别自己起"是两件事，合在一个按钮里必然有一半的动作是隐式的。
    void onDocsInstallClicked();
    void onDocsStopClicked();
    void onDocsRemoveClicked();
    void onDocsOpenClicked();
    // 起页面时、以及每次安装/停止/拆除之后都读一次真状态（systemctl is-active
    // 与配置里的端口）。状态不缓存：缓存的状态在用户自己 systemctl 之后就是假话。
    void refreshDocsStatus();
    // 读一次 systemd 版本（非提权，能读）。读不到就把 0 传下去，让单元正文走
    // 240 以前那套，并在格子里说明"读不到"—— 不是猜一个版本。
    void readSystemdVersion();
    // 探测这台机器用哪套防火墙（firewalld / ufw / iptables / 都没有）与
    // iptables 的持久化位置。判据是"装了"与"在跑"两条：装了没跑的 firewalld
    // 加规则不生效，这一层只能真探测，写死结论会骗人。
    void readFirewallEnv();
    // 共享根下拉的数据源：只列 /mnt 下的挂载点（从已枚举的盘位里取，不另读挂载表）。
    void fillDocsCombo();
    // "有浏览器就起它，否则退 xdg-open，都没有就把地址报出来"收一份，
    // Jellyfin 与网页文档共用。两份各写一遍迟早会写出两种"打不开"的说法。
    void openLocalUrl(const QString &url, const QString &successNote);
    void onJellyfinCheckClicked();
    // 放开 Jellyfin 的 8096/tcp。走的是和文档服务同一条公共组件（见
    // Nas::firewallOpenRule 的注释）：这条格子里再写一份 ufw/iptables 细节，
    // 两份的 --reload/持久化一定会有不一致。
    void onJellyfinFirewallClicked();
    // 把 m_env 里的 Jellyfin 那几个字段翻译成徽标与按钮显隐。refresh() 与
    // 安装收尾都调它，两处必须同一份判据（否则徽标说"在跑"、按钮还亮着）。
    void refreshJellyfinBox();

    // ── 软件镜像（nasrs RAID1）──
    // 与 mergerfs 那格的区别：这里的每条命令都真能跑，所以徽标写的是
    // "落后多少"，而不是"引擎未实现"。两者都在「RAID 带区卷」页里，
    // 但语义完全不同，别把它们的状态合并成一套。
    QWidget *buildMirrorBox();
    void refreshMirrorBox();              // 路径预填 + 按钮可用性
    void onMirrorSyncClicked();           // 「同步一次」
    void onMirrorCheckClicked();          // 「查副本落后多少」
    void onMirrorAccessChanged(int idx);  // 访问主副本 / 副本网
    void applyMirrorStatus(const NasController::MirrorStatus &st);

    // ── mergerfs（第三方 FUSE 合并目录，RAID0 那格现在用它）──
    QWidget *buildMergerBox();
    void refreshMergerBox();              // source 列表 + 合并目录显示 + 按钮/策略
    // 所选分区的挂载点若**恰好**等于某个已挂载 mergerfs 卷的全部成员，返回那个
    // 真挂载点（空 = 没有）。子集/超集都不算：那是要新建卷，不是沿用。
    QString adoptedMergerMount() const;
    // 真挂载点能不能被「挂载目录」这一格表达（只收 /mnt 的直接子目录）。
    // /data/merged 这种装不进来：那条路线只沿用共享路径，挂载/卸载谈不上。
    bool adoptedMountUsable() const;
    // 沿用的那套此刻是否挂在（false = 只记录着，没挂着）。「创建并挂载」的禁用
    // 条件要用它：没挂着的那套，这两条重挂入口（「创建并挂载」挂①那一格填的目录、
    // 「重新挂载」挂记录里的目录）不能禁，禁掉等于把路封死 —— 重启后 fuse 没起来
    // 正是这种状态。挂着的那套才禁：同一批分区挂两遍等于同一份数据两个入口。
    bool adoptedArrayMounted() const;
    // 元数据记着、且与当前选中成员**正对上**（m_adoptedMount）的那套 mergerfs 卷。
    // 拷一份出来，不返回指针：m_arrays 每次刷新整份重写，攥着它的引用会悬空
    // （同 selectExistingArrayFor 里那条实测崩溃）。没有记录时返回 false。
    bool recordedMergerRecord(Nas::ExistingArray *out) const;
    // 「重新挂载」的判据，一处算完：按钮的启禁用（连 tooltip）和点击守卫共用它，
    // 两处不会各说各话（同 mergerDirs / mirrorDirs 的写法）。返回空 = 可以重挂；
    // 非空时它一定是要显示给用户看的那句话 —— 按钮亮了、点下去哑掉，是这一格
    // 最不能接受的事（用户在重启后最需要的正是这条按钮）。
    QString remountBlock(const Nas::ExistingArray &rec) const;

    // 提权密码（sudo -S）。判据全部复用 AdminHelper（免密判定、失败原因），这一条
    // 只画框：机器上没有 polkit 的授权 agent 时 pkexec 连不上（它自己起文本 agent 要
    // /dev/tty，实测回 "Error opening current controlling terminal"），密码只能由程序
    // 自己问 —— 这一页的「一键安装」用的就是同一套（sudo -S + AdminHelper）。免密机器
    // 不弹框：已经能免密的人还弹框，那一格是白填的。返回 false = 用户取消，
    // 调用方不要跑这一批。
    bool askSudoPassword(const QString &title, QString *pw);
    // 把一批计划压成一行"将要跑什么"，写进密码框：用户得先看见要跑什么，再决定给不给
    // 密码。合成条的 subs 要摊开 —— 只说"一条脚本"读不出里面有什么。
    QString privLabel(const QVector<NasController::Step> &steps) const;
    // 整批的统一入口：批里有提权步就先问一次密码（整批共用），再交给控制器跑。
    // 写成一个入口而不是让每个按钮各自问：这一页十几处提权调用，逐处各写一遍
    // "问密码 + 喂密码"就是十几份可漂移的同一判据（这一页的惯例，见类注释）。
    void runPrivPlan(const QVector<NasController::Step> &steps, const QString &title);

    // 成员组合的告警与「知道了」：**两条路线共用一行**（阵列区里，不在各自那格）。
    // 同盘这件事对镜像是"零冗余"、对 mergerfs 是"没有加速也没有冗余"，话要说
    // 两遍，但确认与放行是同一套：分成两行会让用户在一行确认过之后以为另一行
    // 也确认过了。
    void onMembersAckSameDisk();
    // 放行判据只写一份：按钮可用性、mirrorDirs、mergerfs 守卫、定时器都问它。
    // 分开写必漂 —— 之前漂出来过一次：按钮亮了、定时器过了确认闸，mirrorDirs
    // 照旧把同盘当硬拒绝，用户看到"已放行"却同步不了。
    bool membersGateOpen(Nas::Engine engine, const QVector<QString> &devices) const;
    void setMirrorPill(const QString &text, const char *role);
    // 算出并校验两个副本目录（同步 / 查询 / 定时器三个入口共用同一套守卫）。
    // 返回 false 时 *why 里一定是要显示给用户看的那句话 —— 失败却不说话，
    // 按钮就成了哑弹，而这正是本页最不想要的那种"点了没反应"。
    bool mirrorDirs(QString *primary, QString *secondary, QString *why) const;
    // mergerfs 的 source 与挂载点，同一套守卫。「创建并挂载」那一个入口读它
    // （mergerfs 下的「① 创建阵列」已收掉）。重挂不读它：重挂照记录里的挂载点
    // 与策略（见 remountBlock / planMergerfsRemount）。挂载点由调用方传。
    bool mergerDirs(QStringList *sources, const QString &mountIn, QString *why) const;
    // 成员组合告警行（红字 +「知道了」）的唯一计算处：两条路线共用那一行
    void refreshMembersWarn();
    void appendInstallLog(const QString &chunk);  // 写日志框（\r 也算换行）
    // 把 m_env 翻译成右上角缺失提示 + 页顶按钮显隐。两处必须同一次算完，
    // 否则会在中间状态下互相打脸（按钮说"齐了"、红字还说"缺"）。
    void syncEnvAndInstallUi();
    // 装包补不了的几样（configfs 未挂载 / 内核没有 target 模块 / nasrs 不在），
    // 按当前出口过滤后返回，每条自带处置办法。守卫和那条说明共用它，
    // 免得两处对"还缺什么"给出不同答案。
    QStringList nonPackageBlockers() const;
    void refreshBlockNote();
    // 逐条展示命令并要用户确认；返回要执行的步骤（可能为空 = 用户取消）
    QVector<NasController::Step> confirmSteps(const QVector<NasController::Step> &steps,
                                              const QString &title);
    void setStatus(const QString &text, bool bad = false);
    // 按状态栏当前可用宽度重算省略。显示的是省略后的句子，原文在 m_statusText
    // 与 tooltip 里 —— 一句话的长短永远不该影响整页的最小宽度。
    void refitStatus();

    NasBoardWidget *m_board = nullptr;
    QLabel *m_envLabel = nullptr;      // 环境是否齐备
    // 「装包补不了的那几样」的说明（configfs / 内核 target 模块 / nasrs 引擎）。
    // 刻意与右上角那条分开：那条说的是"缺组件"，一键安装能把它们清干净；
    // 这几样装包清不掉，混在一起就会变成"按钮消失了但还在提示缺东西"。
    QLabel *m_blockNote = nullptr;
    // 彩线的图例（"■ 自研镜像「nas」：sdb1、sdc1"）。没有阵列时整行隐藏。
    QLabel *m_arrayLegend = nullptr;
    QLabel *m_status = nullptr;
    // 状态栏那句话的原文。QLabel 不折行时 minimumSizeHint = 整句话宽度，
    // 一句长确认语就能把整页最小宽度顶爆（横条又是关掉的，右边直接被裁）。
    // 所以显示用省略号，原文留在这里 + tooltip，尺寸不再跟文字长度走。
    QString m_statusText;
    // refitStatus 会 setText → 标签可能再次 Resize → 又回 eventFilter。
    // 一层再入保护，保证一次尺寸变化只重算一遍。
    bool m_statusFitting = false;
    QComboBox *m_engine = nullptr;
    QLineEdit *m_volName = nullptr;    // 阵列/卷名（破坏性确认时要手输核对）
    QSpinBox *m_chunk = nullptr;       // 条带粒度
    QLineEdit *m_iqn = nullptr;
    QLineEdit *m_portal = nullptr;     // portal 监听地址（**不是**网段白名单）
    QLabel *m_portalNote = nullptr;
    QCheckBox *m_anonAcl = nullptr;    // 允许匿名 initiator（默认关）

    // ── 阵列参数（"怎么把盘拼起来"，和"怎么交出去"分开放）──
    // 名称/条带粒度以前长在 m_iscsiBox 里，镜像引擎也要用名称，于是导出页
    // 会为一个只为 iSCSI 显隐而存在的框亮着 —— 见 syncExportMode 的注释。
    QWidget *m_arrayBox = nullptr;
    QFormLayout *m_arrayForm = nullptr;

    // ── iSCSI 参数（原「参数」组改名而来）──
    QWidget *m_iscsiBox = nullptr;     // 打包 iSCSI 各行，便于整体显隐

    // ── SMB 参数（仅恰好 1 个分区时可用）──
    QButtonGroup *m_modeGroup = nullptr;
    QRadioButton *m_modeIscsi = nullptr;
    QRadioButton *m_modeSmb = nullptr;
    QWidget *m_smbBox = nullptr;
    QLineEdit *m_smbName = nullptr;
    QLineEdit *m_smbPath = nullptr;
    QComboBox *m_smbAuth = nullptr;    // 需密码 / 匿名只读 / 匿名可写
    QLineEdit *m_smbUser = nullptr;
    QCheckBox *m_smbWrite = nullptr;
    QLabel *m_smbWarn = nullptr;       // guest 可写 / 命中系统路径的红字
    QLabel *m_modeHint = nullptr;      // 当前为什么能/不能选 SMB
    // ── 「RAID 带区卷」标签：盘怎么拼（阵列 / mergerfs / 镜像）──
    QWidget *m_raidTab = nullptr;
    QLabel *m_raidHint = nullptr;      // 0/1 个成员、阵列区藏起来时的一句说明
    QPushButton *m_mountBtn = nullptr; // mergerfs：挂载合并目录（原「RAID 挂载目录」出口）
    // mergerfs：把元数据里记着的那套挂回它自己记的挂载点。它和「创建并挂载」是两
    // 件事：那条挂①那一格填的目录、用②选的策略；这一条用记录里的挂载点与策略。
    // 记录里的挂载点不是 /mnt 直接子目录时（/data/merged 那种），①那一格装不下
    // 它，这一条是那种形状唯一能挂回原处的路。
    QPushButton *m_remountBtn = nullptr;
    // ① 创建阵列：长在「RAID 带区卷」页里，mergerfs 下**藏起来** —— 它建目录这一
    // 步已经在「创建并挂载」那条命令里（建目录+挂载合成一条、一次授权），mergerfs
    // 留着它等于摆一个"半个动作"：点完只多一个空目录，还得再点一次才挂上。
    QPushButton *m_createBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;   // ② 导出 iSCSI/SMB：长在「文件共享服务」页里
    QPushButton *m_teardownBtn = nullptr; // 撤销导出：同上，与 ② 同页
    // 设 Samba 密码：② 导完发现映射用户没账号时会主动问（见 onAllFinished），
    // 这里给当时点了「稍后」的人留一个入口 —— 否则唯一的补救是重导一次。
    // 只在 SMB + 需账号密码时露出来。
    QPushButton *m_smbPassBtn = nullptr;
    QPushButton *m_refreshBtn = nullptr;  // 刷新：整页的，留在页底
    // 三个主流程按钮各自长在"它要用的参数"所在的那一页里，不共用一条页底按钮行。
    // 共用的话就得按当前页写显隐，而藏掉的那一个正是用户在当前页要做的动作
    // （共享页里找不到「① 创建」、RAID 页里 ② 一直亮着就是这么来的）。
    // QTabWidget 自己会藏非当前页，所以放进各自页之后不再需要任何显隐逻辑。

    NasController m_ctl;
    NasController::Env m_env;
    // 刚跑完的是哪一类队列。镜像同步跑完要顺手回查一次副本状态（"现在真的
    // 一致了么"），而别的队列跑完不该触发这个 —— 建阵列、导 SMB 之后去扫两遍
    // 目录既慢又莫名其妙。
    // MergerCreate 已删：mergerfs 没有"只建目录"这一步了，建目录和挂载在③ 那一条
    // 命令里合成一次授权（见 planMergerfsMount），「创建阵列」按钮在 mergerfs 下
    // 整个藏起来（见 updateSummary）。
    enum class RunKind { None, MirrorSync, MirrorCreate, MergerMount,
                         SmbExport, SmbRemove, SmbPasswd,
                         JellyfinStart, JellyfinStop, JellyfinCheck,
                         DocsInstall, DocsStop, DocsRemove, FirewallOpen };
    RunKind m_pendingRun = RunKind::None;
    // 最近一步失败的进程输出：完成时弹诊断框要用（"哪条命令、报了什么"）。
    QString m_lastStepFail;
    // 最近一条**成功**步的输出：② 最后那条 pdbedit -L 的结果从这里读
    // （映射用户有没有 Samba 密码；见 onAllFinished 的 SmbExport 分支）。
    QString m_lastStepOut;
    // 正在跑的那一步的说明：失败时用来分清"设密码"和"设完的登录验证"哪一步断的。
    QString m_runStepDescribe;
    // mergerfs 建目录/挂载时的合并挂载点，完成时点名它。
    QString m_pendingMergerMount;
    // ②/撤销 那一次运行的共享名与路径（完成时的说明要点名，不能读当时输入框的
    // 现值 —— 用户在进程跑着的时候改了输入框，说明就会指向没跑过的那个共享）。
    QString m_pendingSmbShare;
    QString m_pendingSmbPath;
    QString m_pendingSmbUser;   // 这次导出的映射用户（pdbedit 那段输出按它解析）
    // 把失败输出翻成一句"疑似原因"，创建/挂载共用的判据只写一份。
    QString failureDiagnosis(const QString &out) const;
    QVector<NasBoardWidget::Disk> m_disks;
    QStringList m_sysMounts;           // 刷新时算好的系统挂载点，SMB 护栏用
    // 刷新时扫到的已有阵列（画盘位彩线 + 认"这批分区已经挂在哪儿"共用一份）。
    // 只扫一次：两处各扫一遍会在同一次刷新里翻两遍 /proc，而两次结果会因为
    // mergerfs 进程起止而不一致 —— 彩线说"已挂载"、共享页说"没挂载"。
    QVector<Nas::ExistingArray> m_arrays;
    // mergerfs 模式下，所选分区若**正好**是某个已挂载 mergerfs 卷的全部成员，
    // 这里就是那个真挂载点（空 = 没有匹配的卷）。没有它的话，共享页的共享路径
    // 是程序按卷名凭空推出来的 /mnt/<随机卷名>：重启后卷名每轮都换，那个目录
    // 在磁盘上不存在，点② 只会报"不存在"，真挂载点从界面上碰不到（本机实测）。
    QString m_adoptedMount;
    QString m_pendingConfirmName;      // 需要手输核对的名字
    // 那条"输入 X 以确认"里 X 的身份（卷名 / 共享名）。写死"卷名"是本机实测
    // 出来的坑：撤销 SMB 共享的 rm 那一步标了破坏性，走的是同一道二次确认，
    // 于是弹框让用户"输入卷名 X"，而 SMB 导出全程和卷名无关 —— 用户对着一个
    // 没见过的词，只能取消。
    QString m_pendingConfirmLabel;
    // 最近一次成功导出的对象，撤销时要用同一组值，不能让用户改完再撤
    QString m_currentIqn;
    QString m_currentBlockDev;
    QString m_currentSmbShare;         // 最近成功导出的共享名，撤销要用同一个
    // 上一帧成员数。判断「刚从 >1 掉到 1」这个跳变，不能只看当前值：
    // 否则改引擎下拉（成员数不变）也会把用户显式选的 iSCSI 翻成 SMB。
    int m_lastMemberCount = 0;
    bool m_syncingExportMode = false; // syncExportMode 再入保护
    // 元数据回填只在启动后第一次刷新做一次；之后用户的成员/设置改动不该被覆盖。
    bool m_mirrorRestoredDone = false;
    bool m_mergerRestoredDone = false;
    // 底部 RAID 页是**单份视图**：合并卷回填占了它，镜像回填就不该再抢。见
    // restoreMergerFromMeta 与 restoreMirrorFromMeta 那两条的注释。
    bool m_mergerTookView = false;

    // ── 扩展服务（电视墙）──
    // 标签页把「导出服务」和「扩展服务」分开：扩展关掉不影响导出，
    // 两者的失败域必须隔离，不能让影视扫描出错连带挡住导出。
    QTabWidget *m_tabs = nullptr;
    QWidget    *m_svcTab = nullptr;
    QWidget    *m_extTab = nullptr;
    QWidget    *m_fsBox = nullptr;       // 挂载目录出口框（与 m_iscsiBox/m_smbBox 互斥显隐）
    QLabel     *m_tvRoot = nullptr;      // 当前扫描根（跟随所选分区）
    QLabel     *m_tvCount = nullptr;
    QLabel     *m_tvPill = nullptr;
    QLabel     *m_tvDeps = nullptr;
    QLabel     *m_tvNote = nullptr;
    QTableWidget *m_tvTable = nullptr;
    QPushButton *m_tvScan = nullptr;
    bool        m_tvScanned = false;
    // 最近一次扫描扫出的**目录**（去重，按条目多的排前面）。建库要填的是目录，
    // 不是某个文件 —— 表格里那一列是文件名，直接抄给 Jellyfin 会建成一个只有
    // 一个条目的库。这份是扫描的副产品，不额外扫盘。
    QStringList m_tvDirs;

    // ── 网页版文档管理（nasrs docs serve）──
    // 共享根只能从下拉里选（只列 /mnt 下的挂载点），不给自由文本输入：
    // "必须落在 /mnt 下"这条只有做成"人只能照做的形状"才守得住。
    QComboBox   *m_docsRoot = nullptr;
    QSpinBox    *m_docsPort = nullptr;
    // 三个认证模式都摆出来，是为了把"后面要接哪一种"写清楚；只有第一项真被
    // 实现，另两项是灰的 —— 点了会生效的灰按钮是假的安全感。
    QRadioButton *m_docsAuthNone = nullptr;
    QRadioButton *m_docsAuthSystem = nullptr;
    QRadioButton *m_docsAuthLocal = nullptr;
    QLabel      *m_docsAuthNote = nullptr;   // 文案与后端实际模式同源（refreshDocsStatus 写）
    QLabel      *m_docsPill = nullptr;       // 未安装 / 运行中 / 已停止：读 systemctl is-active
    QLabel      *m_docsStatus = nullptr;
    QPushButton *m_docsInstallBtn = nullptr;
    QPushButton *m_docsStopBtn = nullptr;
    QPushButton *m_docsRemoveBtn = nullptr;
    QPushButton *m_docsOpenBtn = nullptr;
    // 这次的共享根与端口：完成时点名它们，不读输入框现值（SMB/Jellyfin 同一套理由：
    // 进程跑着的时候用户换了目录，说明就会指向没被执行过的那一个）。
    QString m_pendingDocsRoot;
    int m_pendingDocsPort = 0;
    // 这台机器上真跑着的 systemd 版本（起页面时读 systemd-analyze --version）。
    // 0 = 读不到。沙盒指令分版本引进（见 Nas::docsUnitText 的注释），所以单元正文
    // 必须由它裁 —— 拿默认值猜出来的单元在老 systemd 上会让上传悄悄失败。
    int m_docsSystemdVersion = 0;
    int m_docsConfigPort = 0;     // 配置里读到的真端口（拆除时收回这一条；读不到是 0）
    Nas::FirewallEnv m_fwEnv;   // 安装时顺带放开端口要用（拆除时收回同一条）
    QLabel *m_docsFw = nullptr; // 把"用哪套防火墙、重启后保不保持"写在格子里
    QLabel *m_docsSysd = nullptr;   // 把版本号写在格子里，安装前就看得见

    // ── Jellyfin（接外部媒体服务那一格）──
    // 徽标与状态分开：徽标只说"能不能用"，状态行说"缺的是哪一样、在哪"。
    QLabel     *m_jfPill = nullptr;
    QLabel     *m_jfStatus = nullptr;
    QLabel     *m_jfPath = nullptr;      // 建库要填的路径（可选中，程序算的）
    QLabel     *m_jfDirs = nullptr;      // 扫出来的影视目录（前几条）
    QPushButton *m_jfInstallBtn = nullptr;
    QPushButton *m_jfStartStopBtn = nullptr;
    QPushButton *m_jfOpenBtn = nullptr;
    QPushButton *m_jfCheckBtn = nullptr;
    QPushButton *m_jfFwBtn = nullptr;   // 放开 8096/tcp（公共组件）
    // 这次读检的路径。完成时要点名它，不能读输入框/面板的现值：进程跑着的时候
    // 用户换了分区，说明就会指向没检查过的那个目录（SMB 那几条同一套理由）。
    QString m_pendingJellyfinPath;
    int m_pendingFwPort = 0;      // 本次要放开的端口（结果文案里要点名）

    // ── RAID FS（把 RAID 卷挂到 /mnt 下的目录）──
    // mergerfs 的合并目录输入框（= 挂载点），摆在①「并成一个目录」那一行。用户自定义，
    // 限 /mnt 的直接子目录。它是挂载点、共享路径、卸载目标的唯一来源（见 refreshMergerBox
    // 的注释）。③那一框只放依赖与两个按钮，不再重复一遍挂载点输入。
    QLineEdit *m_mountPoint = nullptr;
    QLabel    *m_fsPill = nullptr;       // 环境 + 是否已实现
    QLabel    *m_fsDeps = nullptr;
    QLabel    *m_fsNote = nullptr;
    QPushButton *m_umountBtn = nullptr;  // 撤销挂载
    QPushButton *m_installFuseBtn = nullptr; // 一键装 fuse3（仅 apt 系且缺时出现）

    // ── 软件镜像（nasrs RAID1）──
    // 两个副本路径刻意用 QLabel 而不是 QLineEdit：这个值必须等于
    // "<挂载点>/<卷名>.nas-mirror"，而镜像的执行命令带删除能力。
    // 给它一个输入框就等于允许用户把它改成 /mnt 或某个挂载点本身，
    // 那时"同步"删掉的就是别人的文件。路径由程序算，用户只负责看。
    QWidget *m_mirrorBox = nullptr;
    QLabel  *m_mirrorPrimary = nullptr;
    QLabel  *m_mirrorSecondary = nullptr;
    QComboBox *m_mirrorAccess = nullptr;   // 访问者读哪一份（决定 SMB 指向）
    QLabel  *m_mirrorPill = nullptr;       // 未同步 / 已一致 / 读不到
    QLabel  *m_mirrorState = nullptr;      // 最近一次同步或查询的结果，一行话
    // 成员组合的问题与「知道了」：**阵列区共用一行**（镜像与 mergerfs 都用它），
    // 不在各自那格。同盘对镜像是"零冗余"、对 mergerfs 是"没有加速也没有冗余"，
    // 话两遍，确认与放行是同一套。分成两行的话，用户在一行确认过之后会以为
    // 另一行也确认过了。
    QLabel *m_membersWarn = nullptr;
    QPushButton *m_membersAckBtn = nullptr;
    QWidget *m_membersWarnRow = nullptr;   // 整行：点过「知道了」就整行收掉
    // 记住的是**这一对分区**（dev 列表 join），不是"用户点过知道了"这个事实：
    // 换组合就要重新确认。用布尔记的写法会让一次确认永远有效 —— 用户先拿
    // 两块好盘确认过一次，之后换成同一块盘上的两个分区，界面上就再没有障碍了。
    QString m_sameDiskAckKey;
    QPushButton *m_mirrorSyncBtn = nullptr;
    QPushButton *m_mirrorCheckBtn = nullptr;
    QCheckBox *m_mirrorDeleteExtras = nullptr;  // 同步时删副本上多余的

    // ── mergerfs（RAID0 那格现在用它）──
    // source 与合并挂载点同样是 QLabel：这两个值会进 mergerfs 的 argv，
    // 给输入框就等于允许用户把一个 source 写成 / 或某个挂载点本身。
    QWidget *m_mergerBox = nullptr;
    QLabel  *m_mergerSources = nullptr;   // 哪几个分区的挂载点被并起来
    // 「这一卷早就挂着，路径是检测来的不是编的」那一句：只在沿用已有卷时出现。
    QLabel  *m_mergerAdopt = nullptr;
    QComboBox *m_policy = nullptr;        // mergerfs 写入策略（新文件落到哪个分区）

    // ── 页顶通栏「一键安装依赖的组件」──
    // 这一组的状态只有"在装 / 没在装"两种，全部围绕 m_installProc 转。
    QPushButton    *m_installAllBtn = nullptr;
    QPlainTextEdit *m_installLog    = nullptr;  // 默认隐藏，点下去才现身
    QProcess       *m_installProc   = nullptr;
    QTimer         *m_installTimer  = nullptr;  // 兜底：网络卡死不至于永远转圈
    NasController::InstallPlan m_installPlan;   // 确认过的那一批，收尾要照它报
    // 页顶通栏与 Jellyfin 那一格共用同一条"确认 → 取密码 → 起进程 → 收输出"的
    // 链（同一台 QProcess、同一个日志框、同一套密码重来规则）。收尾要照这一条
    // 决定哪个按钮该解禁、该刷新哪一格 —— 不记的话，装完 Jellyfin 会只刷新
    // 页顶那条，Jellyfin 的徽标还停在"未安装"。
    enum class InstallKind { Deps, Jellyfin };
    InstallKind m_installKind = InstallKind::Deps;
    int  m_installAttempts = 0;                 // 密码错了几次（只许重来一次）
    bool m_installTimedOut = false;
};

#endif // NASPAGE_H
