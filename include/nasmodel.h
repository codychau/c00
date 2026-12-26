#ifndef NASMODEL_H
#define NASMODEL_H
#include <QVector>
#include <QPair>
#include <QString>
#include <QStringList>
// NAS 页面的数据模型与**安全过滤**。
namespace Nas {
// lsblk 的一个分区/磁盘条目（只保留 RAID 决策需要的字段）。
struct Block
{
    QString name;
    QString path;
    QString type;
    QString fstype;
    QString mountpoint;
    QString label;
    QString uuid;
    qint64  size = 0;
    QVector<Block> children;
};
enum class Risk {
    Safe,
    WholeDisk,
    Mounted,
    HasFilesystem,
    FileSystemRoot,
    Swap,          // swap
    Crypto,
    ExistingRaid,
    TooSmall,
    LoopOrRom,
};
// 三种实现路线。
enum class Engine {
    Mdadm,
    MergerFs,
    MirrorRs,
};
// 不可选的原因；Safe 时为 QString()。
struct Verdict
{
    Risk  risk = Risk::Safe;
    QString reason;
    bool  selectable = true;
    bool  needsConfirm = false;
    QString confirmText;
};
// 解析 lsblk -J 输出（失败返回空表）。
QVector<Block> parseLsblk(const QByteArray &json);
// 展平成一维列表（含 disk 与 part）。
QVector<Block> flatten(const QVector<Block> &tree);
// 分区名 → 父盘名（nvme0n1p2 → nvme0n1，sda2 → sda）。
QString parentDiskOf(const QString &name);
// 从 /proc/mounts 找出承载 "/" 与 "/boot" 的磁盘名（"sda" 这种不含 /dev/ 的）。
QVector<QString> systemDiskNames(const QString &procMounts);
// 综合判定某个条目能否用。
Verdict judge(const Block &b, const QVector<QString> &systemDisks, Engine engine);
// 成员在阵列里的角色。
enum class MemberKind {
    Partition,
    SourceDir,
    MirrorDir,
};
constexpr int kMirrorMembers = 2;
struct Member
{
    MemberKind kind = MemberKind::Partition;
    QString device;
    QString filePath;
    qint64  capacity = 0;
};
// mergerfs 的写入策略 —— 它决定**新文件落到哪个分区**，这是 mergerfs 唯一 真正需要你选的参数。
enum class MergerPolicy { Mfs, Ff, Lfs };
// mergerfs 认的选项值（进 argv 的那三个字），与人话标签分开。
QString mergerPolicyOption(MergerPolicy p);
QString mergerPolicyLabel(MergerPolicy p);
// 选完策略之后必须让用户看见的那句后果（一个文件整个落在一个分区上……）。
QString mergerPolicyNote(MergerPolicy p);
struct Plan
{
    Engine engine = Engine::Mdadm;
    QVector<Member> members;
    int stripeChunkKiB = 512;
    MergerPolicy mergerPolicy = MergerPolicy::Mfs;
    QString volumeName;
};
// 阵列健康/状态。
enum class ArrayHealth {
    Empty,
    Single,
    Ok,
    Uneven,
    CapacityLow,
};
struct ArrayInfo
{
    ArrayHealth health = ArrayHealth::Empty;
    QString note;
    qint64  totalRaw = 0;
    qint64  usable = 0;
    qint64  wasted = 0;
    int     members = 0;
};
// 计算阵列可用容量与告警。纯函数，不碰设备。
ArrayInfo evaluateArray(const Plan &plan);
// 与上面两条路线的差别不是"又一个 RAID 级别"，而是**今天就能用**： 镜像只要求两个普通目录 + 普通用户权限，不需要 root、不需要 nbd/loop/LIO。
// 副本目录 = <挂载点>/<卷名>.nas-mirror 挂载点为空（分区没挂载）就返回空串：没有落脚处时不该猜一个路径出来。
QString mirrorDirPath(const QString &mountpoint, const QString &volumeName);
// 常驻同步服务：界面创建镜像时生成，由 systemd 拉起并监督 `nasrs mirror --watch`。界面只做控制面（创建/唤醒/状态），不再自己排定时。
QString mirrorUnitName(const QString &volumeName);
QString mirrorUnitPath(const QString &volumeName);
QString mirrorUnitText(const QString &volumeName, const QString &primaryDir,
                       const QString &secondaryDir, const QString &nasrsPath,
                       int intervalSec = 300);
// 镜像目录合法性。
QString validateMirrorDir(const QString &path);
// 镜像目录与"已有挂载点"的关系，返回空 = 没有冲突。只有一条规则但它是致命的：镜像目录**不能正好等于某个挂载点**。
QString mirrorDirConflict(const QString &path, const QStringList &mountPoints);
// 成员组合的问题，返回空 = 没问题。
QString mirrorMembersWarning(const QVector<QString> &devicePaths);
// 上面那两类**处理方式不该一样**，所以把类别也暴露出来： Count —— 数量不对。
enum class MembersIssue { None, Count, SameDisk };
MembersIssue mirrorMembersIssue(const QVector<QString> &devicePaths);
// 主/副本网的分工说明，给界面直接显示的一句话（primaryIsAccess 决定措辞）。
QString mirrorRoleNote(bool primaryIsAccess);
constexpr int kMergerMinMembers = 2;
constexpr const char kMergerDefaultMount[] = "/mnt/mfs";
constexpr const char kDocsUnitName[]  = "nasrs-docs";
constexpr const char kDocsUnitPath[]  = "/etc/systemd/system/nasrs-docs.service";
constexpr const char kDocsConfigPath[] = "/etc/nasrs-docs.conf";
constexpr int        kDocsDefaultPort  = 8097;
// 共享根的硬规定：**必须是 /mnt 下的真子目录**。返回拒绝原因，空串 = 合法。
QString validateDocsRoot(const QString &path);
// 端口范围。1–1023 是系统保留端口（这一层不往那儿放）。服务端口的范围判据（网页文档、Jellyfin、放开端口共用一份）。
QString validateServicePort(int port);
QString validateDocsPort(int port);
// 配置正文（key = value 一行一条，与 Rust 侧 parse_cfg 的键一一对应）。用拼接而不是 .arg：路径里出现 % 会被 .arg 当占位符吃掉。
QString docsConfigText(const QString &root, int port, const QString &auth,
                       const QString &wallpaper,
                       const QVector<QPair<QString, QString>> &users = {});
// systemd 版本号（"systemd 255 (v255-69.oe2609)" 里的 255）。读不到返回 0。
int parseSystemdVersion(const QString &text);
// 这个引擎认不认 `docs`。判据是它自己的 usage 输出（旧版打"第一个参数必须是 mirror"）。
bool engineSupportsDocs(const QString &output);
// systemd 单元正文（root 跑，沙盒只放开共享目录那一支）。bin 为空返回空串。
QString docsUnitText(const QString &bin, const QString &root, int systemdVersion);
// 共享根候选：只从挂载点里取 /mnt 下的真子目录（界面下拉框的数据源）。下拉而不给自由文本，是把"必须落在 /mnt 下"这条变成人只能照做的形状。
QStringList docsRootCandidates(const QStringList &mountPoints);
// 三个工具各一套写法（照官方手册，不凭记忆）： firewalld：--permanent 只写进区域配置，**不 --reload 就不生效**。
enum class FirewallKind { None, Firewalld, Ufw, Iptables };
// 界面探测到的环境压成结构体，计划自己不读机器状态（判据在界面读，计划才能拿 假环境做单测："没防火墙"、"iptables 没有持久化目录"这两条只能摆出来测）。
struct FirewallEnv
{
    FirewallKind kind = FirewallKind::None;
    QString persistPath;
};
FirewallEnv makeFirewallEnv(bool firewalldRunning, bool ufwPresent, bool iptablesPresent,
                            bool sysconfigExists, bool debianDirExists);
// 选哪一种：firewalld 在跑就用它（它是这台机器上唯一"会替你持久化"的那套）； 没跑则退 ufw；再没有退 iptables；三个都没有 =。
FirewallKind firewallKind(bool firewalldRunning, bool ufwPresent, bool iptablesPresent);
// iptables 的持久化位置由发行版决定（写错地方的表现是"规则在跑、重启全丢"）。两个位置都不存在时返回空：宁可不承诺持久化，也不写进没人读的文件。
QString iptablesPersistPath(bool sysconfigExists, bool debianDirExists);
// 一条规则的操作：guard 是"这条规则现在在不在"的问法（退出码 0 = 在）， run 是要跑的命令。
struct FirewallOp
{
    QPair<QString, QStringList> guard;
    QVector<QPair<QString, QStringList>> run;
    bool isEmpty() const { return run.isEmpty(); }
};
FirewallOp firewallOpenRule(FirewallKind kind, int port, const QString &persistPath);
FirewallOp firewallCloseRule(FirewallKind kind, int port, const QString &persistPath);
// 计划步骤的说明文字（提权脚本日志里这一行是用户唯一能读到的"这一步干什么"）。
QString firewallOpenLabel(FirewallKind kind, int port);
QString firewallCloseLabel(FirewallKind kind, int port);
// source 就是分区的挂载点，这里只做纯字符串把关：它会进 argv，而 mergerfs 用 ':' 分隔 source —— 挂载点里带冒号会被解析成两个。
QString validateMergerSource(const QString &path);
// source 列表的结构性冲突：同一个目录出现两次，或一个 source 在另一个 source **里面**（嵌套的 union 会把同一份数据算两次容量。
QString mergerSourcesConflict(const QVector<QString> &paths);
// mergerfs 的 argv（不含程序名）。
QStringList mergerfsArgs(const QVector<QString> &sources, const QString &mountPoint,
                         MergerPolicy p);
// 同一份 argv，策略值直接取自记录（xattr 的 category.create、fstab 的 category.create=…、sidecar 的。
QStringList mergerfsArgsForOption(const QVector<QString> &sources, const QString &mountPoint,
                                  const QString &policyOption);
// 记录里的策略值合不合用。mergerfs 那批 category.create 值全是小写字母 （mfs/ff/lfs/ep/epff/lru/tfu/xf…）。
QString safeMergerPolicyOption(const QString &opt);
// 与镜像同一套类别，文案按 mergerfs 的说法（同盘：没有加速也没有冗余）。
MembersIssue mergerMembersIssue(const QVector<QString> &devicePaths);
QString mergerMembersWarning(const QVector<QString> &devicePaths);
// 与 judge() 的方向相反：这里刻意**放宽**。
struct ExistingArray
{
    Engine engine = Engine::Mdadm;
    QString name;
    QStringList members;
    QString note;
    QString primaryMount;
    QString secondaryMount;
    bool    deleteExtras = false;
    bool    autoSync = false;
    QString policyOption;
    bool    mounted = false;
};
// /proc/mdstat 里的 "md0 : active raid1 sdb1[0] sdc1[1]" 行。
QVector<ExistingArray> parseMdstat(const QString &text);
// 解析 nasrs 写下的镜像元数据（<挂载点>/<卷名>.nas-mirror.meta.json）。
bool parseMirrorMeta(const QByteArray &json, QString *volume, QString *primaryMount,
                     QString *secondaryMount, bool *deleteExtras, bool *autoSync);
// mergerfs 进程的 argv → source 列表与挂载点。
bool mergerfsCmdlineSources(const QStringList &argv, QStringList *sources,
                            QString *mountPoint);
// 这里刻意**不**做"把挂载表里的相对形状还原成挂载点"：mergerfs 的 fsname 是"各 source 拼起来、去掉最长公共前缀"（mergerfs(1)。
QStringList mergerfsMountPoints(const QString &mountsText);
// 挂载点 <mp>/.mergerfs 上的 xattr：user.mergerfs.srcmounts（完整路径、冒号分隔） 与。
QStringList mergerfsXattrSources(const QString &mountPoint, QString *policyOption);
// /etc/fstab 里 mergerfs 声明的卷（挂载点 + source + 策略）。声明而未挂载的照报。
QVector<ExistingArray> parseFstabMerger(const QString &fstabText);
// mergerfs 的策略值（mfs/ff/lfs…）→ 人话标签。
QString mergerPolicyLabelForOption(const QString &opt);
// 为什么要有这一条：程序挂载 mergerfs 走 pkexec，不写 fstab。
QString mergerMetaFileName();
// sidecar 的文本。纯字符串，可离线测；键名固定，值原样（挂载点与 source 都过校验）。
QString mergerMetaText(const QStringList &sources, const QString &mountPoint,
                       const QString &policyOption);
// 读 sidecar。JSON 不合法或缺字段返回 false；路径都 cleanPath 归一。
bool parseMergerMeta(const QByteArray &json, QStringList *sources,
                     QString *mountPoint, QString *policyOption);
// 从已检测到的阵列里，找出"成员恰好是 sourceMounts 这一批"的 mergerfs 挂载点。
QString mergerMountForSources(const QVector<ExistingArray> &arrays,
                              const QStringList &sourceMounts);
// IQN：遵循 ietf.2007-06 规范，反序域名 + 日期 + 序号 例：iqn.2026-11.com.example:servertoolbox-01。
QString makeIqn(const QString &reverseDomain, const QString &dateYYMM,
                const QString &serial);
// 把字节数格式化成人类可读（1.8 TiB）。
QString humanSize(qint64 bytes);
// 与 RAID 不同，SMB 导出**不覆盖任何数据**：它只是把某个已挂载的 分区路径通过 Samba 共享出去。
// 共享认证模式。guest 一律默认关闭：guest 可写等于局域网内任何 一台机器都能匿名往盘里写，这是最常见的家庭 NAS 事故。
enum class SmbAuth {
    Password,
    GuestRO,
    GuestRW,
};
struct SmbShare {
    QString shareName;
    QString path;
    QString user;
    SmbAuth auth = SmbAuth::Password;
    bool    browseable = true;
    bool    writable   = false;
};
// 共享名合法性：SMB 共享名不允许这些字符，且不能与内置保留名冲突。返回空串表示合法，否则返回拒绝原因。
QString validateShareName(const QString &name);
// 路径护栏：判断一个待共享路径是否是危险路径（系统根、系统盘挂载点、 或某个系统分区的挂载点）。命中不等于禁止，但 UI 必须强确认。
bool isRiskySharePath(const QString &path, const QStringList &systemMounts);
// 生成 smb.conf 的一个 share 片段（[name] 段）。纯字符串拼接， 不写文件、不起进程 —— 交给上层决定落盘与 reload 的时机。
QString makeShareSection(const SmbShare &share);
// Samba 会拒绝某些字符出现在路径配置里，这里做保守转义/校验。返回空串表示可安全写入 smb.conf，否则返回拒绝原因。
QString validateSharePath(const QString &path);
// Samba 的 systemd **单元名**。
QString smbUnitName(const QStringList &unitDirs);
// 程序把每个共享写成 /etc/samba/smb.d/<共享名>.conf 片段，而 Samba 只读 主配置 include 指向的路径 —— 少这一行。
// 主配置全文里有没有 include 指向 indexPath 这一份。
bool smbIncludePresent(const QString &smbConfText, const QString &indexPath);
// 把 include 行插进主配置全文，返回**新的整份内容**。已经有那一行时原样返回。位置是实测的：**[global] 段尾**（下一个段头之前）。
QString insertSmbInclude(const QString &smbConfText, const QString &indexPath);
// 索引文件的正文：每个片段一行 "include = <路径>"。
QString smbIndexContent(const QStringList &fragmentPaths, bool *ok = nullptr);
// 映射用户到底能不能登录这个 Samba —— 解析 `pdbedit -L` 的输出。
struct SmbPassdbProbe
{
    bool known = true;
    bool hasUser = false;
};
SmbPassdbProbe parsePdbeditList(const QString &output, const QString &user);
// 由分区名/挂载点生成一个合法且可读的默认共享名，避免用户手输踩坑。例如挂载点 /mnt/d → "d"；分区 sda1 无挂载点 → "sda1"。
QString suggestShareName(const QString &mountpoint, const QString &partitionName);
// 从已枚举的块设备里挑出「系统挂载点」：根、/boot、/home 以及系统盘上的 任何挂载点。共享路径命中它们要红字强确认。
QStringList systemMountPoints(const QVector<Block> &blocks,
                              const QString &procMounts);
// 当前登录用户名，作为 SMB「映射用户」的默认值。
QString currentUserName();
// 从 /etc/os-release 的内容判断能不能用 apt 装东西。
bool aptInstallable(const QString &osReleaseText);
// 一键安装要同时照顾 dnf / apt / pacman 三家，所以「缺什么」和「装什么包名」 必须分开放：缺什么由探测决定，包名由下面这张常量表决定。
enum class Pkg { None, Apt, Dnf, Pacman };
// 一条依赖：探测用的可执行名 + 三家各自的包名。
struct DepSpec
{
    QString     label;
    QString     binary;
    QStringList apt;
    QStringList dnf;
    QStringList pacman;
};
// 这张表就是「一键安装」的安装清单。加一行等于给 root 加一条命令，所以每个 包名都必须是那家官方仓库里确实存在的名字。
const QVector<DepSpec> &nasDepSpecs();
// 把 os-release 的 ID / ID_LIKE 拆成小写列表。
QStringList osReleaseIds(const QString &osReleaseText);
// 该用哪家包管理器：先看发行版归属，再看工具是不是真在 PATH 里。
Pkg detectPkgManager(const QString &osReleaseText, bool haveApt,
                     bool haveDnf, bool havePacman);
// 界面上显示的名字。写 apt-get 而不是 apt：真正跑起来的程序就叫 apt-get， 确认框里给用户看的必须和实际执行的一致。
QString pkgManagerName(Pkg pm);
// 缺失依赖 → 该家要装的包名（按清单顺序、去重）。纯表查找，不碰网络不碰磁盘。
QStringList packagesToInstall(Pkg pm, const QStringList &missingBinaries);
// 缺失依赖里，这家装不了的那些（人话名）。列出来是让用户明白「为什么装完 还缺一项」，而不是以为程序漏装了。
QStringList packagesUnavailable(Pkg pm, const QStringList &missingBinaries);
// mergerfs 能不能走"从源码编一个"这条路。
bool mergerfsSourceInstallable(Pkg pm, const QStringList &missingBinaries);
// 缺失依赖对应的人话名，顺序与 missingBinaries 一致，给状态栏和确认框用。
QStringList dependencyLabels(const QStringList &missingBinaries);
// 包名字符白名单。表里写的都是常量，但这条链的终点是 root，所以生成命令前 再过一遍：有名字不在白名单内就整批拒绝，不猜、不转义、不部分执行。
bool isSafePackageName(const QString &name);
// 挂载点必须是 /mnt 直接子目录。
QString validateMountPoint(const QString &path);
// 记录里的挂载点（重挂那一格用）。
QString validateRecordedMountPoint(const QString &path);
// 由 RAID 卷名推一个挂载目录，例如 /mnt/<卷名>。卷名不合法时返回空串，让调用方去报错而不是拼出一个怪路径。
QString defaultMountPoint(const QString &volumeName);
// 挂载点是否与系统已有挂载冲突。返回空串表示不冲突。
QString mountPointBusy(const QString &path, const QStringList &existingEntries);
QString mountPointConflict(const QString &path, const QStringList &systemMounts);
// "已注册"的真定义只有 Samba 自己说了算：testparm -s 打印的是**合并后**的视图 （主 smb.conf + 索引 + 片段）。
struct SmbShareInfo
{
    QString name;
    QString path;
    QString comment;
    bool    readOnly   = true;
    bool    guestOk    = false;
    bool    browsable  = true;
    QStringList validUsers;
    QString forceUser;
    bool    printable  = false;
    bool    fromFragment = false;
};
// 改主 smb.conf 里的一个段：**只动那一段**，其余逐行原样保留（包括注释与空行， 那是别人写的东西，重写整份配置等于把别人的意图抹掉）。
QString patchMainSection(const QString &confText, const QString &shareName,
                         const QVector<QPair<QString, QString>> &keyValues);
// 删主 smb.conf 里的一个段（[name] 到下一个 [ 之前的全部行）。[global] 拒绝。返回新全文；段不存在时返回空串。
QString removeMainSection(const QString &confText, const QString &shareName);
// Samba 映射用户的合法性。
QString validateSmbUser(const QString &user);
// 把 testparm -s 的输出解析成共享列表。[global] 不是共享。
QVector<SmbShareInfo> parseTestparmShares(const QString &out,
                                           const QStringList &fragmentNames);
// 单分区 SMB 的默认导出路径：就是该分区的挂载点。返回空串表示未挂载，UI 应提示"先挂载才能共享"。
QString defaultSharePath(const QString &mountpoint);
// 支持的容器扩展名（大小写不敏感）。注意 .ts：既是 TypeScript 也是 MPEG-TS。
bool isVideoExtension(const QString &path);
bool isSubtitleExtension(const QString &path);
// .ts 的歧义专门处理：true 表示这个 .ts 更像 MPEG-TS 而不是源码。依据是体积（源码文件不会上百 MB）与同目录是否有视频伴侣文件。
bool looksLikeMpegTs(const QString &path, qint64 sizeBytes);
// 完整判定：扩展名 + .ts 的体积歧义一起处理。扫目录用它。
bool isVideoFile(const QString &path, qint64 sizeBytes);
// 视频体积下限：低于此值不当视频。用 20 MiB —— 一个真正的 MPEG-TS 分片不会这么小，而 .ts 源码文件几乎不可能这么大。
qint64 minVideoBytes();
// 从文件名猜标题/年份/季集。刮削的主要输入就是文件名， 所以这一步值得单独测。解析不出来时返回空串，绝不瞎猜。
struct NameGuess {
    QString title;
    int     year = 0;
    int     season = 0;
    int     episode = 0;
    bool    hasSeasonEpisode() const { return season > 0 || episode > 0; }
};
NameGuess guessFromFileName(const QString &fileName);
// nfo 解析结果（Kodi 生态的既定格式）。
struct NfoInfo {
    QString title;
    QString originalTitle;
    QString sortTitle;
    QString plot;
    QString tagline;
    int     year = 0;
    QString imdbId;
    QString tmdbId;
    QString mediatype;
    int     season = 0;
    int     episode = 0;
    QStringList genres;
    QStringList studios;
    QStringList actors;
    double  rating = 0.0;
    bool    ok = false;
};
NfoInfo parseNfo(const QString &xml);
// 是否像一段 nfo/xml（用于决定是否值得尝试解析）。
bool looksLikeNfoFile(const QString &path);
} // namespace Nas
#endif // NASMODEL_H
