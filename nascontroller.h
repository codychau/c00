#ifndef NASCONTROLLER_H
#define NASCONTROLLER_H

#include <QObject>
#include <QVector>
#include "nasmodel.h"

class QProcess;

//  ─────────────────────────────────────────────────────────────
//  NasController：把 Nas::Plan 变成现实。
//
//  三条路线，出口各不相同：
//
//    mdadm 路线    mdadm --create /dev/mdX → LIO block 后端 → iSCSI
//    mergerfs 路线 几个已挂载的分区 → mergerfs（第三方 FUSE）→ 一个目录
//                  出口只有 SMB 与"挂到 /mnt 下的目录"，没有块设备可导 iSCSI
//    nasrs 镜像    主副本目录 → nasrs mirror 单向拷 → 副本目录，出口只有 SMB
//
//  设计约定（重要）：
//   1) 所有会改磁盘的动作都必须先生成一条"待执行命令"，由页面弹确认框，
//      用户点头才真跑。本类**不会自己启动任何破坏性进程**。
//   2) 提权统一走 pkexec（项目里 mount/service/smartctl 都是这套）。
//   3) 命令一律用 QStringList 传参，绝不拼 shell 字符串 —— 设备名和用户
//      输入的卷名会进 argv，拼字符串等于把注入口留在最危险的地方。
// ─────────────────────────────────────────────────────────────
class NasController : public QObject
{
    Q_OBJECT
public:
    // 一条待执行命令：页面展示给用户看过再跑
    struct Step
    {
        QString program;
        QStringList args;
        QString describe;      // 给用户看的一句话说明
        bool destructive = false;
        // 要写进子进程 stdin 的行（targetcli 的命令序列走这里，
        // 避免拼 shell 字符串 —— 那是把注入口留在最需要 root 的地方）
        QStringList stdinLines;
        // 这条命令需要 root，但程序名不是 pkexec（例如 systemctl）：
        // 它会被合进同一次提权的脚本里，而不是单独跑一遍注定失败的命令。
        // 实测：非 root 的 systemctl reload-or-restart 回
        // "Interactive authentication required"（沙盒里跑出来的）。
        bool needsRoot = false;
        // 只查询、不改动的那类（例如 pdbedit -L）：失败不该中断整条链。
        // 合成脚本时给它补 `|| true`，输出照旧留给页面解析。
        bool optional = false;
        // 一条提权脚本里装的几条子命令（见 bundlePrivSteps）。
        // 空 = 这就是一条独立命令，确认框照 program/args 显示。
        // 非空 = program/args 是那**一个**脚本，确认框逐条摊开这些子命令，
        // 让用户看到的条数和真执行的条数一致。
        struct Sub
        {
            QString describe;   // 给用户看的一句话
            QString command;    // 脚本里真那一行的命令（正文不在这里）
        };
        QVector<Sub> subs;
    };

    // 一键安装的成品：页面只管展示 rows/commands、把 script 交给 sudo。
    // 之所以不复用 Step —— Step 那条队列走 pkexec 且一次一条，而装包需要
    // "一次授权、全程输出可见"，执行方式不同，硬套只会两边都别扭。
    struct InstallPlan
    {
        QString   pmName;      // 界面用：apt-get / dnf / pacman
        QStringList rows;      // 「缺的组件 → 要装的包」，一行一条，只用于展示
        QStringList packages;  // 真正要装的包名（全部来自 Nas::nasDepSpecs 常量表）
        QStringList blocked;   // 这家装不了的组件（人话名），只展示不执行
        QStringList commands;  // 会跑的几条命令，与 script 同源，展示用
        QString   script;      // 交给 sudo bash -c 的完整脚本
        // script 非空 = 有一条真能跑的安装路径。以前还要求 packages 非空，
        // 那样「只有从源码编 mergerfs 这一条」的机器会被判成"装不了"——
        // 而那条恰恰是 dnf/pacman 系唯一能落地的方式。
        bool valid() const { return !script.isEmpty(); }
    };

    // 注意：targetcli saveconfig 会把 CHAP 密码**明文**写进
    // /etc/rtslib-fb-target/saveconfig.json，且该文件默认权限不是 600。
    // 所以本工具不提供"保存含 CHAP 的配置"这一步，除非调用方显式要。

    // 运行环境探测结果（缺什么就在 UI 上直接说，不要让用户猜）
    struct Env
    {
        bool mdadm = false;
        bool targetCli = false;   // targetcli / targetcli-fb
        bool configfsMounted = false;
        bool kernelModules = false;   // target_core_mod 等模块文件在不在
        bool losetup = false;
        bool nasrsBinary = false;     // 自研引擎可执行文件是否找到（镜像路线用）
        bool mergerfsBinary = false;  // 第三方 mergerfs 是否找到（RAID0 那格现在用它）
    // FUSE 走 mergerfs，与 iSCSI 那条完全不是一套依赖：不要并进 iSCSI 那批
    // 缺失项里，否则没装 fuse 的用户连 iSCSI 都会被提示"环境未就绪"。
    bool aptAvailable = false;    // apt-get 在不在（安装按钮的另一半条件）
    bool aptFamily  = false;    // 发行版是否 ubuntu/debian 系（os-release 判定）
    bool fuseDevice = false;      // /dev/fuse 在不在
    bool fuseMount  = false;      // mount.fuse / fusermount3 在不在
// SMB 相关：Samba 是可选功能，不能并进 RAID/iSCSI 那批缺失项里，
// 否则没装 Samba 的用户连 RAID 都会被提示环境未就绪。
    bool smbd       = false;      // smbd 在不在
    bool testparm   = false;      // 能否离线校验 smb.conf
    // 单元名随发行版变（smbd.service 只在 Debian/Ubuntu/Arch，RHEL/Fedora/
    // openEuler/SUSE 叫 smb.service —— 本机实测）。空串 = 这一家找不到单元文件。
    QString smbUnit;          // 不带 .service，直接喂给 systemctl
    bool smbService = false;  // 找得到单元文件
    // 主 smb.conf 有没有 include 本程序的索引文件（/etc/samba/server-toolbox.conf）。
    // 没有的话片段写进去 Samba 读不到 —— 导出"成功"却什么也没发生。缺这一行
    // **不挡导出**：② 的计划里带两步（备份主配置 + 把 include 加进 [global]），
    // 逐条确认后才执行。见 Nas::smbIncludePresent 的注释（通配符那条是假的）。
    bool smbIncludeOk = false;
    // 主配置在不在、读不读得到。Samba 装好但没有 smb.conf（裸包装完没跑过
    // 配置工具）时，"备份 + 加 include"这两步没有对象，必须先挡住。
    bool smbConfPresent = false;
    // SELinux 是不是 Enforcing。是的话 Samba 还要过一道标签检查：本机实测
    // /mnt/vol1 是 unlabeled_t、mergerfs 挂载点是 fusefs_t，smbd_t 默认都读不了
    // —— 客户端登进来能过认证，一进共享就"没有权限"。② 的计划里会带上把
    // samba_export_all_rw / samba_share_fusefs 打开的步骤（同一批提权里做）。
    bool selinuxEnforcing = false;

    // ── Jellyfin（影视那格的外部媒体服务器）──
    //
    // 刻意**不进** missing / missingDeps / 右上角那条红字：媒体服务器是可选出口，
    // 没装它的人做 SMB、iSCSI、mergerfs 都不该看到"环境未就绪"，与 Samba/FUSE
    // 同一处理（上面两条注释的理由在这里同样成立）。这一格自己看这几个字段。
    QString jellyfinBinary;      // 已装的服务器可执行文件；空 = 没装。官方 tarball
                                 // 落在 /usr/lib64/jellyfin，**不在 PATH 里**（本机
                                 // 实测），所以只按 PATH 找会把一个正在跑的服务器
                                 // 报成"没装"。
    bool jellyfinWeb = false;    // web 客户端在不在。缺了服务起得来、界面是空的，
                                 // 这一条必须单独报，不能混进"已装"里。
    QString jellyfinUnit;        // 单元名（空 = 没有单元文件，起不了服务）
    bool jellyfinActive = false; // 进程真在跑（翻 /proc，不起子进程、不提权）
    bool jellyfinPort = false;   // 8096 真在监听（读内核账本，与 portscan 同源）
    bool ffmpeg = false;         // 转码/缩略图/探测要它，tarball 不自带
    QString jellyfinVer;         // 本工具装时写下的版本标记；空 = 版本未记录
                                 // （不是本工具装的，就不猜别人装的版本）
    // 装好了、能用的判据：二进制在 + web 在 + 真在跑。三个分开是因为三样缺的
    // 表现完全不同（缺 web 是界面空白，缺 ffmpeg 是扫库报错，没跑是连不上）。
    bool readyForJellyfin() const { return !jellyfinBinary.isEmpty() && jellyfinWeb && jellyfinActive; }

    // ── 一键安装（页顶那个通栏按钮）用 ──
    // 用哪家包管理器。None = 认不出 dnf/apt-get/pacman 里的任何一家，
    // 这时按钮点下去只会解释"为什么没法装"，不会去猜一个命令跑。
    Nas::Pkg pkg = Nas::Pkg::None;
    QStringList missingDeps;      // 缺的依赖，按探测用的可执行名（喂给包名表）
    QStringList missingDepLabels; // 同一批的人话名，界面直接显示
    QStringList missing;          // 人类可读的缺失项
    // SMB 就绪的四条：smbd、testparm、单元文件、主配置读得到。
    // include 行不在这一条里 —— 它缺了由② 的计划补（用户逐条确认），不是挡门。
    // 主配置读不到是硬挡：程序不知道往哪儿加那一行，加坏了是整机共享全停。
    bool readyForSmb() const { return smbd && testparm && smbService && smbConfPresent; }
    // mergerfs 那条能不能跑：二进制 + /dev/fuse + fusermount3，三个都要。
    // 与 nasrs 无关（镜像路线不碰 FUSE，RAID0 那格也不碰 nasrs 了）。
    bool readyForMerger() const { return mergerfsBinary && fuseDevice && fuseMount; }
    // 能不能"一键装 fuse"：只在 fuse 助手还缺、且确实是 apt 系、且 apt 在时成立。
    // 注意这里不含 fuseDevice —— /dev/fuse 缺不是 apt 能补的（那是内核 fuse 模块），
    // 真缺它时该提示"加载 fuse 模块"而不是装包。装包只解决 fusermount3。
    bool canInstallFuse() const { return !fuseMount && aptFamily && aptAvailable; }
    // 一键安装该不该真去装：认得出包管理器、且确实有缺的依赖。
    // 「有缺」也算在这里，是为了让按钮点下去不会什么都没发生又不说明。
    bool hasMissingDeps() const { return !missingDeps.isEmpty(); }
    // 曾经有个 readyForMdadm() = mdadm && targetCli && configfsMounted，被
    // 「① 创建阵列」当门卫。它把**导出 iSCSI** 的前置条件（targetcli、configfs）
    // 算进了建阵列的头上，于是没挂 configfs 的机器连 RAID 都建不了，理由是句
    // 八竿子打不着的话。现在两个动作各查各的：建阵列看引擎在不在
    // （naspage.cpp::createArray），导出看 targetcli 在不在（exportIscsi）。
    };

    explicit NasController(QObject *parent = nullptr);

    // ── 探测 ──
    Env probe() const;

    // 磁盘上已经存在的阵列/合并卷 —— 只给界面画"这个分区已经在用了"的标记。
    // localMountPoints：只在这些挂载点下找自研镜像目录（<挂载点>/<卷名>.nas-mirror），
    // 刻意不遍历整张挂载表：网络挂载 stat 一下就可能把界面卡住。
    QVector<Nas::ExistingArray> existingArrays(const QStringList &localMountPoints) const;
    static QString nasrsBinaryPath();     // 打包/源码两种布局都找一遍
    // 同一套布局的**候选表**（顺序与 nasrsBinaryPath 一致）。分开一份是为了
    // 「文档服务」能在候选里挑第一个真认 docs 的，而不是拿到第一个"存在且可执行"
    // 就用 —— 那一条在机器上留着旧 nasrs 时会选中旧引擎（见 engineSupportsDocs 的注释）。
    static QStringList nasrsCandidates();
    // mergerfs 是发行版装的第三方二进制，找法与 nasrs 同一套：程序旁边
    // （AppImage 里是 usr/bin）→ ../lib → /usr/local/bin → /usr/bin → PATH。
    // 与 nasrs 共用一份发现逻辑是错的：mergerfs 由包管理器装到系统目录，
    // 不会出现在 AppImage 的包内路径，而 nasrs 必须随包走。
    static QString mergerfsBinaryPath();

    // ── 命令生成（纯生成，不执行）──
    QVector<Step> planMdadmCreate(const Nas::Plan &plan, const QString &arrayName) const;
    // mergerfs：建挂载目录（①那一格填的那个），再把几个 source 挂成它。
    // 界面上这两件事是**一条**「创建并挂载」（一次授权），planMergerfsMount 里
    // 合成了那一条脚本；这一条单独留着是为了让挂载那一步复用同一份校验
    // （挂载点 / source / 成员数），不必把规则写两遍。重挂走的是另一套挂载点
    // 校验（validateRecordedMountPoint），不能共用这一条 —— 见 planMergerfsRemount。
    QVector<Step> planMergerfsCreate(const Nas::Plan &plan, const QString &mountPoint) const;
    QVector<Step> planMergerfsMount(const Nas::Plan &plan, const QString &mountPoint) const;
    // mergerfs 重挂：把元数据里记着的那套（挂载点 + source + 策略）原样挂回去。
    // 与 planMergerfsMount 的差别只在于**参数从哪儿来**：那一条用界面上的那三样
    // （①那一格填的目录、②选的那条策略、面板上此刻选中的分区），这一条用记录里的
    // 值。①那一格只收 /mnt 的直接子目录，记录里的挂载点是别人挂的形状时（/data/merged）
    // 装不进那一格 —— 重挂是那种形状唯一能挂回原处的路。
    // 挂载点用 validateRecordedMountPoint（记录形状），不是 validateMountPoint
    // （①那一格的规则），理由见 nasmodel.cpp 上那两条注释。
    QVector<Step> planMergerfsRemount(const Nas::ExistingArray &rec) const;
    // iSCSI 导出。走 targetcli 而不是手写 configfs，理由见 .cpp 顶部注释。
    // portalIp 空 → 不加 portals 行（targetcli 默认 0.0.0.0:3260，等于全网开放）
    // allowAnon   → 开 LIO 的 Demo Mode；任何能连上 3260 的主机都能读写
    QVector<Step> planIscsiExport(const QString &backingPath,
                                  const QString &iqn,
                                  const QString &portalIp,
                                  bool allowAnon) const;
    QVector<Step> planIscsiTeardown(const QString &iqn,
                                    const QString &backingPath) const;
    QVector<Step> planStop(const QString &deviceOrVolume) const;

// RAID FS：同一个 nasrs 引擎做 RAID0，但不导成 iSCSI，而是挂到 /mnt/<目录>，
// 让影视服务（Jellyfin / 电视墙）直接扫目录。用户要的正是这个：iSCSI 那条
// 走到块设备就结束了，影视服务拿不到文件。
//
// planRaidfsMount 已经删掉：它是自研 RAID0 的"未实现导出"占位（nasrs 只算布局
// 就退出码 3）。现在挂载这一格走 planMergerfsMount，那条命令真能跑。
// 卸载。umount 对未挂载目标会失败，这一步本身就是那道检查。
QVector<Step> planRaidfsUnmount(const QString &mountPoint) const;

    // ── 软件镜像（nasrs RAID1）───────────────────────────────
    //
    // 与上面两条路线最要紧的差别：**除了建目录，全程不需要 root**。
    // 没有内核模块、没有 targetcli、没有 nbd，所以这条链是能真跑通的，
    // 不像 raidfs 那样只是把"引擎实现之后"的命令先摆在这儿。

    // ① 建两个副本目录：<挂载点>/<卷名>.nas-mirror，一主一备。
    // 提权到 install -d 与常驻服务单元为止；目录属主给当前用户（-o/-g）：分区挂载点通常
    // 是 root 所有，不 chown 的话后面以普通用户同步时会撞上 EACCES，
    // 而那句报错看不出根因在目录属主上。
    QVector<Step> planMirrorCreate(const Nas::Plan &plan, bool autoSync) const;

    // 创建常驻同步服务：写 /etc/systemd/system/<unit>.service → daemon-reload →
    // enable --now → is-active。界面只做控制面，同步由 systemd 监督的
    // `nasrs mirror --watch` 常驻跑（root + --preserve，副本保留源属主/权限）。
    QVector<Step> planMirrorService(const Nas::Plan &plan) const;

    // 触发一轮同步。**不再自己 spawn nasrs**：常驻服务是唯一写入方，
    // 这里只 start（确保在跑）+ SIGUSR1（立刻醒一轮）。
    // 勾了删除是例外：服务永远只增不删，所以停服务 → 单跑一轮 --delete-extras → 再起。
    QVector<Step> planMirrorSync(const QString &primaryDir,
                                 const QString &secondaryDir,
                                 bool deleteExtras,
                                 bool autoSync,
                                 const QString &volumeName = QString()) const;

    // 拆除常驻服务（停 + 禁用 + 删单元 + daemon-reload）。
    QVector<Step> planMirrorServiceRemove(const QString &volumeName) const;

    // 网页版文档管理（nasrs docs serve）：写配置 → 写 systemd 单元 →
    // daemon-reload → enable --now → is-active。全程连续 needsRoot，一次授权。
    // 与镜像服务同一套形状（见 planMirrorService 的注释：单元要一个稳定、能被
    // systemd 执行的引擎路径）。auth 由页面传：这一版只有 "none" 真被实现，
    // 传别的值服务会如实打印"未实现"，不假装生效。
    // 计划里有 restart：enable --now 对已在跑的服务不重启，再点一次安装时
    // 新引擎/新配置要 restart 才生效（真犯过：计划跑完、显示安装成功、行为没变）。
    // 顺带放开端口：端口是这台机器上的公共资源，开与收都走同一个公共组件
    // （见 Nas::firewallOpenRule 的注释）。防火墙种类与持久化位置由界面探测后
    // 传进来 —— 计划自己不读机器状态，这样"没有防火墙"这种情形能被单测摆出来。
    QVector<Step> planDocsInstall(const QString &root, int port, const QString &auth,
                                  int systemdVersion, const Nas::FirewallEnv &fw) const;
    // 只停服务（单元与配置留着，重开网页不用重装）。
    QVector<Step> planDocsStop() const;
    // 拆除：禁用并停止 + 删单元 + 删配置 + daemon-reload。
    // 拆除并收回这一格开的那一条端口规则（只删这一条）。端口由界面从配置里读，
    // 读不到时是 0：没有依据就不生成防火墙命令，不猜端口去删别人的规则。
    QVector<Step> planDocsUninstall(int port, const Nas::FirewallEnv &fw) const;

    // 单独放开一个端口（Jellyfin 那一格用；端口数字先过范围判据）。
    QVector<Step> planFirewallOpen(int port, const Nas::FirewallEnv &fw) const;

    // 状态查询（只读，与 probe() 同类：不提权、不改任何东西）。
    struct MirrorStatus
    {
        bool parsed = false;        // JSON 是否读出来了（≠ 同步成功）
        bool ok = false;            // 引擎自己说这一轮没有失败
        quint64 srcFiles = 0, dstFiles = 0;
        quint64 lagFiles = 0, lagBytes = 0;         // 副本还差多少
        quint64 extraFiles = 0, extraBytes = 0;     // 副本上多出来的
        quint64 copiedFiles = 0, copiedBytes = 0;   // 本轮做了什么
        quint64 deleted = 0, failed = 0, torn = 0;  // torn = 拷贝期间源文件还在写
        quint64 remainingFiles = 0, remainingBytes = 0;
        QStringList messages;                        // 引擎带回来的逐条说明
        QString error;                               // 进程层/解析层的错，人话
        bool inSync() const { return parsed && lagFiles == 0; }
        QString summaryLine() const;                 // 一行话，界面直接显示
    };
    // 真跑一次 `nasrs mirror --report --json`。同步阻塞，最多 timeoutMs 毫秒 ——
    // 大目录树要扫盘，没有这道闸界面就会整个冻住（这是本类里唯一的阻塞调用）。
    MirrorStatus queryMirrorStatus(const QString &primaryDir,
                                   const QString &secondaryDir,
                                   int timeoutMs = 15000) const;
    // 解析单独抽出来当纯函数：探针可以不起进程、直接喂一段 JSON 验字段映射。
    static MirrorStatus parseMirrorStatus(const QByteArray &json);
    // 一键装 fuse3：仅在 Env::canInstallFuse() 为真时由页面调用。
    QVector<Step> planInstallFuse() const;

    // 页顶「一键安装依赖的组件」用。输入是刚探到的 Env（不再自己重探一次：
    // 用户在界面上看到的缺失项，必须和真去装的那批是同一批）。
    // 纯生成：不起进程、不碰网络，包名全部来自 Nas::nasDepSpecs() 常量表，
    // 再过一遍包名白名单，任何不合规矩的名字都会让整批作废而不是"清洗后照跑"。
    InstallPlan planInstallDeps(const Env &env) const;

    // ── Jellyfin（影视那格）──
    //
    // 媒体库目录：挂载点本身不能当库根 —— 那会把整个文件系统的根交给媒体服务，
    // 系统目录也进了它的扫描范围（与 SMB 那两处同一理由）。挂载点往下走一层。
    // 页面上的建议路径与安装脚本里建的目录都过这一个函数，两处不一致就会出现
    // "页面写 /mnt/vol4、脚本建 /mnt/vol4/media"这种。
    static QString mediaDirFor(const QString &basePath);

    // 安装走 InstallPlan 那条（一次授权 + 全程输出可见），不走 Step 队列：
    // 那条按条 pkexec，而下载 88 MB 加解包加装依赖是一整串，用户要看得见过程
    // （理由与页顶通栏按钮那套完全相同，见 planInstallDeps 的注释）。
    // 输入是刚探到的 Env：确认框里说"缺 ffmpeg"和脚本里装 ffmpeg 必须同源。
    // mediaDir 是页面上算出来的建议媒体库目录（jellyfinMediaPath → mediaDirFor）。
    // 安装脚本会把它建出来、属主给 jellyfin —— 页面上写的那个路径与脚本建的必须
    // 是同一个，所以由页面传进来，不在这里另算一份。过路径白名单（见 .cpp）。
    InstallPlan planJellyfinInstall(const Env &env, const QString &mediaDir) const;

    // 起停。verb 只认 "start" / "stop"，别的一律不生成（这条会进 root 脚本）。
    // 走 Step 队列（一次提权），因为它是"一条命令"，不是"一串改动系统"。
    QVector<Step> planJellyfinService(const QString &verb, const Env &env) const;

    // jellyfin 用户**能不能读到**某个媒体目录。这条只有内核能答：目录是
    // 660 cody cody 时，jellyfin 系统用户读不到（本机 vol3 实测），界面上
    // 只看属主和权限猜不出来 —— jellyfin 属于哪些组不是能从模式推的。
    // 所以这里起一条 `su -s /bin/sh jellyfin -c "test -r <path>"`，以 jellyfin
    // 自己的身份问内核。只读，不改任何东西。路径先过白名单（见 .cpp）。
    QVector<Step> planJellyfinReadCheck(const QString &path, const Env &env) const;

    // Jellyfin 的界面地址（本机回环）。端口只在这一处算"知道"，与 portscan
    // 那张表里 8096 那条同源（见 Ports::knownPort）。
    static QString jellyfinLocalUrl();

// SMB：把单个分区路径作为共享导出。每个共享一个片段文件 /etc/samba/smb.d/<名>.conf，
// 外加一份索引 /etc/samba/server-toolbox.conf 逐条 include 这些片段（Samba 的
// include 不认通配符，实测）。主 smb.conf 只在缺 include 行时被动：先备份、
// 把一行 include 加进 [global]，整条链在界面上逐条摊开确认（见 Nas::smbIncludePresent
// 的注释，以及 planSmbExport 里那两步）。
// shareSection 由 Nas::makeShareSection 生成（已做 ini 转义）。
// 返回的命令**不含** smbpasswd：改用户密码永远是单独的手动步骤，
// 不混进这条链，免得一次确认顺带把用户 Samba 密码改了。
QVector<Step> planSmbExport(const QString &shareName,
                            const QString &shareSection) const;
// 整份重写主 smb.conf（改/删主配置里的段用）。新内容由 Nas::patchMainSection /
// Nas::removeMainSection 生成，这一层只做三条闸：新内容里有 [global]（没有就是段
// 定位算错了，写出去是一份没有全局参数的配置）、testparm 在、主配置读得到。
// 链：备份 → tee 整份写 → testparm（不过就不 reload）→ reload。整份重写标
// destructive=true：它改的是整机共享的唯一入口，界面要为它强确认并要手输共享名。
// 本工具片段目录里的文件名（fnos.conf 这类）。以普通用户读：目录是 install -m 0755
// 建的，世界可读。文件挂载页用它标"这一行的定义在片段目录里"（来源判据的源头在这里，
// 页面不自己拼 /etc/samba/smb.d）。
QStringList smbFragmentNames() const;
// 主 smb.conf 全文（读不到返回空串，页面把"读不到"当成没有主配置，不猜内容）。
QString mainConfText() const;

QVector<Step> planMainConfRewrite(const QString &newText, const QString &describe) const;

// 调整共享目录的赋权：属主给映射用户（smbd 用 force user 落文件，属主不对时写入
// 报 EACCES，日志里看不出根因）、SELinux 标签（Enforcing 时）。这两样改的是**目录
// 本身**，不是共享配置 —— 与「只读↔读写」是两套东西，界面分开勾。
// -R 改整棵树的属主，标破坏性。用户名不合规矩就返回空表：不猜属主该是谁。
QVector<Step> planSmbShareAccess(const QString &path, const QString &user,
                                 bool chownToUser, bool selinuxLabel) const;

// 撤销：删片段、重写索引、reload。索引重写是必须的 —— 删了片段而索引还
// include 它，Samba 读一条指向不存在文件的 include（实测 testparm 不报错，
// smbd 也只是忽略），留下的是"看着像坏了"的配置。
QVector<Step> planSmbRemove(const QString &shareName) const;

// 给映射用户设 Samba 密码（`smbpasswd -s -a <user>`）。
// 密码只走 stdin：**不进 argv、不进日志**（run() 会把 program+args 记进 LogPage，
// 而这里 args 里只有用户名）。-s 是 smbpasswd 的静默模式，从标准输入读两遍新密码。
// 用户名校验不过、密码为空 → 返回空表（整条作废，不做"清洗后照跑"）。
QVector<Step> planSambaPassword(const QString &user, const QString &password) const;

    // ── 执行 ──
    // 按序执行；任一步失败立即停止并把 stderr 交给 stepFailed。
    // 调用方保证 steps 已被用户确认过。
    void run(const QVector<Step> &steps);
    // 这一批的 sudo 密码（sudo -S 从 stdin 读）。一次授权只问一次，整批共用 ——
    // 与 mergerfs 挂载那条链把「建目录 + 挂载」合成一条同一个理由：授权按调用算，
    // 逐条提权就是逐次密码框。免密（sudo -n 直接过）传空串 —— 那一档 sudo 不去
    // 读 stdin，也不弹框（见 NasPage::runPriv）。
    void setSudoPassword(const QString &pw) { m_sudoPassword = pw; }
    void cancel();
    bool busy() const { return m_queueRunning; }

    // 这一批里有没有提权步（program == sudo）。页面的"要不要问密码"问这一条：
    // nasrs 那几条以普通用户跑才有正确的文件属主，问密码是白问。
    static bool needsPriv(const QVector<Step> &steps);
    // 把一批计划压成一行"将要跑什么"，写进密码框：用户得先看见要跑什么，再决定
    // 给不给密码。合成条的 subs 要摊开 —— 只说"一条提权脚本"读不出里面有什么。
    static QString privLabel(const QVector<Step> &steps);

signals:
    void stepStarted(int index, const QString &describe);
    void stepFinished(int index, bool ok, const QString &output);
    void allFinished(bool success);
    // 一步失败：index + stderr 摘要，页面负责显示与后续建议
    void stepFailed(int index, const QString &program, const QString &error);

private:
    void pumpQueue();
    // 工具名 → 绝对路径（PATH 缺 sbin 时的兜底，见 .cpp 的 findTool）
    QString resolvedProgram(const QString &name) const;
    // SELinux Enforcing 时让 smbd 读得到一条路径（FUSE 走 samba_share_fusefs，
    // 普通分区走 fcontext + restorecon）。导出与文件挂载页的「赋权」共用这一份。
    QString selinuxSmbScript(const QString &path) const;

    // 把一批需要 root 的命令合成**一个**提权脚本（一次授权）。
    // 见 .cpp 里 bundlePrivSteps 的注释：polkit 授权按 pkexec 调用弹，逐条跑
    // 就是逐次密码框。返回 1 条 Step（subs 里带着全部子命令），生成失败返回空。
    QVector<Step> bundlePrivSteps(const QVector<Step> &steps, const QString &describe) const;
    // 整条计划版的合成：**连续**的提权步并成一次授权，非提权步（nasrs 一类以
    // 普通用户跑才有正确文件属主的）留在脚本外，原样保留顺序。
    QVector<Step> bundlePrivRuns(const QVector<Step> &steps, const QString &title) const;

    QVector<Step> m_queue;
    int m_queueIndex = 0;
    bool m_queueRunning = false;
    bool m_cancelRequested = false;
    QProcess *m_process = nullptr;
    QString m_sudoPassword;   // 当前这一批的 sudo 密码（见 setSudoPassword）
};

#endif // NASCONTROLLER_H
