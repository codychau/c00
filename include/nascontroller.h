#ifndef NASCONTROLLER_H
#define NASCONTROLLER_H
#include <QObject>
#include <QVector>
#include "nasmodel.h"
class QProcess;
// NasController：把 Nas::Plan 变成现实。
class NasController : public QObject
{
    Q_OBJECT
public:
    // 一条待执行命令：页面展示给用户看过再跑。
    struct Step
    {
        QString program;
        QStringList args;
        QString describe;
        bool destructive = false;
        QStringList stdinLines;
        bool needsRoot = false;
        bool optional = false;
        // 一条提权脚本里装的几条子命令。空 = 这就是一条独立命令，确认框照 program/args 显示。
        struct Sub
        {
            QString describe;
            QString command;
        };
        QVector<Sub> subs;
    };
    // 一键安装的成品：页面只管展示 rows/commands、把 script 交给 sudo。
    struct InstallPlan
    {
        QString   pmName;
        QStringList rows;
        QStringList packages;
        QStringList blocked;
        QStringList commands;
        QString   script;
        // script 非空 = 有一条真能跑的安装路径。
        bool valid() const { return !script.isEmpty(); }
    };
    // 注意：targetcli saveconfig 会把 CHAP 密码**明文**写进 /etc/rtslib-fb-target/saveconfig.json。
    // 运行环境探测结果（缺什么就在 UI 上直接说，不要让用户猜）。
    struct Env
    {
        bool mdadm = false;
        bool targetCli = false;
        bool configfsMounted = false;
        bool kernelModules = false;
        bool losetup = false;
        bool nasrsBinary = false;
        bool mergerfsBinary = false;
    bool aptAvailable = false;
    bool aptFamily  = false;
    bool fuseDevice = false;
    bool fuseMount  = false;
    bool smbd       = false;
    bool testparm   = false;
    QString smbUnit;
    bool smbService = false;
    bool smbIncludeOk = false;
    bool smbConfPresent = false;
    bool selinuxEnforcing = false;
    QString jellyfinBinary;
    bool jellyfinWeb = false;
    QString jellyfinUnit;
    bool jellyfinActive = false;
    bool jellyfinPort = false;
    bool ffmpeg = false;
    QString jellyfinVer;
    bool readyForJellyfin() const { return !jellyfinBinary.isEmpty() && jellyfinWeb && jellyfinActive; }
    Nas::Pkg pkg = Nas::Pkg::None;
    QStringList missingDeps;
    QStringList missingDepLabels;
    QStringList missing;
    // SMB 就绪的四条：smbd、testparm、单元文件、主配置读得到。include 行不在这一条里 —— 它缺了由② 的计划补（用户逐条确认），不是挡门。
    bool readyForSmb() const { return smbd && testparm && smbService && smbConfPresent; }
    // mergerfs 那条能不能跑：二进制 + /dev/fuse + fusermount3，三个都要。
    bool readyForMerger() const { return mergerfsBinary && fuseDevice && fuseMount; }
    // 能不能"一键装 fuse"：只在 fuse 助手还缺、且确实是 apt 系、且 apt 在时成立。
    bool canInstallFuse() const { return !fuseMount && aptFamily && aptAvailable; }
    // 一键安装该不该真去装：认得出包管理器、且确实有缺的依赖。「有缺」也算在这里，是为了让按钮点下去不会什么都没发生又不说明。
    bool hasMissingDeps() const { return !missingDeps.isEmpty(); }
    };
    explicit NasController(QObject *parent = nullptr);
    Env probe() const;
    // 磁盘上已经存在的阵列/合并卷 —— 只给界面画"这个分区已经在用了"的标记。
    QVector<Nas::ExistingArray> existingArrays(const QStringList &localMountPoints) const;
    static QString nasrsBinaryPath();
    // 同一套布局的**候选表**（顺序与 nasrsBinaryPath 一致）。
    static QStringList nasrsCandidates();
    // mergerfs 是发行版装的第三方二进制，找法与 nasrs 同一套：程序旁边 （AppImage 里是 usr/bin）→ ../lib →。
    static QString mergerfsBinaryPath();
    QVector<Step> planMdadmCreate(const Nas::Plan &plan, const QString &arrayName) const;
    // mergerfs：建挂载目录（①那一格填的那个），再把几个 source 挂成它。
    QVector<Step> planMergerfsCreate(const Nas::Plan &plan, const QString &mountPoint) const;
    QVector<Step> planMergerfsMount(const Nas::Plan &plan, const QString &mountPoint) const;
    // mergerfs 重挂：把元数据里记着的那套（挂载点 + source + 策略）原样挂回去。
    QVector<Step> planMergerfsRemount(const Nas::ExistingArray &rec) const;
    // iSCSI 导出。走 targetcli 而不是手写 configfs，理由见 .cpp 顶部注释。
    QVector<Step> planIscsiExport(const QString &backingPath,
                                  const QString &iqn,
                                  const QString &portalIp,
                                  bool allowAnon) const;
    QVector<Step> planIscsiTeardown(const QString &iqn,
                                    const QString &backingPath) const;
    QVector<Step> planStop(const QString &deviceOrVolume) const;
// RAID FS：同一个 nasrs 引擎做 RAID0，但不导成 iSCSI，而是挂到 /mnt/<目录>， 让影视服务（Jellyfin / 电视墙）直接扫目录。
QVector<Step> planRaidfsUnmount(const QString &mountPoint) const;
    // ① 建两个副本目录：<挂载点>/<卷名>.nas-mirror，一主一备。
    QVector<Step> planMirrorCreate(const Nas::Plan &plan, bool autoSync) const;
    // 创建常驻同步服务：写 /etc/systemd/system/<unit>.service → daemon-reload → enable --now →。
    QVector<Step> planMirrorService(const Nas::Plan &plan) const;
    // 触发一轮同步。**不再自己 spawn nasrs**：常驻服务是唯一写入方， 这里只 start（确保在跑）+ SIGUSR1（立刻醒一轮）。
    QVector<Step> planMirrorSync(const QString &primaryDir,
                                 const QString &secondaryDir,
                                 bool deleteExtras,
                                 bool autoSync,
                                 const QString &volumeName = QString()) const;
    // 拆除常驻服务（停 + 禁用 + 删单元 + daemon-reload）。
    QVector<Step> planMirrorServiceRemove(const QString &volumeName) const;
    // 网页版文档管理（nasrs docs serve）：写配置 → 写 systemd 单元 → daemon-reload → enable --now →。
    QVector<Step> planDocsInstall(const QString &root, int port, const QString &auth,
                                  const QVector<QPair<QString, QString>> &users,
                                  int systemdVersion, const Nas::FirewallEnv &fw) const;
    // 只停服务（单元与配置留着，重开网页不用重装）。
    QVector<Step> planDocsStop() const;
    // 拆除：禁用并停止 + 删单元 + 删配置 + daemon-reload。拆除并收回这一格开的那一条端口规则（只删这一条）。
    QVector<Step> planDocsUninstall(int port, const Nas::FirewallEnv &fw) const;
    // 单独放开一个端口（Jellyfin 那一格用；端口数字先过范围判据）。
    QVector<Step> planFirewallOpen(int port, const Nas::FirewallEnv &fw) const;
    // 状态查询（只读，与 probe() 同类：不提权、不改任何东西）。
    struct MirrorStatus
    {
        bool parsed = false;
        bool ok = false;
        quint64 srcFiles = 0, dstFiles = 0;
        quint64 lagFiles = 0, lagBytes = 0;
        quint64 extraFiles = 0, extraBytes = 0;
        quint64 copiedFiles = 0, copiedBytes = 0;
        quint64 deleted = 0, failed = 0, torn = 0;
        quint64 remainingFiles = 0, remainingBytes = 0;
        QStringList messages;
        QString error;
        bool inSync() const { return parsed && lagFiles == 0; }
        QString summaryLine() const;
    };
    // 真跑一次 `nasrs mirror --report --json`。
    MirrorStatus queryMirrorStatus(const QString &primaryDir,
                                   const QString &secondaryDir,
                                   int timeoutMs = 15000) const;
    // 解析单独抽出来当纯函数：探针可以不起进程、直接喂一段 JSON 验字段映射。
    static MirrorStatus parseMirrorStatus(const QByteArray &json);
    // 一键装 fuse3：仅在 Env::canInstallFuse() 为真时由页面调用。
    QVector<Step> planInstallFuse() const;
    // 页顶「一键安装依赖的组件」用。输入是刚探到的 Env（不再自己重探一次： 用户在界面上看到的缺失项，必须和真去装的那批是同一批）。
    InstallPlan planInstallDeps(const Env &env) const;
    // 媒体库目录：挂载点本身不能当库根 —— 那会把整个文件系统的根交给媒体服务， 系统目录也进了它的扫描范围。挂载点往下走一层。
    static QString mediaDirFor(const QString &basePath);
    // 安装走 InstallPlan 那条，不走 Step 队列： 那条按条 pkexec，而下载 88 MB 加解包加装依赖是一整串，用户要看得见过程。
    InstallPlan planJellyfinInstall(const Env &env, const QString &mediaDir) const;
    // 起停。verb 只认 "start" / "stop"，别的一律不生成（这条会进 root 脚本）。
    QVector<Step> planJellyfinService(const QString &verb, const Env &env) const;
    // jellyfin 用户**能不能读到**某个媒体目录。
    QVector<Step> planJellyfinReadCheck(const QString &path, const Env &env) const;
    // Jellyfin 的界面地址（本机回环）。8096 是上游默认口，与识别规则库里 Jellyfin 那条同源。
    static QString jellyfinLocalUrl();
// SMB：把单个分区路径作为共享导出。
QVector<Step> planSmbExport(const QString &shareName,
                            const QString &shareSection) const;
// 整份重写主 smb.conf（改/删主配置里的段用）。
QStringList smbFragmentNames() const;
// 主 smb.conf 全文（读不到返回空串，页面把"读不到"当成没有主配置，不猜内容）。
QString mainConfText() const;
QVector<Step> planMainConfRewrite(const QString &newText, const QString &describe) const;
// 调整共享目录的赋权：属主给映射用户（smbd 用 force user 落文件，属主不对时写入 报 EACCES。
QVector<Step> planSmbShareAccess(const QString &path, const QString &user,
                                 bool chownToUser, bool selinuxLabel) const;
// 撤销：删片段、重写索引、reload。
QVector<Step> planSmbRemove(const QString &shareName) const;
// 给映射用户设 Samba 密码（`smbpasswd -s -a <user>`）。
QVector<Step> planSambaPassword(const QString &user, const QString &password) const;
    // 按序执行；任一步失败立即停止并把 stderr 交给 stepFailed。调用方保证 steps 已被用户确认过。
    void run(const QVector<Step> &steps);
    // 这一批的 sudo 密码（sudo -S 从 stdin 读）。
    void setSudoPassword(const QString &pw) { m_sudoPassword = pw; }
    void cancel();
    bool busy() const { return m_queueRunning; }
    // 这一批里有没有提权步（program == sudo）。页面的"要不要问密码"问这一条： nasrs 那几条以普通用户跑才有正确的文件属主，问密码是白问。
    static bool needsPriv(const QVector<Step> &steps);
    // 把一批计划压成一行"将要跑什么"，写进密码框：用户得先看见要跑什么，再决定 给不给密码。合成条的 subs 要摊开 —— 只说"一条提权脚本"读不出里面有什么。
    static QString privLabel(const QVector<Step> &steps);
signals:
    void stepStarted(int index, const QString &describe);
    void stepFinished(int index, bool ok, const QString &output);
    void allFinished(bool success);
    // 一步失败：index + stderr 摘要，页面负责显示与后续建议。
    void stepFailed(int index, const QString &program, const QString &error);
private:
    void pumpQueue();
    // 工具名 → 绝对路径。
    QString resolvedProgram(const QString &name) const;
    // SELinux Enforcing 时让 smbd 读得到一条路径（FUSE 走 samba_share_fusefs。
    QString selinuxSmbScript(const QString &path) const;
    // 把一批需要 root 的命令合成**一个**提权脚本（一次授权）。
    QVector<Step> bundlePrivSteps(const QVector<Step> &steps, const QString &describe) const;
    // 整条计划版的合成：**连续**的提权步并成一次授权，非提权步（nasrs 一类以 普通用户跑才有正确文件属主的）留在脚本外，原样保留顺序。
    QVector<Step> bundlePrivRuns(const QVector<Step> &steps, const QString &title) const;
    QVector<Step> m_queue;
    int m_queueIndex = 0;
    bool m_queueRunning = false;
    bool m_cancelRequested = false;
    QProcess *m_process = nullptr;
    QString m_sudoPassword;
};
#endif // NASCONTROLLER_H
