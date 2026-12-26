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
#include <QProcess>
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
// NAS 页面：挑分区 → 拖线组 RAID → 导出 iSCSI 分工： NasBoardWidget 只管画与报"用户想连谁"。
class NasPage : public QWidget
{
    Q_OBJECT
public:
    explicit NasPage(QWidget *parent = nullptr);
public:
    // 仅供离线行为探针使用：设定成员并走与点击完全相同的同步路径。
    void setMemberDevicesForTest(const QVector<QString> &devices);
    // 探针没有"用户在卷名格里打字"这条路径，给它一个直通入口。
    void setVolumeNameForTest(const QString &name);
    // 同样是探针专用：塞进一个假的探测结果，然后走与 refresh() 完全相同的 那段同步代码（右上角缺失提示 + 页顶通栏按钮的显隐）。
    void setEnvForTest(const NasController::Env &env);
    // 同样是探针专用：塞进一组假的盘，绕开 lsblk。
    void setDisksForTest(const QVector<NasBoardWidget::Disk> &disks);
protected:
    // 整页是 QScrollArea 里的一张内容卡片，宽度跟着视口走。
    bool eventFilter(QObject *watched, QEvent *e) override;
private slots:
    void refresh();
    void onSlotClicked(const QString &device, int slotIndex);
    void onSlotRejected(const QString &device, int slotIndex, const QString &why);
    // 点中的分区属于某个现存的合并卷/镜像：把那套的成员一起选上，并把引擎 切到对应的路线。返回 true = 已处理（调用方不要再走"单个加入/拒绝"）。
    bool selectExistingArrayFor(const QString &device);
    // 挂载点 → 盘位上的设备路径（面板上没有这块盘时返回空串）。
    QString deviceForMountPoint(const QString &mountPoint) const;
    // 现存 mergerfs 卷的成员被选中时，mdadm 必须禁用（会抹掉这些分区）。
    bool mdadmAllowedForSelection() const;
    void onEngineChanged(int index);
    void createArray();
    void exportIscsi();
    void onExportClicked();
    void exportSmb();
    void removeSmb();    void teardownIscsiInternal();
    void teardownIscsi();
    void showStepLog(int index, bool ok, const QString &output);
    void onAllFinished(bool success);
    // 缺 Samba 密码时当场问、当场设（两次输入一致 → smbpasswd -s -a）。密码只走子进程 stdin，不进命令行、不进日志。
    void askSambaPassword(const QString &user);
    // ── 页顶通栏「一键安装依赖的组件」（dnf / apt-get / pacman）── 分四步是因为提权可能失败要重来。
    void onInstallAllDepsClicked();
    void askInstallPassword();
    void startInstall(const QString &password);
    void onInstallOutput();
    void onInstallFinished(int exitCode, QProcess::ExitStatus status);
private:
    // 把画板上的连线收集成可执行的 Plan。
    Nas::Plan currentPlan() const;
    void updateSummary();
    // 按成员数刷新导出区：恰好 1 个才允许 SMB；从 >1 掉到 1 时自动切 SMB。
    void syncExportMode(int memberCount);
    void refreshSmbWarning();
    // 标签页高度按当前页重算。任何改变页内显隐或 折行的刷新之后都要调 —— sizeHint 变了不通知布局，布局不会重新给高度。
    void syncTabHeight();
    QWidget *buildExtensionsTab();
    void refreshTvDeps();
    void onTvScanClicked();
    // Jellyfin 那一格要用的两个小工具： jellyfinMediaPath() 建库该填哪个路径。
    QString jellyfinMediaPath() const;
    QString browserExe() const;
    QWidget *buildRaidFsBox();
    void refreshRaidFsStatus();
    // 已经在阵列/合并卷里的分区 → 盘位下面的彩线 + 一行图例。只画不拦：能不能选是 Nas::judge 的事，这里只解决"他看不见"。
    void refreshArrayMarks();
    // 启动后第一次刷新时，把 nasrs 元数据里的镜像组合回填进底部 RAID 页： 自动按主→副选中关联分区、填卷名、恢复删除与定时勾选。只回填一次。
    void restoreMirrorFromMeta();
    // 同一时刻把"已建立的 mergerfs 卷"回填进底部 RAID 页：引擎切 mergerfs、成员 = 全部 source 的分区、挂载点 = 真挂载点、策略 =。
    void restoreMergerFromMeta();
    void onMountFsClicked();
    // 「重新挂载」：把元数据里记着的那套（挂载点 + 成员 + 策略）原样挂回去。
    void onRemountFsClicked();
    void onUmountFsClicked();
    void onInstallFuseClicked();
    // 装 / 起停 / 打开界面 / 读检，四条各自一条确认，不合并： 「装」是改系统（一次授权 + 全程输出），「起停」是 systemctl 一条命令。
    void onJellyfinInstallClicked();
    void onJellyfinStartStopClicked();
    void onJellyfinOpenClicked();
    // 三个动作分开：安装并启动（写配置+单元、enable --now）、停止（只停， 单元与配置留着）、拆除（禁用+删单元+删配置）。
    void onDocsInstallClicked();
    void onDocsStopClicked();
    void onDocsRemoveClicked();
    void onDocsOpenClicked();
    // 起页面时、以及每次安装/停止/拆除之后都读一次真状态（systemctl is-active 与配置里的端口）。
    void refreshDocsStatus();
    // 读一次 systemd 版本（非提权，能读）。读不到就把 0 传下去，让单元正文走 240 以前那套，并在格子里说明"读不到"—— 不是猜一个版本。
    void readSystemdVersion();
    // 探测这台机器用哪套防火墙（firewalld / ufw / iptables / 都没有）与 iptables 的持久化位置。
    void readFirewallEnv();
    // 共享根下拉的数据源：只列 /mnt 下的挂载点（从已枚举的盘位里取，不另读挂载表）。
    void fillDocsCombo();
    // "有浏览器就起它，否则退 xdg-open，都没有就把地址报出来"收一份， Jellyfin 与网页文档共用。两份各写一遍迟早会写出两种"打不开"的说法。
    void openLocalUrl(const QString &url, const QString &successNote);
    void onJellyfinCheckClicked();
    // 放开 Jellyfin 的 8096/tcp。
    void onJellyfinFirewallClicked();
    // 把 m_env 里的 Jellyfin 那几个字段翻译成徽标与按钮显隐。refresh() 与 安装收尾都调它，两处必须同一份判据（否则徽标说"在跑"、按钮还亮着）。
    void refreshJellyfinBox();
    // 与 mergerfs 那格的区别：这里的每条命令都真能跑，所以徽标写的是 "落后多少"，而不是"引擎未实现"。
    QWidget *buildMirrorBox();
    void refreshMirrorBox();
    void onMirrorSyncClicked();
    void onMirrorCheckClicked();
    void onMirrorAccessChanged(int idx);
    void applyMirrorStatus(const NasController::MirrorStatus &st);
    // ── mergerfs（第三方 FUSE 合并目录，RAID0 那格现在用它）──。
    QWidget *buildMergerBox();
    void refreshMergerBox();
    // 所选分区的挂载点若**恰好**等于某个已挂载 mergerfs 卷的全部成员，返回那个 真挂载点（空 = 没有）。子集/超集都不算：那是要新建卷，不是沿用。
    QString adoptedMergerMount() const;
    // 真挂载点能不能被「挂载目录」这一格表达（只收 /mnt 的直接子目录）。/data/merged 这种装不进来：那条路线只沿用共享路径，挂载/卸载谈不上。
    bool adoptedMountUsable() const;
    // 沿用的那套此刻是否挂在（false = 只记录着，没挂着）。
    bool adoptedArrayMounted() const;
    // 元数据记着、且与当前选中成员**正对上**（m_adoptedMount）的那套 mergerfs 卷。
    bool recordedMergerRecord(Nas::ExistingArray *out) const;
    // 「重新挂载」的判据，一处算完：按钮的启禁用（连 tooltip）和点击守卫共用它， 两处不会各说各话（同 mergerDirs / mirrorDirs 的写法）。
    QString remountBlock(const Nas::ExistingArray &rec) const;
    // 提权密码（sudo -S）。
    bool askSudoPassword(const QString &title, QString *pw);
    // 把一批计划压成一行"将要跑什么"，写进密码框：用户得先看见要跑什么，再决定给不给 密码。合成条的 subs 要摊开 —— 只说"一条脚本"读不出里面有什么。
    QString privLabel(const QVector<NasController::Step> &steps) const;
    // 整批的统一入口：批里有提权步就先问一次密码（整批共用），再交给控制器跑。
    void runPrivPlan(const QVector<NasController::Step> &steps, const QString &title);
    // 成员组合的告警与「知道了」：**两条路线共用一行**（阵列区里，不在各自那格）。
    void onMembersAckSameDisk();
    // 放行判据只写一份：按钮可用性、mirrorDirs、mergerfs 守卫、定时器都问它。
    bool membersGateOpen(Nas::Engine engine, const QVector<QString> &devices) const;
    void setMirrorPill(const QString &text, const char *role);
    // 算出并校验两个副本目录（同步 / 查询 / 定时器三个入口共用同一套守卫）。
    bool mirrorDirs(QString *primary, QString *secondary, QString *why) const;
    // mergerfs 的 source 与挂载点，同一套守卫。「创建并挂载」那一个入口读它 （mergerfs 下的「① 创建阵列」已收掉）。
    bool mergerDirs(QStringList *sources, const QString &mountIn, QString *why) const;
    // 成员组合告警行（红字 +「知道了」）的唯一计算处：两条路线共用那一行。
    void refreshMembersWarn();
    void appendInstallLog(const QString &chunk);
    // 把 m_env 翻译成右上角缺失提示 + 页顶按钮显隐。两处必须同一次算完， 否则会在中间状态下互相打脸（按钮说"齐了"、红字还说"缺"）。
    void syncEnvAndInstallUi();
    // 装包补不了的几样（configfs 未挂载 / 内核没有 target 模块 / nasrs 不在）， 按当前出口过滤后返回，每条自带处置办法。
    QStringList nonPackageBlockers() const;
    void refreshBlockNote();
    // 逐条展示命令并要用户确认；返回要执行的步骤（可能为空 = 用户取消）。
    QVector<NasController::Step> confirmSteps(const QVector<NasController::Step> &steps,
                                              const QString &title);
    void setStatus(const QString &text, bool bad = false);
    // 按状态栏当前可用宽度重算省略。显示的是省略后的句子，原文在 m_statusText 与 tooltip 里 —— 一句话的长短永远不该影响整页的最小宽度。
    void refitStatus();
    NasBoardWidget *m_board = nullptr;
    QLabel *m_envLabel = nullptr;
    QLabel *m_blockNote = nullptr;
    QLabel *m_arrayLegend = nullptr;
    QLabel *m_status = nullptr;
    QString m_statusText;
    bool m_statusFitting = false;
    QComboBox *m_engine = nullptr;
    QLineEdit *m_volName = nullptr;
    QSpinBox *m_chunk = nullptr;
    QLineEdit *m_iqn = nullptr;
    QLineEdit *m_portal = nullptr;
    QLabel *m_portalNote = nullptr;
    QCheckBox *m_anonAcl = nullptr;
    QWidget *m_arrayBox = nullptr;
    QFormLayout *m_arrayForm = nullptr;
    QWidget *m_iscsiBox = nullptr;
    QButtonGroup *m_modeGroup = nullptr;
    QRadioButton *m_modeIscsi = nullptr;
    QRadioButton *m_modeSmb = nullptr;
    QWidget *m_smbBox = nullptr;
    QLineEdit *m_smbName = nullptr;
    QLineEdit *m_smbPath = nullptr;
    QComboBox *m_smbAuth = nullptr;
    QLineEdit *m_smbUser = nullptr;
    QCheckBox *m_smbWrite = nullptr;
    QLabel *m_smbWarn = nullptr;
    QLabel *m_modeHint = nullptr;
    QWidget *m_raidTab = nullptr;
    QLabel *m_raidHint = nullptr;
    QPushButton *m_mountBtn = nullptr;
    QPushButton *m_remountBtn = nullptr;
    QPushButton *m_createBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QPushButton *m_teardownBtn = nullptr;
    QPushButton *m_smbPassBtn = nullptr;
    QPushButton *m_refreshBtn = nullptr;
    NasController m_ctl;
    NasController::Env m_env;
    // 刚跑完的是哪一类队列。
    enum class RunKind { None, MirrorSync, MirrorCreate, MergerMount,
                         SmbExport, SmbRemove, SmbPasswd,
                         JellyfinStart, JellyfinStop, JellyfinCheck,
                         DocsInstall, DocsStop, DocsRemove, FirewallOpen };
    RunKind m_pendingRun = RunKind::None;
    QString m_lastStepFail;
    QString m_lastStepOut;
    QString m_runStepDescribe;
    QString m_pendingMergerMount;
    QString m_pendingSmbShare;
    QString m_pendingSmbPath;
    QString m_pendingSmbUser;
    // 把失败输出翻成一句"疑似原因"，创建/挂载共用的判据只写一份。
    QString failureDiagnosis(const QString &out) const;
    QVector<NasBoardWidget::Disk> m_disks;
    QStringList m_sysMounts;
    QVector<Nas::ExistingArray> m_arrays;
    QString m_adoptedMount;
    QString m_pendingConfirmName;
    QString m_pendingConfirmLabel;
    QString m_currentIqn;
    QString m_currentBlockDev;
    QString m_currentSmbShare;
    int m_lastMemberCount = 0;
    bool m_syncingExportMode = false;
    bool m_mirrorRestoredDone = false;
    bool m_mergerRestoredDone = false;
    bool m_mergerTookView = false;
    QTabWidget *m_tabs = nullptr;
    QWidget    *m_svcTab = nullptr;
    QWidget    *m_extTab = nullptr;
    QWidget    *m_fsBox = nullptr;
    QLabel     *m_tvRoot = nullptr;
    QLabel     *m_tvCount = nullptr;
    QLabel     *m_tvPill = nullptr;
    QLabel     *m_tvDeps = nullptr;
    QLabel     *m_tvNote = nullptr;
    QTableWidget *m_tvTable = nullptr;
    QPushButton *m_tvScan = nullptr;
    bool        m_tvScanned = false;
    QStringList m_tvDirs;
    QComboBox   *m_docsRoot = nullptr;
    QSpinBox    *m_docsPort = nullptr;
    QRadioButton *m_docsAuthSystem = nullptr;
    QRadioButton *m_docsAuthLocal = nullptr;
    QLineEdit   *m_docsUser = nullptr;
    QLineEdit   *m_docsPass = nullptr;
    QLabel      *m_docsAuthNote = nullptr;
    QLabel      *m_docsPill = nullptr;
    QLabel      *m_docsStatus = nullptr;
    QPushButton *m_docsInstallBtn = nullptr;
    QPushButton *m_docsStopBtn = nullptr;
    QPushButton *m_docsRemoveBtn = nullptr;
    QPushButton *m_docsOpenBtn = nullptr;
    QString m_pendingDocsRoot;
    int m_pendingDocsPort = 0;
    int m_docsSystemdVersion = 0;
    int m_docsConfigPort = 0;
    Nas::FirewallEnv m_fwEnv;
    QLabel *m_docsFw = nullptr;
    QLabel *m_docsSysd = nullptr;
    QLabel     *m_jfPill = nullptr;
    QLabel     *m_jfStatus = nullptr;
    QLabel     *m_jfPath = nullptr;
    QLabel     *m_jfDirs = nullptr;
    QPushButton *m_jfInstallBtn = nullptr;
    QPushButton *m_jfStartStopBtn = nullptr;
    QPushButton *m_jfOpenBtn = nullptr;
    QPushButton *m_jfCheckBtn = nullptr;
    QPushButton *m_jfFwBtn = nullptr;
    QString m_pendingJellyfinPath;
    int m_pendingFwPort = 0;
    QLineEdit *m_mountPoint = nullptr;
    QLabel    *m_fsPill = nullptr;
    QLabel    *m_fsDeps = nullptr;
    QLabel    *m_fsNote = nullptr;
    QPushButton *m_umountBtn = nullptr;
    QPushButton *m_installFuseBtn = nullptr;
    QWidget *m_mirrorBox = nullptr;
    QLabel  *m_mirrorPrimary = nullptr;
    QLabel  *m_mirrorSecondary = nullptr;
    QComboBox *m_mirrorAccess = nullptr;
    QLabel  *m_mirrorPill = nullptr;
    QLabel  *m_mirrorState = nullptr;
    QLabel *m_membersWarn = nullptr;
    QPushButton *m_membersAckBtn = nullptr;
    QWidget *m_membersWarnRow = nullptr;
    QString m_sameDiskAckKey;
    QPushButton *m_mirrorSyncBtn = nullptr;
    QPushButton *m_mirrorCheckBtn = nullptr;
    QCheckBox *m_mirrorDeleteExtras = nullptr;
    QWidget *m_mergerBox = nullptr;
    QLabel  *m_mergerSources = nullptr;
    QLabel  *m_mergerAdopt = nullptr;
    QComboBox *m_policy = nullptr;
    QPushButton    *m_installAllBtn = nullptr;
    QPlainTextEdit *m_installLog    = nullptr;
    QProcess       *m_installProc   = nullptr;
    QTimer         *m_installTimer  = nullptr;
    NasController::InstallPlan m_installPlan;
    // 页顶通栏与 Jellyfin 那一格共用同一条"确认 → 取密码 → 起进程 → 收输出"的 链（同一台 QProcess、同一个日志框、同一套密码重来规则）。
    enum class InstallKind { Deps, Jellyfin };
    InstallKind m_installKind = InstallKind::Deps;
    int  m_installAttempts = 0;
    bool m_installTimedOut = false;
};
#endif // NASPAGE_H
