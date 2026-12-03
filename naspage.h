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
    QWidget *buildRaidFsBox();  // 「RAID 带区卷」页里 mergerfs 的合并目录框
    void refreshRaidFsStatus();
    // 已经在阵列/合并卷里的分区 → 盘位下面的彩线 + 一行图例。
    // 只画不拦：能不能选是 Nas::judge 的事，这里只解决"他看不见"。
    void refreshArrayMarks();
    // 启动后第一次刷新时，把 nasrs 元数据里的镜像组合回填进底部 RAID 页：
    // 自动按主→副选中关联分区、填卷名、恢复删除与定时勾选。只回填一次。
    void restoreMirrorFromMeta();
    void onMountFsClicked();
    void onUmountFsClicked();
    void onInstallFuseClicked();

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
    void onMirrorAutoToggled(bool on);    // 定时同步开关

    // ── mergerfs（第三方 FUSE 合并目录，RAID0 那格现在用它）──
    QWidget *buildMergerBox();
    void refreshMergerBox();              // source 列表 + 合并挂载点 + 按钮/策略
    QString mergerMountPoint() const;     // /mnt/<卷名>，卷名空时为空串
    // 所选分区的挂载点若**恰好**等于某个已挂载 mergerfs 卷的全部成员，返回那个
    // 真挂载点（空 = 没有）。子集/超集都不算：那是要新建卷，不是沿用。
    QString adoptedMergerMount() const;
    // 真挂载点能不能被「挂载目录」这一格表达（只收 /mnt 的直接子目录）。
    // /data/merged 这种装不进来：那条路线只沿用共享路径，挂载/卸载谈不上。
    bool adoptedMountUsable() const;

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
    // mergerfs 的 source 与挂载点，同一套守卫（① 创建 / ② 挂载共用）。
    // 挂载点由调用方传（raidfs 那格那栏是用户可改的）。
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
    QPushButton *m_createBtn = nullptr;   // ① 创建阵列：长在「RAID 带区卷」页里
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
    enum class RunKind { None, MirrorSync, MirrorCreate, MergerMount, MergerCreate,
                         SmbExport, SmbRemove, SmbPasswd };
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

    // ── RAID FS（把 RAID 卷挂到 /mnt 下的目录）──
    // 与扩展服务同理：挂目录是可选出口，失败不能连带挡住 iSCSI 导出。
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
    QCheckBox *m_mirrorAuto = nullptr;          // 定时同步
    QTimer  *m_mirrorTimer = nullptr;

    // ── mergerfs（RAID0 那格现在用它）──
    // source 与合并挂载点同样是 QLabel：这两个值会进 mergerfs 的 argv，
    // 给输入框就等于允许用户把一个 source 写成 / 或某个挂载点本身。
    QWidget *m_mergerBox = nullptr;
    QLabel  *m_mergerSources = nullptr;   // 哪几个分区的挂载点被并起来
    QLabel  *m_mergerMount = nullptr;     // /mnt/<卷名>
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
    int  m_installAttempts = 0;                 // 密码错了几次（只许重来一次）
    bool m_installTimedOut = false;
};

#endif // NASPAGE_H
