#ifndef NASMODEL_H
#define NASMODEL_H

#include <QVector>
#include <QPair>
#include <QString>
#include <QStringList>

// ─────────────────────────────────────────────────────────────
//  NAS 页面的数据模型与**安全过滤**。
//
//  这个文件里全是纯函数，不起进程、不碰设备，为的是能被 page_probe
//  之类的离线测试直接调用 —— RAID 会覆盖分区上的数据，判错一个设备
//  就是不可逆的损失，所以"哪些分区允许被选"必须可测、可审查。
//
//  过滤规则保守：拿不准的一律标为不可选，宁可让用户去别处操作。
// ─────────────────────────────────────────────────────────────
namespace Nas {

// lsblk 的一个分区/磁盘条目（只保留 RAID 决策需要的字段）
struct Block
{
    QString name;        // sda / sda1 / nvme0n1p2
    QString path;        // /dev/sda1
    QString type;        // disk | part | rom | loop ...
    QString fstype;      // ext4 / swap / crypto_LUKS / isw_raid_member ...（空=无文件系统）
    QString mountpoint;  // 空=未挂载
    QString label;
    QString uuid;
    qint64  size = 0;    // 字节，lsblk 的 SIZE 列
    QVector<Block> children;
};

enum class Risk {
    Safe,          // 可选
    WholeDisk,     // 整块磁盘：只允许选分区，选整盘会连分区表一起抹掉
    Mounted,       // 正被挂载
    HasFilesystem, // 有文件系统但未挂载（有数据）
    FileSystemRoot,// 承载系统根分区的磁盘
    Swap,          // swap
    Crypto,        // LUKS 容器
    ExistingRaid,  // 已是 md/lvm 成员，抹了会连带阵列
    TooSmall,      // 太小，做 RAID 没意义
    LoopOrRom,     // 回环设备、光驱等，不是真实磁盘
};

// 三种实现路线
enum class Engine {
    Mdadm,       // mdadm 建 /dev/mdN
    MergerFs,    // 第三方 mergerfs：把几个分区的挂载点并成一个目录（FUSE）
    MirrorRs,    // 自研 nasrs（软件 RAID1：主网目录 → 副本目录）—— 现在就能跑
};

// 不可选的原因；Safe 时为 QString()
struct Verdict
{
    Risk  risk = Risk::Safe;
    QString reason;    // 给用户看的中文说明
    bool  selectable = true;
    // 需要用户二次确认（有数据但技术上可选，例如空文件系统）
    bool  needsConfirm = false;
    QString confirmText;
};

// 解析 lsblk -J 输出（失败返回空表）
QVector<Block> parseLsblk(const QByteArray &json);

// 展平成一维列表（含 disk 与 part）
QVector<Block> flatten(const QVector<Block> &tree);

// 分区名 → 父盘名（nvme0n1p2 → nvme0n1，sda2 → sda）
QString parentDiskOf(const QString &name);

// 从 /proc/mounts 找出承载 "/" 与 "/boot" 的磁盘名（"sda" 这种不含 /dev/ 的）
QVector<QString> systemDiskNames(const QString &procMounts);

// 综合判定某个条目能否用。
// engine 很关键，因为各条路线对"能不能用"的定义**不同**：
//   Mdadm     直接拿分区当成员，会抹掉分区上的文件系统，
//             所以"已挂载"必须拒绝（正在用的东西不能抹）
//   MergerFs  source 就是分区**已有的挂载点**，不碰分区本身，
//             所以"已挂载且可写"不但不是障碍，反而是**前提** ——
//             没挂载就没有 source。
//   MirrorRs  同理：副本目录建在已有文件系统里。
// 早期版本只有 judge(b, systemDisks) 一个签名，一律拒绝已挂载分区，
// 结果本机 7 个设备里 0 个可选，自研引擎更是永远无盘可选。
Verdict judge(const Block &b, const QVector<QString> &systemDisks, Engine engine);

// ── 阵列规划 ────────────────────────────────────────────────
// 成员在阵列里的角色
enum class MemberKind {
    Partition,   // mdadm：直接用分区
    SourceDir,   // mergerfs：分区的挂载点直接当 source（不建文件、不碰分区）
    MirrorDir,   // 自研镜像：分区上放一个目录，文件在这里存一份完整的
};

// 镜像阵列的成员数固定为 2：一主一备。多于 2 个在语义上是"多份备份"，
// 那是另一件事（要选谁是主、坏了顶哪一份），不在这一版里偷偷扩。
constexpr int kMirrorMembers = 2;

struct Member
{
    MemberKind kind = MemberKind::Partition;
    QString device;          // /dev/sdb1
    QString filePath;        // mergerfs=挂载点；镜像=<挂载点>/<卷名>.nas-mirror
    qint64  capacity = 0;    // 该成员贡献的字节数（mergerfs=该分区当前空闲）
};

// mergerfs 的写入策略 —— 它决定**新文件落到哪个分区**，这是 mergerfs 唯一
// 真正需要你选的参数。原来的「条带粒度」对它没有意义：mergerfs 不条带，
// 一个文件整个落在一个分区上，不会被切成条带撒到多盘。
//   Mfs —— 最空闲优先：写到当前最空的分区。最接近"摊写"，各盘使用率均衡。
//   Eol —— 顺序填满：写满第一个分区才写第二个。账最好算，但第一块盘承担了
//          全部写入，它坏掉丢的东西最多。
//   Lfs —— 最紧优先：写到当前最空的**对面**（最紧的那个分区）。少用，
//          留给"我知道我在干嘛"的人。
enum class MergerPolicy { Mfs, Ff, Lfs };   // 名字以 mergerfs 实测认的为准（mfs/ff/lfs）

// mergerfs 认的选项值（进 argv 的那三个字），与人话标签分开
QString mergerPolicyOption(MergerPolicy p);
QString mergerPolicyLabel(MergerPolicy p);
// 选完策略之后必须让用户看见的那句后果（一个文件整个落在一个分区上……）
QString mergerPolicyNote(MergerPolicy p);

struct Plan
{
    Engine engine = Engine::Mdadm;
    QVector<Member> members;
    int stripeChunkKiB = 512;         // 只对 mdadm 有意义
    MergerPolicy mergerPolicy = MergerPolicy::Mfs;
    QString volumeName;
};

// 阵列健康/状态
enum class ArrayHealth {
    Empty,        // 没成员
    Single,       // 只有一个成员（RAID0 至少要两个）
    Ok,           // 可用
    Uneven,       // 可用但容量不齐，多出来的一部分会被浪费
    CapacityLow,  // 有成员容量为 0 或未知
};

struct ArrayInfo
{
    ArrayHealth health = ArrayHealth::Empty;
    QString note;            // 给用户的说明（浪费多少、为什么不行）
    qint64  totalRaw = 0;    // 各成员容量之和
    qint64  usable = 0;      // RAID0 实际可用 = min(成员) × 成员数
    qint64  wasted = 0;      // totalRaw - usable
    int     members = 0;
};

// 计算阵列可用容量与告警。纯函数，不碰设备。
ArrayInfo evaluateArray(const Plan &plan);

// 自研引擎的 backing 文件建议已随 RAID0 路线一起删除：mergerfs 的 source
// 就是分区自己的挂载点，不建大文件，也就没有"两个文件必须等大"这条约束。

// ── 软件镜像（nasrs RAID1）──────────────────────────────────
//
// 与上面两条路线的差别不是"又一个 RAID 级别"，而是**今天就能用**：
// 镜像只要求两个普通目录 + 普通用户权限，不需要 root、不需要 nbd/loop/LIO。
// 用户要的就是这个 —— 勾两个分区，文件完整地存两份，访问者读其中一份；
// 坏了一块盘，另一份还在，把共享指过去就行。
//
// 三条语义（改界面前先读，UI 的每一句话都出自这里）：
//   · 单向：主副本可写，副本网只接受同步。两侧不一致时**一律以主网为准**。
//   · 可用容量 = 一份，不是两份之和。另一份是保险，不是空间。
//   · 两份必须在**不同的物理盘**上，否则盘坏两份一起没，镜像意义为零。

// 副本目录 = <挂载点>/<卷名>.nas-mirror
// 挂载点为空（分区没挂载）就返回空串：没有落脚处时不该猜一个路径出来。
QString mirrorDirPath(const QString &mountpoint, const QString &volumeName);

// 常驻同步服务：界面创建镜像时生成，由 systemd 拉起并监督
// `nasrs mirror --watch`。界面只做控制面（创建/唤醒/状态），不再自己排定时。
// 单元名从卷名洗出来，和目录名同一套规则；文本是纯字符串，可离线测。
QString mirrorUnitName(const QString &volumeName);
QString mirrorUnitPath(const QString &volumeName);
QString mirrorUnitText(const QString &volumeName, const QString &primaryDir,
                       const QString &secondaryDir, const QString &nasrsPath,
                       int intervalSec = 300);

// 镜像目录合法性。比 SMB 的共享路径严：这个值会进 `nasrs mirror --secondary`，
// 而那条命令带 --delete-extras 时是**会删文件的**。喂进去一个 /mnt 或 /etc
// 之类的，删的就是别人的东西。所以要求绝对、规范、至少两层、每段字符集最小。
QString validateMirrorDir(const QString &path);

// 镜像目录与"已有挂载点"的关系，返回空 = 没有冲突。
// 只有一条规则但它是致命的：镜像目录**不能正好等于某个挂载点**。
// 等于挂载点就意味着镜像的对象是整个分区，而 --delete-extras 会删掉
// 主网上没有的一切 —— 副本分区上原有的那些目录全部蒸发。
// 这个判断必须拿真实挂载表来比，validateMirrorDir 看不出"路径恰好是个挂载点"。
QString mirrorDirConflict(const QString &path, const QStringList &mountPoints);

// 成员组合的问题，返回空 = 没问题。两类必须挡：
//   · 数量不对（镜像要正好 2 个：一主一备是它的定义；mergerfs 至少 2 个才有意义）
//   · 分区在同一块物理盘上 —— 这条最要紧：它给的是**零**冗余，
//     而用户以为自己有了冗余。这种"看起来安全其实没有"比直接失败更坏。
QString mirrorMembersWarning(const QVector<QString> &devicePaths);

// 上面那两类**处理方式不该一样**，所以把类别也暴露出来：
//   Count    —— 数量不对。这条不能被"知道了"绕过：谁是主、坏了顶哪份
//               都没定义，绕过得到的是一个语义未明的东西。
//   SameDisk —— 落在同一块盘上。这是安全告警，不是结构问题：数据本身是好的，
//               只是那块盘一坏全没。用户要拿它用是正当的（镜像 = 同一盘上的
//               备份目录，防误删有用、防坏盘没用；mergerfs = 同一盘上的摊写，
//               没有加速也没有冗余），界面应当放行 —— 前提是把话说清、由他
//               显式确认，而不是硬性挡死。
// 两类在两条路线上的**含义不同**（数量、后果、话术都各说各的），所以判据
// 是共用的枚举、文案是各自生成的。只有一份枚举，界面才不会把两条路线的
// "确认"混成一个复选框。
enum class MembersIssue { None, Count, SameDisk };
MembersIssue mirrorMembersIssue(const QVector<QString> &devicePaths);

// 主/副本网的分工说明，给界面直接显示的一句话（primaryIsAccess 决定措辞）。
QString mirrorRoleNote(bool primaryIsAccess);

// ── mergerfs（第三方 FUSE 联合目录）──────────────────────────
//
// 它和 RAID0 **不是同一件事**，所以界面上不能叫它 RAID0：
//   · 没有条带：一个文件整个落在一个分区上，不会被切成条带撒到多盘；
//   · 没有冗余：坏一块盘，丢的是那块盘上的文件（不是整卷，也不是"没丢"）；
//   · 可用容量 = 各分区空闲之和（与镜像的"一份"、RAID0 的 min×N 都不同）。
// 它要的东西很少：几个**已挂载**的分区 + /dev/fuse + fusermount3 + mergerfs
// 二进制，全程普通用户权限，不建文件、不碰分区、不抹数据。
//
// mergerfs 至少 2 个成员才有意义（1 个就是直连单盘，没有"合并"这件事）。
constexpr int kMergerMinMembers = 2;

// 新建 mergerfs 卷时「并成一个目录」那一格的默认值。**写死一个名字，不由卷名推**：
// 卷名的默认是随机 vault-xxxx，每启动一次换一个，由它推出来的目录也跟着换。而这一格
// 是挂载目标、SMB 共享路径、卸载目标的**唯一来源**（见 naspage.cpp buildMergerBox 里
// 那条注释），跟着随机名跑，界面上摆的就是一个"这轮不存在"的空目录：卸载按钮对着它，
// 真挂载点从界面上碰不到 —— 那正是这一页先前修过的那条 bug。固定名没有代价：名字
// 是用户自己填的，默认值只是第一脚踩的地方，它只需要合法（/mnt 直接子目录，
// validateMountPoint 收）并且和这一格说的一句话一致。
constexpr const char kMergerDefaultMount[] = "/mnt/mfs";

// ── 网页版文档管理（nasrs docs serve）────────────────────
//
// 单元名、单元路径、配置路径这三条是**界面与后端共用的字面量**：Rust 侧
// nasrs/src/webdocs.rs 的 CONFIG_PATH 是同一条。改一处必须改另一处 —— 两边各读
// 各的，服务就会对一个"界面以为写了、实际没写"的配置起，页面上的端口与实际
// 监听的端口不一致（这一类不一致没有任何报错，只有"网页打不开"）。
constexpr const char kDocsUnitName[]  = "nasrs-docs";
constexpr const char kDocsUnitPath[]  = "/etc/systemd/system/nasrs-docs.service";
constexpr const char kDocsConfigPath[] = "/etc/nasrs-docs.conf";
constexpr int        kDocsDefaultPort  = 8097;

// 共享根的硬规定：**必须是 /mnt 下的真子目录**。返回拒绝原因，空串 = 合法。
// /mnt 本身不行：那是挂载容器，把 /mnt 共享出去等于把机器上所有挂载点（包括
// 以后插上的 U 盘）一起挂到网上。
// 这一条在服务里再判一次（webdocs.rs 的 canon_root）：配置文件是人在终端里
// 改得动的东西，界面的判据护不住它。两边的判据必须是同一条。
QString validateDocsRoot(const QString &path);

// 端口范围。1–1023 是系统保留端口（这一层不往那儿放）。
// 服务端口的范围判据（网页文档、Jellyfin、放开端口共用一份）。
QString validateServicePort(int port);
QString validateDocsPort(int port);

// 配置正文（key = value 一行一条，与 Rust 侧 parse_cfg 的键一一对应）。
// 用拼接而不是 .arg：路径里出现 % 会被 .arg 当占位符吃掉。
QString docsConfigText(const QString &root, int port, const QString &auth,
                       const QString &wallpaper);

// systemd 版本号（"systemd 255 (v255-69.oe2609)" 里的 255）。读不到返回 0。
int parseSystemdVersion(const QString &text);

// 这个引擎认不认 `docs`。判据是它自己的 usage 输出（旧版打"第一个参数必须是
// mirror"）。签名收输出而不是自己跑进程：这一层因此可单测，探针可以把真机器上
// 真跑出来的两个引擎的输出直接喂进来。判"退出码"是不行的：验引擎时没有配置可读，
// 新引擎也退非零（见 nascontroller.cpp 的 candidateSupportsDocs）。
// 为什么需要这一条：见 candidateSupportsDocs 上的注释（旧引擎会赢，服务起不来，
// 界面显示安装成功，没有报错）。
bool engineSupportsDocs(const QString &output);

// systemd 单元正文（root 跑，沙盒只放开共享目录那一支）。bin 为空返回空串。
// systemdVersion 是这台机器上真跑着的 systemd 版本（页面读 systemd-analyze --version
// 得到，读不到传 0）。沙盒那几条是**分版本引进**的，不是全都一直存在：
//   ProtectSystem 227 / RestrictAddressFamilies 231 / MemoryDenyWriteExecute 231
//   RestrictRealtime 237 / RestrictSUIDSGID 239 / ReadWritePaths 240
// 最要紧的是这一对：ProtectSystem=strict 会把 / 下的一切变只读，"只放开共享目录
// 那一支"靠 ReadWritePaths，而那一条 240 才有。**在 240 以前的机器上写 strict
// 而不写 ReadWritePaths，服务起得来、上传全失败**（strict 把共享目录也锁了），
// 界面还会显示安装成功。所以 strict 只在 240+ 用，240 以前退回 ProtectSystem=yes
// （只锁 /usr /boot /efi，/mnt 仍可写）—— 少一道防护，比上传悄悄坏掉好。
// 未识别的指令 systemd 只是警告并忽略（实测本机 255 的 verify 不报这类），
// 所以按版本号裁指令不会因为"写了新指令"把服务弄起不来。
QString docsUnitText(const QString &bin, const QString &root, int systemdVersion);

// 共享根候选：只从挂载点里取 /mnt 下的真子目录（界面下拉框的数据源）。
// 下拉而不给自由文本，是把"必须落在 /mnt 下"这条变成人只能照做的形状。
QStringList docsRootCandidates(const QStringList &mountPoints);

// ── 防火墙（公共组件，不只给文档服务）───────────────────
//
// 三个工具各一套写法（照官方手册，不凭记忆）：
//   firewalld：--permanent 只写进区域配置，**不 --reload 就不生效**。这是这一层
//     最容易被跳过的一条：规则写了、界面说"已放开"、外部连不上，没有任何报错。
//   ufw：allow 立即生效，规则留在 /etc/ufw/applications.d 与 rules.v2，不需要
//     单独的持久化动作。
//   iptables：规则是运行时的，重启就没了。要持久必须 iptables-save 到发行版
//     自己认的那个路径（openEuler/RHEL 是 /etc/sysconfig/iptables，Debian 系是
//     /var/lib/iptables/rules-save —— 写错地方的表现是"规则在跑、重启全丢"）。
//
// 为什么做成公共组件：开端口这件事每个常驻服务都要做（网页文档、Jellyfin、SMB），
// 各写一份的话，第三个服务出现时三份的 --reload/持久化细节一定已经有两份不一致。
//
// 判据（which + systemctl is-active）由界面读，这里只做选择与生成，因此可单测。
enum class FirewallKind { None, Firewalld, Ufw, Iptables };

// 界面探测到的环境压成结构体，计划自己不读机器状态（判据在界面读，计划才能拿
// 假环境做单测："没防火墙"、"iptables 没有持久化目录"这两条只能摆出来测）。
struct FirewallEnv
{
    FirewallKind kind = FirewallKind::None;
    QString persistPath;   // 只有 iptables 用；空 = 本机没有可持久化的位置
};
FirewallEnv makeFirewallEnv(bool firewalldRunning, bool ufwPresent, bool iptablesPresent,
                            bool sysconfigExists, bool debianDirExists);

// 选哪一种：firewalld 在跑就用它（它是这台机器上唯一"会替你持久化"的那套）；
// 没跑则退 ufw；再没有退 iptables；三个都没有 = None（没有防火墙，端口本来就通）。
// 注意"装了但没跑"不算：对没跑的 firewalld 加规则，规则进的是区域配置，运行时
// 根本不拦，加与不加一样 —— 这种情况选 iptables 才真的改到东西。
FirewallKind firewallKind(bool firewalldRunning, bool ufwPresent, bool iptablesPresent);

// iptables 的持久化位置由发行版决定（写错地方的表现是"规则在跑、重启全丢"）。
// 两个位置都不存在时返回空：宁可不承诺持久化，也不写进没人读的文件。
QString iptablesPersistPath(bool sysconfigExists, bool debianDirExists);

// 一条规则的操作：guard 是"这条规则现在在不在"的问法（退出码 0 = 在），
// run 是要跑的命令。计划把它写成 `if ! guard; then run; fi` —— 已经在的
// 端口不重复加，是要在界面上重复点"安装并启动"时不把规则堆成三份。
struct FirewallOp
{
    QPair<QString, QStringList> guard;             // 程序 + argv；argv 为空 = 没有这种判法
    QVector<QPair<QString, QStringList>> run;       // 加规则 + 让它生效/持久化
    bool isEmpty() const { return run.isEmpty(); }
};
FirewallOp firewallOpenRule(FirewallKind kind, int port, const QString &persistPath);
FirewallOp firewallCloseRule(FirewallKind kind, int port, const QString &persistPath);
// 计划步骤的说明文字（提权脚本日志里这一行是用户唯一能读到的"这一步干什么"）。
QString firewallOpenLabel(FirewallKind kind, int port);
QString firewallCloseLabel(FirewallKind kind, int port);


// source 就是分区的挂载点，这里只做纯字符串把关：它会进 argv，而 mergerfs
// 用 ':' 分隔 source —— 挂载点里带冒号会被解析成两个 source，把一份数据
// 当两份用。返回空串 = 合法，否则返回拒绝原因（与 validateMirrorDir 同一风格）。
QString validateMergerSource(const QString &path);

// source 列表的结构性冲突：同一个目录出现两次，或一个 source 在另一个 source
// **里面**（嵌套的 union 会把同一份数据算两次容量，也会让删除动作作用到
// 不该作用的那一层）。返回空 = 没有冲突。
QString mergerSourcesConflict(const QVector<QString> &paths);

// mergerfs 的 argv（不含程序名）。minfreespace 用 mergerfs 自己的默认 4G：
// mfs 类策略在一个分区接近写满时不该把新文件塞进去，那条阈值是策略的一部分。
QStringList mergerfsArgs(const QVector<QString> &sources, const QString &mountPoint,
                         MergerPolicy p);

// 同一份 argv，策略值直接取自记录（xattr 的 category.create、fstab 的
// category.create=…、sidecar 的 "create"），不是界面那三条下拉。重挂必须照记录挂：
// mergerfs 认的值比界面那三条宽得多（ep/epff/lru/tfu/xf/xfl…），界面那三条是"新建卷
// 时给你挑"，不是"上一轮就是这么挂的"。把一条 ep 的重挂改成 mfs，等于把当初怎么写
// 进盘的这件事改掉 —— 那一轮的数据分布会跟着变。值不合法时调用方拿到空列表。
QStringList mergerfsArgsForOption(const QVector<QString> &sources, const QString &mountPoint,
                                  const QString &policyOption);

// 记录里的策略值合不合用。mergerfs 那批 category.create 值全是小写字母
// （mfs/ff/lfs/ep/epff/lru/tfu/xf…）。记录空（sidecar 没写 create 键）给 mergerfs
// 的默认 mfs；形状不对（fstab 里别人写的怪值、带符号）返回空串 —— 界面不能把"没有
// 这条策略"写成"选了 mfs"，那是说谎，同 restoreMergerFromMeta 里不猜策略那一条。
QString safeMergerPolicyOption(const QString &opt);

// 与镜像同一套类别，文案按 mergerfs 的说法（同盘：没有加速也没有冗余）。
MembersIssue mergerMembersIssue(const QVector<QString> &devicePaths);
QString mergerMembersWarning(const QVector<QString> &devicePaths);

// ── 磁盘上已经存在的阵列（只用于在盘位图上打标记）─────────────
//
// 与 judge() 的方向相反：这里刻意**放宽**。判错的后果只是多画一条提示线
// （悬停能看到是哪一套），漏掉一条的后果是用户把镜像成员再选进另一个合并卷，
// 或者把一套正在服役的卷当成空盘。宁可多标。
//
// 三种路线的证据不同，这是它们各自的实现决定的，不是随便挑的：
//   mdadm    内核在 /proc/mdstat 里记账 —— 最可靠的一手来源
//   mergerfs 挂载表里只剩 source 的 basename（本机实测：挂 /vol1:/vol2 之后
//            /proc/mounts 的设备名是 "vol1:vol2"），原始路径只保留在
//            mergerfs 进程自己的 argv 里。argv 那一手只在"进程归当前用户读"时
//            成立：本程序经 pkexec 挂载，进程是 root 的、非 dumpable，普通用户
//            读不到它的 cmdline，所以挂载表是主判据（见 parseMergerfsMounts）
//   镜像     nasrs 没有状态文件，"这台机器上有一份镜像"的唯一证据就是
//            <挂载点>/<卷名>.nas-mirror 这个目录本身
struct ExistingArray
{
    Engine engine = Engine::Mdadm;
    QString name;          // /dev/md0、mergerfs 挂载点、镜像卷名
    QStringList members;   // mdadm=分区设备路径；mergerfs/镜像=挂载点路径
    QString note;          // 界面显示的一句话（"mdadm RAID1 /dev/md0"）
    // 镜像专用：nasrs 写下的元数据（sidecar）。没有元数据时 primaryMount 为空，
    // 界面退回"按目录名认"（只能认卷名，认不出主/副顺序与定时）。
    QString primaryMount;    // 主网挂载点
    QString secondaryMount;  // 副本挂载点
    bool    deleteExtras = false;
    bool    autoSync = false;
    // mergerfs 专用：记录下来的策略值（xattr 的 category.create、fstab 的
    // category.create=…、sidecar 的 "create"）。界面回填时按它选策略下拉；读不到
    // 就留空，界面保持默认，不猜。
    QString policyOption;
    // 这一套**此刻挂在不在**。mergerfs 判据里只有"挂载表 + xattr / argv"那两条
    // 算挂载着；fstab 声明与 sidecar 记录是"建过、没挂着"。这条决定界面能做什么：
    // 挂着的卷要沿用它的真挂载点（共享路径、卸载按钮都指着它）；没挂着的卷要
    // 留着那两条重挂入口（「重新挂载」照记录挂回原处、「创建并挂载」挂①那一格
    // 填的目录），禁掉等于把路封死 —— 界面认得出这一套、却没法接着用它。
    bool    mounted = false;
};

// /proc/mdstat 里的 "md0 : active raid1 sdb1[0] sdc1[1]" 行。
// 只认带 [n] 的成员：没有序号的是状态字（active/inactive）与级别（raid1）。
QVector<ExistingArray> parseMdstat(const QString &text);

// 解析 nasrs 写下的镜像元数据（<挂载点>/<卷名>.nas-mirror.meta.json）。
// 成功填出 volume / primaryMount / secondaryMount（目录的父目录 = 挂载点）/
// deleteExtras / autoSync；JSON 不合法或缺字段时返回 false，调用方退回"按目录名认"。
bool parseMirrorMeta(const QByteArray &json, QString *volume, QString *primaryMount,
                     QString *secondaryMount, bool *deleteExtras, bool *autoSync);

// mergerfs 进程的 argv → source 列表与挂载点。位置参数第一个是 ':' 分隔的
// source 列表，第二个是挂载点（与 mergerfsArgs 生成的顺序一致）。
// argv[0] 的 basename 不是 mergerfs 的进程一律不认，返回 false。
bool mergerfsCmdlineSources(const QStringList &argv, QStringList *sources,
                            QString *mountPoint);

// ── mergerfs：只用 mergerfs 自己的特征认卷 ────────────────────
//
// 这里刻意**不**做"把挂载表里的相对形状还原成挂载点"：mergerfs 的 fsname 是"各
// source 拼起来、去掉最长公共前缀"（mergerfs(1) 的 fsname 条目），所以挂载表里的
// 字段是 `vol1:vol2`、`mnt/vol2` 这种相对形状，还原只能靠"哪块挂载点的尾巴跟它
// 对上"。那是猜，而且每台机器的挂载点形状都不一样（/vol1、/data/disk1、
// /mnt/sdb1 都合法），同名/嵌套时猜出来的彩线会画在错的盘位上。画错比不画更糟。
//
// 用 mergerfs 自己认得的三样东西：
//   ① 挂载表只用来认"哪个挂载点是 mergerfs"（看类型字段），不认成员。
//   ② 挂载点里的 `.mergerfs` 伪文件 + xattr `user.mergerfs.srcmounts`：mergerfs
//      的运行时接口（mergerfs(1) 的 Runtime Interface），读出来就是完整路径的
//      冒号分隔表，外加 `user.mergerfs.category.create` 给出策略。
//   ③ /etc/fstab 里类型是 mergerfs 的那行：fuse 没起来时（进程没了、挂载表里没有），
//      ② 无从读起，挂载表也空 —— 声明本身是唯一还在的。这种卷照实报"未挂载"。
QStringList mergerfsMountPoints(const QString &mountsText);

// 挂载点 <mp>/.mergerfs 上的 xattr：user.mergerfs.srcmounts（完整路径、冒号分隔）
// 与 user.mergerfs.category.create（策略值）。挂载没活着读不到，返回空列表。
QStringList mergerfsXattrSources(const QString &mountPoint, QString *policyOption);

// /etc/fstab 里 mergerfs 声明的卷（挂载点 + source + 策略）。声明而未挂载的照报。
QVector<ExistingArray> parseFstabMerger(const QString &fstabText);

// mergerfs 的策略值（mfs/ff/lfs…）→ 人话标签。策略值比界面那三条宽（ff/lfs/mfs
// 加上 ep/xhtml/lru/tfu/xf…），认得的给标签，认不出的原样显示，不编。
QString mergerPolicyLabelForOption(const QString &opt);

// ── 程序自己挂载过的 mergerfs 卷：sidecar ─────────────────────
//
// 为什么要有这一条：程序挂载 mergerfs 走 pkexec，不写 fstab。重启后 fuse 没起来
// （进程没了、挂载表里没有那一行、fstab 也没声明），上面三样判据全都无从读 —— 卷
// 的定义在那一刻不存在于任何地方。挂载点长什么样是各家自己的事，不能拿它当线索。
// 所以挂载成功那一刻把定义写下来：每个 source 目录里放一份，名字固定。卸载、重启
// 都还在，普通用户读得到，跟进程权限无关（与 nasrs 的 meta.json 同一手法）。
QString mergerMetaFileName();

// sidecar 的文本。纯字符串，可离线测；键名固定，值原样（挂载点与 source 都过校验）。
QString mergerMetaText(const QStringList &sources, const QString &mountPoint,
                       const QString &policyOption);

// 读 sidecar。JSON 不合法或缺字段返回 false；路径都 cleanPath 归一。
bool parseMergerMeta(const QByteArray &json, QStringList *sources,
                     QString *mountPoint, QString *policyOption);

// 从已检测到的阵列里，找出"成员恰好是 sourceMounts 这一批"的 mergerfs 挂载点。
// 为本机实测写的：程序原先只按卷名凭空推 /mnt/<卷名>，而启动时 mergerfs 卷早就
// 挂着（上一轮自己挂的），于是共享页的共享路径指向一个**不存在的目录**，点② 报
// "不存在"，卸载按钮也对着空目录，真挂载点从界面上碰不到。
// 判据是集合相等（顺序无关，mergerfs 的 source 顺序只影响写入策略）：
// 选一个成员（子集）不算，选三个（超集）也不算 —— 那是要新建卷，不是沿用。
// 没有匹配返回空串。
QString mergerMountForSources(const QVector<ExistingArray> &arrays,
                              const QStringList &sourceMounts);

// IQN：遵循 ietf.2007-06 规范，反序域名 + 日期 + 序号
// 例：iqn.2026-11.com.example:servertoolbox-01
QString makeIqn(const QString &reverseDomain, const QString &dateYYMM,
                const QString &serial);

// 把字节数格式化成人类可读（1.8 TiB）
QString humanSize(qint64 bytes);

// ── SMB（单分区文件级共享）─────────────────────────────────
//
// 与 RAID 不同，SMB 导出**不覆盖任何数据**：它只是把某个已挂载的
// 分区路径通过 Samba 共享出去。所以这里的风险不是"抹掉分区"，而是
// "把不该暴露的目录暴露到局域网"。护栏因此围绕路径和认证展开。

// 共享认证模式。guest 一律默认关闭：guest 可写等于局域网内任何
// 一台机器都能匿名往盘里写，这是最常见的家庭 NAS 事故。
enum class SmbAuth {
    Password,   // 需 Samba 账号密码（默认，最安全）
    GuestRO,    // 匿名只读
    GuestRW,    // 匿名可写（危险，UI 必须红字警告）
};

struct SmbShare {
    QString shareName;     // \host\<shareName>
    QString path;          // 被共享的挂载点路径，如 /mnt/d
    QString user;          // Password 模式映射到的 Linux 用户（force user）
    SmbAuth auth = SmbAuth::Password;
    bool    browseable = true;
    bool    writable   = false;   // 是否可写（GuestRO 恒为 false）
};

// 共享名合法性：SMB 共享名不允许这些字符，且不能与内置保留名冲突。
// 返回空串表示合法，否则返回拒绝原因。
QString validateShareName(const QString &name);

// 路径护栏：判断一个待共享路径是否是危险路径（系统根、系统盘挂载点、
// 或某个系统分区的挂载点）。命中不等于禁止，但 UI 必须强确认。
// systemMounts 为系统分区挂载点列表（如 /、/boot、/home）。
bool isRiskySharePath(const QString &path, const QStringList &systemMounts);

// 生成 smb.conf 的一个 share 片段（[name] 段）。纯字符串拼接，
// 不写文件、不起进程 —— 交给上层决定落盘与 reload 的时机。
// 用参数化拼装，避免用户输入直接注入配置文件（值会转义特殊字符）。
QString makeShareSection(const SmbShare &share);

// Samba 会拒绝某些字符出现在路径配置里，这里做保守转义/校验。
// 返回空串表示可安全写入 smb.conf，否则返回拒绝原因。
QString validateSharePath(const QString &path);

// Samba 的 systemd **单元名**。这一句是为本机实测写的：本程序原先只认
// smbd.service（Debian/Ubuntu、Arch 的叫法），而 openEuler 26.09 装完 Samba
// 之后单元文件叫 **smb.service**（本机 /usr/lib/systemd/system/smb.service
// 在、smbd.service 不在），RHEL/Fedora/SUSE 系同样是 smb.service。只认一个
// 名字的结果是：smbd 与 testparm 都在，界面照样报"服务单元缺"、导出被挡，
// 而 reload 那一步会对着不存在的单元跑。
// 返回**不带 .service 的单元名**（systemctl 两种都接受），找不到返回空串。
// 候选顺序按发行版常见叫法：smbd → smb → samba。
QString smbUnitName(const QStringList &unitDirs);

// ── 主 smb.conf 里的 include 行 ──
// 程序把每个共享写成 /etc/samba/smb.d/<共享名>.conf 片段，而 Samba 只读
// 主配置 include 指向的路径 —— 少这一行，共享"导出成功"却不生效，且
// testparm 校验的是主配置，连片段的语法错误都测不出来。
// 本机（openEuler 26.09，Samba 4.22.5）实测：smb.conf 里只有
// include = /etc/samba/usershares.conf，没有指向片段目录的行。
//
// **include 不认通配符、也不认目录**（实测：include = /x/*.conf 那一段
// 配置完全不进 testparm 的输出；samba 邮件列表 2017 年官方答复同样是
// "neither supports directory paths nor wildcards"）。所以"主配置写
// include = /etc/samba/smb.d/*.conf"这条最省事的写法是**假**的。真正能用的
// 组织是：一个索引文件（/etc/samba/server-toolbox.conf）逐条 include 每个
// 片段，主配置只 include 那个索引 —— 索引是程序自己的文件，主配置只加一行。
// 实测过：[global] 段头后插 include = 索引，索引里两条 include 各指一个片段，
// testparm 把两个共享段都读出来。include 放在文件末尾（没有 [global] 头时）
// 同样生效，也是实测的。

// 主配置全文里有没有 include 指向 indexPath 这一份。逐行看 include 关键字，
// 值按空白分词（Samba 的 include 可以一次列好几个文件）。
bool smbIncludePresent(const QString &smbConfText, const QString &indexPath);

// 把 include 行插进主配置全文，返回**新的整份内容**。已经有那一行时原样返回。
// 位置是实测的：**[global] 段尾**（下一个段头之前）。紧跟段头插会把 [global]
// 的剩余参数灌进片段开的段里，testparm 每条都报"Global parameter X found in
// service section!"；段尾插干净。没有 [global] 段头时添在文件末尾，实测也生效。
QString insertSmbInclude(const QString &smbConfText, const QString &indexPath);

// 索引文件的正文：每个片段一行 "include = <路径>"。任一路径不是绝对路径或
// 含空白/换行时，*ok 置 false 并返回空串（整份索引作废，不"清洗后照写"）。
// **空列表是合法的**：撤销掉最后一个共享就是要写一份空索引。调用方不能拿
// "返回空串"当失败判据 —— 探针实测这一条把撤销整条链吃掉了（撤销最后一个共享
// 生成 0 步，② 的撤销点了什么也不做）。用 ok 出参把"作废"和"没共享"分开。
QString smbIndexContent(const QStringList &fragmentPaths, bool *ok = nullptr);

// 映射用户到底能不能登录这个 Samba —— 解析 `pdbedit -L` 的输出。
//
// 为什么要有这一条：本机实测（Samba 4.22.5、tdbsam）非 root 读
// /var/lib/samba/private/passdb.tdb 是 EACCES，`pdbedit -L` 打
// "tdbsam_open: Failed to open/create TDB passwd" 却仍以 **退出码 0** 结束 ——
// 所以既不能在界面层探测，也不能拿退出码当判据，只能读输出。② 那条链本来就
// 有一次 root 授权，把这一步并进去，顺带查一次，不额外弹框。
//
// known=false：输出像错误（不是本地 tdbsam、读不到、ldap/winbind/AD 等），
// 这时**不下结论** —— 域里的账号根本不在本地库里，说"没设过"是错的。
struct SmbPassdbProbe
{
    bool known = true;     // 这份输出能用来判断"本机 tdbsam 里有没有这个账号"
    bool hasUser = false;  // user 在输出里有一行（`user:uid:...`）
};
SmbPassdbProbe parsePdbeditList(const QString &output, const QString &user);

// 由分区名/挂载点生成一个合法且可读的默认共享名，避免用户手输踩坑。
// 例如挂载点 /mnt/d → "d"；分区 sda1 无挂载点 → "sda1"。结果会经过
// validateShareName 的约束（非法字符替换为 -，命中保留名则加后缀）。
QString suggestShareName(const QString &mountpoint, const QString &partitionName);

// 从已枚举的块设备里挑出「系统挂载点」：根、/boot、/home 以及系统盘上的
// 任何挂载点。共享路径命中它们要红字强确认。
// 刻意从已有 Block 列表推导，而不是另读一遍 /proc/mounts —— 两处读挂载表
// 迟早会因为解析口径不同而给出矛盾答案。
QStringList systemMountPoints(const QVector<Block> &blocks,
                              const QString &procMounts);

// 当前登录用户名，作为 SMB「映射用户」的默认值。
QString currentUserName();

// ── 发行版判定（给"一键装依赖"按钮把门）─────────────────────

// 从 /etc/os-release 的内容判断能不能用 apt 装东西。做成纯函数、把文件
// 内容当参数传进来，是为了能离线、无副作用地测各种发行版取值 —— 这个判断
// 直接决定要不要在 UI 上摆一个会跑 root 命令的按钮，测不到就等于没测。
//   aptInstallable：ID 或 ID_LIKE 里含 ubuntu/debian，即 apt 系
// 返回 true 只说明"发行版认得 apt"，不代表 apt 一定在 PATH —— 那是
// 控制器另外查的事，两件事分开，缺一个都不该出现安装按钮。
bool aptInstallable(const QString &osReleaseText);

// ── 包管理器与依赖清单（NAS 页顶「一键安装」的数据来源）───────
//
// 一键安装要同时照顾 dnf / apt / pacman 三家，所以「缺什么」和「装什么包名」
// 必须分开放：缺什么由探测决定，包名由下面这张常量表决定。两者混着写，迟早
// 会长出「把探测到的可执行名直接当包名喂给 root」那种代码 —— 那是把注入口
// 留在最需要 root 的地方。
enum class Pkg { None, Apt, Dnf, Pacman };

// 一条依赖：探测用的可执行名 + 三家各自的包名。
// 某一家是空列表 = 那家的官方仓库里没有这个包，界面要如实说出来，而不是摆
// 一个点了必然失败的按钮（Arch 的 targetcli 只在 AUR，就是这种情况）。
struct DepSpec
{
    QString     label;      // 人话，出现在确认框与 tooltip 里
    QString     binary;     // 探测用：在 PATH（含 sbin 兜底）里找这个名字
    QStringList apt;
    QStringList dnf;
    QStringList pacman;
};

// 这张表就是「一键安装」的安装清单。加一行等于给 root 加一条命令，所以每个
// 包名都必须是那家官方仓库里确实存在的名字（各家叫法不同，见 .cpp 注释）。
const QVector<DepSpec> &nasDepSpecs();

// 把 os-release 的 ID / ID_LIKE 拆成小写列表。纯函数，两种发行版判定共用
// 同一份解析，避免两处口径不一致（一处认 debian 一处不认，是最难查的 bug）。
QStringList osReleaseIds(const QString &osReleaseText);

// 该用哪家包管理器：先看发行版归属，再看工具是不是真在 PATH 里。
// 两个条件都要，是因为家用机上「装了别家的包管理器」和「os-release 被改写」
// 都常见；只信一个就会摆出一个必然失败的按钮。认不出来返回 None。
Pkg detectPkgManager(const QString &osReleaseText, bool haveApt,
                     bool haveDnf, bool havePacman);

// 界面上显示的名字。写 apt-get 而不是 apt：真正跑起来的程序就叫 apt-get，
// 确认框里给用户看的必须和实际执行的一致。
QString pkgManagerName(Pkg pm);

// 缺失依赖 → 该家要装的包名（按清单顺序、去重）。纯表查找，不碰网络不碰磁盘。
QStringList packagesToInstall(Pkg pm, const QStringList &missingBinaries);

// 缺失依赖里，这家装不了的那些（人话名）。列出来是让用户明白「为什么装完
// 还缺一项」，而不是以为程序漏装了。
QStringList packagesUnavailable(Pkg pm, const QStringList &missingBinaries);

// mergerfs 能不能走"从源码编一个"这条路。
//
// 为什么要这条：mergerfs 在 dnf 系（openEuler/Fedora）与 pacman 系（Arch 官方仓库）
// 都没有包 —— 实测 `dnf list --available mergerfs` 报 No matching Packages。但它的
// 源码自带 vendored libfuse（作者改过的 fork，Makefile 里先编成 libfuse.a 再静态
// 链进去），所以**不需要发行版的 fuse3 开发头**，只要 g++（C++17）、make、curl、
// strip。也就是说这两家的"一键安装"不必只能摊手：它可以真去编。
//
// apt 系返回 false：那边有现成的包，编译是绕远路，还多一份自己维护的产物。
bool mergerfsSourceInstallable(Pkg pm, const QStringList &missingBinaries);

// 缺失依赖对应的人话名，顺序与 missingBinaries 一致，给状态栏和确认框用。
QStringList dependencyLabels(const QStringList &missingBinaries);

// 包名字符白名单。表里写的都是常量，但这条链的终点是 root，所以生成命令前
// 再过一遍：有名字不在白名单内就整批拒绝，不猜、不转义、不部分执行。
bool isSafePackageName(const QString &name);

// ── RAID FS：挂载点校验 ──────────────────────────────────

// 挂载点必须是 /mnt 直接子目录。理由有三条，缺一不可：
//   1. 用户要求"挂载到 /mnt 下的某个目录"，范围就该锁死在这里；
//   2. /mnt 下的路径不会盖到系统运行需要的目录（/、/usr、/var、/home"
//      都在别处），挂错地方的爆炸半径最小；
//   3. 挂到一个已有内容的目录会让那些内容"看不见"（被挂载遮住），
//      锁在 /mnt/<名字> 这种新建目录上就不会遮东西。
QString validateMountPoint(const QString &path);

// 记录里的挂载点（重挂那一格用）。①那一格"只收 /mnt 的直接子目录"是**新建合并
// 目录**的规则：那里是用户随你起的地方，锁在 /mnt/<名字> 是为了不遮系统目录。
// 重挂要挂回的是它自己记着的那个目录，形状由别人定（/data/merged、/mnt/vol/x 都
// 合法），拿①那一格的规则去挡它，等于把"挂回原处"这条路挡死。这一条只守两样：
// 字符串进得了一行 shell（绝对、规范、无冒号、字符集收到最小），以及它不是系统
// 目录本身 —— 挂到 / 或 /usr 上是盖掉整棵树，不是并出一个目录。
QString validateRecordedMountPoint(const QString &path);

// 由 RAID 卷名推一个挂载目录，例如 /mnt/<卷名>。
// 卷名不合法时返回空串，让调用方去报错而不是拼出一个怪路径。
QString defaultMountPoint(const QString &volumeName);

// 挂载点是否与系统已有挂载冲突。返回空串表示不冲突。
// 这里比 SMB 那边严：SMB 只是"把目录共享出去"，挂载是"盖住目录"，
// 盖错地方比共享错地方难发现得多 —— 用户只会觉得文件"不见了"。
// 挂载点目录若已存在且非空，挂上去会把里面的内容"看不见"（被挂载遮住）。
// 这不是猜测：路径是否已存在、是否为空，只有看真实文件系统才知道，
// 所以这一条单独成函数，由调用方传 entryList 进来（模型层不自己碰磁盘，
// 保持可单测）。返回空串表示安全。
QString mountPointBusy(const QString &path, const QStringList &existingEntries);

QString mountPointConflict(const QString &path, const QStringList &systemMounts);


// ── SMB 已注册共享（按共享名这一个维度）────────────────────
//
// "已注册"的真定义只有 Samba 自己说了算：testparm -s 打印的是**合并后**的视图
// （主 smb.conf + 索引 + 片段）。主配置里手写的段（发行版自带的 [homes] [printers]
// [print$]）与本工具登记的片段在同一台机器上真实并存 —— 只读片段目录看不到前者，
// 而它们正在被 smbd 对外提供。以普通用户跑就够：主配置与片段目录都是世界可读，
// 这一段不需要提权，也不需要任何 Samba 写操作。
struct SmbShareInfo
{
    QString name;
    QString path;            // [homes] 这类没有 path（家目录是动态的）→ 空串
    QString comment;
    bool    readOnly   = true;   // Samba 的默认是 read only = yes
    bool    guestOk    = false;
    bool    browsable  = true;
    QStringList validUsers;       // 空 = 不限定（谁都能连，含匿名）。宏（%S 这类）原样
                                  // 留着：它是运行期展开的，不能当字面用户去比对
    QString forceUser;
    bool    printable  = false;   // [printers] 那类
    bool    fromFragment = false; // 本工具片段目录登记的（名字就是 <共享名>.conf）
};

// 改主 smb.conf 里的一个段：**只动那一段**，其余逐行原样保留（包括注释与空行，
// 那是别人写的东西，重写整份配置等于把别人的意图抹掉）。keyValues 是要设成什么的
// 键值对，段里没有的键追加在段尾。返回新全文；段不存在时返回空串（不猜、不新建
// —— 段不存在意味着解析到的共享与文件里的内容对不上，那是要人看一眼的状态）。
// [global] 拒绝：它是参数容器不是共享，改/删它等于改整台机器的共享入口。
QString patchMainSection(const QString &confText, const QString &shareName,
                         const QVector<QPair<QString, QString>> &keyValues);

// 删主 smb.conf 里的一个段（[name] 到下一个 [ 之前的全部行）。[global] 拒绝。
// 返回新全文；段不存在时返回空串。
QString removeMainSection(const QString &confText, const QString &shareName);

// Samba 映射用户的合法性。它会进 argv（chown）也会进 smb.conf 的 valid users，
// 而宏（%S、@group）与多用户列表在这里不能当字面用户用：查密码库、改属主、界面
// 那一格三处问的都是同一份，判据不能各写一遍。返回空串 = 合法。
QString validateSmbUser(const QString &user);

// 把 testparm -s 的输出解析成共享列表。[global] 不是共享。
// fragmentNames 是 /etc/samba/smb.d 里的文件名（"fnos.conf"），只用来标来源。
QVector<SmbShareInfo> parseTestparmShares(const QString &out,
                                           const QStringList &fragmentNames);

// 单分区 SMB 的默认导出路径：就是该分区的挂载点。
// 返回空串表示未挂载，UI 应提示"先挂载才能共享"。
QString defaultSharePath(const QString &mountpoint);

// ── 电视墙（扩展服务：影视库索引）──────────────────────────
//
// v1 只做**只读**索引：扫目录、认视频文件、读已有 nfo。
// 不重命名、不删除、不写任何媒体文件 —— 刮削器最可怕的不是读，
// 是替用户改文件名，一旦弄错是不可逆地打乱整个影视库。

// 支持的容器扩展名（大小写不敏感）。
// 注意 .ts：既是 TypeScript 也是 MPEG-TS。只靠扩展名会把
// vite.config.ts 认成视频（实测踩过），所以调用方必须再用体积
// 下限过滤，见 kMinVideoBytes。
bool isVideoExtension(const QString &path);
bool isSubtitleExtension(const QString &path);

// .ts 的歧义专门处理：true 表示这个 .ts 更像 MPEG-TS 而不是源码。
// 依据是体积（源码文件不会上百 MB）与同目录是否有视频伴侣文件。
bool looksLikeMpegTs(const QString &path, qint64 sizeBytes);

// 完整判定：扩展名 + .ts 的体积歧义一起处理。扫目录用它。
bool isVideoFile(const QString &path, qint64 sizeBytes);

// 视频体积下限：低于此值不当视频。用 20 MiB —— 一个真正的
// MPEG-TS 分片不会这么小，而 .ts 源码文件几乎不可能这么大。
qint64 minVideoBytes();

// 从文件名猜标题/年份/季集。刮削的主要输入就是文件名，
// 所以这一步值得单独测。解析不出来时返回空串，绝不瞎猜。
struct NameGuess {
    QString title;
    int     year = 0;
    int     season = 0;
    int     episode = 0;
    bool    hasSeasonEpisode() const { return season > 0 || episode > 0; }
};
NameGuess guessFromFileName(const QString &fileName);

// nfo 解析结果（Kodi 生态的既定格式）
struct NfoInfo {
    QString title;
    QString originalTitle;
    QString sortTitle;
    QString plot;
    QString tagline;
    int     year = 0;
    QString imdbId;
    QString tmdbId;
    QString mediatype;          // movie / tvshow / episode
    int     season = 0;
    int     episode = 0;
    QStringList genres;
    QStringList studios;
    QStringList actors;
    double  rating = 0.0;
    bool    ok = false;         // 解析是否成功（失败时调用方显示原始名）
};
NfoInfo parseNfo(const QString &xml);

// 是否像一段 nfo/xml（用于决定是否值得尝试解析）
bool looksLikeNfoFile(const QString &path);
} // namespace Nas

#endif // NASMODEL_H
