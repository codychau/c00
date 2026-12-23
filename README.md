# 家用服务器工具箱 (Home Server Toolbox)

**简体中文** · [English](README.en.md) · [繁體中文](README.zh-TW.md)
<!-- 本文件与 README.en.md / README.zh-TW.md 逐节对应。改了这一份请同步另两份：
     标题结构与代码块必须一一对齐，代码块里只翻注释、命令本体一个字节都不动。 -->

一个基于 Qt6 的 Linux 桌面工具，用于管理家庭服务器的各种功能。

![主界面：左侧导航 + 系统状态仪表（主板画板实时显示 CPU / 内存 / NVMe / SATA / GPU）](doc/img/screenshot.png)

<img src="doc/img/claude-banned.svg" width="72" alt="Claude 已划除"> **我与 Claude 不共戴天**

> 界面为深色机房控制台风格，配色令牌与实现说明见 [doc/THEME.md](doc/THEME.md)；
> 另有 4 套风格化 HTML 设计稿在 [doc/demos/](doc/demos/)。

## 功能

- **📊 状态仪表** — 系统资源监控（CPU、内存、磁盘、网络）
- **🎬 场景设定** — 按时间段自动启动 / 停止指定服务与虚机
  - 场景增删改，可为每个场景设置开始 / 结束时间与重复星期
  - 不同场景可分别控制多项系统 / 用户服务，以及虚机管理中的虚机
  - 定时执行需要保持工具箱运行，配置保存在 `~/.config/ServerToolbox/scenes.toml`
- **💾 存储管理** — 块设备树形查看、分区挂载、S.M.A.R.T 健康检测
  - **就绪状态检测** — 自动比对 `/etc/fstab` 与实际挂载点，显示分区「就绪/未就绪/未配置」状态
  - **挂载实况** — 读写（rw / ro）、挂给谁（挂载点的属主与组）、目录权限位、已用 / 容量
    直接排在设备树的列里，数据取自 `/proc/mounts` 的挂载选项、挂载点目录本身和 `statvfs`。
    双击或右键「挂载详情」看完整一份：UUID、卷标、fstab 条目，以及 fstab 期望的选项和
    实际生效的选项对不上的地方（「怎么变只读了」就靠这一行）
  - **右键菜单** — 挂载到… / 卸载 / 在文件管理器中打开 / 挂载详情 / 复制设备路径与挂载点。
    挂载对话框可勾选只读；NTFS、exFAT、FAT 这类文件系统自身没有 Unix 属主，
    可以直接填 `uid=` `gid=` `umask=` 决定挂给谁
  - **改属主** — 换这块盘挂给哪个用户，走哪条路由**文件系统类型**决定，不是能选的：
    NTFS / exFAT / FAT / FUSE 这类没有 Unix 属主的，属主是挂载时按 `uid=` `gid=` 现编的，
    只能卸载后带新选项重挂（改动只在挂载选项里，重启后按 fstab 走）；
    ext4 / XFS / btrfs 的属主写在文件系统里，`mount` 不认 `uid=`，走 `chown`，落盘持久。
    对话框实时列出将要执行的命令，卸载成功而挂载失败会用原选项把盘挂回去
  - **独占整页** — 下方原先嵌着的那块「挂载管理」已经去掉，设备树占满整页；
    那份 df 表仍然在导航的「文件挂载」里
  - **隐藏 loop 设备** — 默认过滤 ISO、Snap、AppImage 等 loop 镜像挂载条目，可勾选显示；刷新时尽量保留当前选中的真实设备
- **🖥️ 虚机管理** — QEMU/KVM 与 VirtualBox 虚拟机的一站式管理
  - 可视化编辑虚机配置（CPU、内存、磁盘、网络、端口转发等）
  - 统一磁盘列表：系统盘（启动盘，可选 virtio/SATA/IDE 接口）与数据盘在同一列表管理，支持 qemu-img / VBoxManage 建盘
  - 硬件直通（PCI 设备、Hugepages）
  - 「网络设置」统一组：QEMU（user/bridge/tap + 网卡型号 + VNC）、VirtualBox（NAT/桥接 + 网卡型号 + 桥接网卡）
  - VirtualBox 专属：目标 OS（含 64-bit 预设）、UEFI/BIOS 固件、ACPI/IOAPIC、RDP 远程控制（VRDE）
  - VirtualBox NAT 端口转发（写入 --natpf1，重复启动时先删旧规则再重建）
  - 自动启动
  - **等待挂载点** — 启动前主动挂载 fstab 中未就绪的设备，解决硬盘开机延迟挂载问题
  - 一键启动/停止，VNC 连接
- **🎮 娱乐选项** — 音量及分辨率控制 [实验性]
- **🤖 AI 选项** — AI 对话
- **⚙️ 服务控制** — 管理系统服务
- **🌐 服务门户** — 把本机正在监听的端口扫成卡片（不依赖 `ss`/`netstat`/`lsof` —— 这台的镜像里三个都没有）
  - **端口 → 卡片** — 每张卡给出名字、端口、进程与绑定地址、可直接打开的地址。名字与用途是**进程识别规则**
    现认的：规则看 `/proc/<pid>/comm` 与命令行（`sshd` / `smbd` / `jellyfin` / `websockify` / `qemu-system`…），
    认不出来的用进程名，再没有就写「端口 N」；只有归属进程看不见时（非 root 跑）才按标准口与上游默认口
    （22 / 445 / 8096…）兜底
  - **「复制」与「打开」** — 复制地址，或交给本机浏览器打开。镜像里没有浏览器（也没有 `xdg-open`）时，
    「打开」会把这件事和装法直接说出来，不会点了没反应
  - **每张卡片自带「编辑」** — 改名、加说明、改地址、隐藏；动作卡片还能直接删掉。
    工具行另有一个 **「新增卡片」**：可以加一张手写端口卡片（服务停了、外链），
    也可以加**动作卡片** —— IPMI 电源管理（开机 / 关机 / 重启 / 定位灯，走本机
    bmc-ctl）、IPMI 风扇管理（自动/低/中/高 + 自定义最低转速）、IPMI 功耗管理
    （ThermalProfile：默认/最大性能/最小功耗）、主机关机、主机重启（`systemctl poweroff/reboot`）。动作卡片的按钮
    点下去还要再确认一次；网页版上这些动作要求再输当前用户密码（和 DSH 解锁同一套校验）。
    **IPMI 卡片先看机器有没有 IPMI**：探测本机 bmc-ctl + 免密权限，没有就把这三个类型
    在「新增卡片」里禁用并说明缺什么；机型名也从 DMI 读（Dell 才显示 iDRAC（型号），
    别处只写 IPMI/BMC）—— 这份程序是公开的，不能假设对方是服务器。
    配置存在 `~/.config/ServerToolbox/portal.toml`（容器里就是宿主上的 `c00-app/config`）
  - **QEMU 虚机卡片（可开关机）** — 认虚机的顺序是：先认**工具箱自己的虚机管理器**
    （虚机管理页那套 `vms.toml`，开机命令用 `buildQemuArgs` 现拼，改了配置跟着变），
    再**扫 QEMU 进程**（`qemu-system-*` / `qemu-kvm`）—— 于是那些不是工具箱建的、脚本起的
    虚机也能被认出来。名字、内存、vCPU、VNC 端口、端口转发、monitor / QMP socket、系统盘
    都从命令行读；`websockify` 的命令行里写着「网页端口 → VNC 端口」，用它给卡片配一个
    「打开控制台」，不把某台机器上的 6090 写死进代码。卡片上有 **开机 / 优雅关机 / 强制停止**
    三个按钮（执行前确认，网页版还要输密码）：开机 = 按命令行（或 `portal.toml` 里记的
    `args`）用 `setsid` 脱离会话跑起来、等 6 秒确认进程真在；优雅关机 = 往 monitor/QMP socket
    发 `system_powerdown`（等于按机箱电源键，客户机自己关）；强制停止 = 先 `SIGTERM`、5 秒
    不走再 `SIGKILL`。脚本起的虚机第一次扫到时会把整条命令行记进 `portal.toml`（`kind="vm"`
    那一条的 `args`），它停了以后卡片还在、还能按原样开机。**虚机管理里建的虚机，卡片跟着
    `vms.toml` 走、一直在**：关机以后也不隐藏，卡片上就是「开机」，门户这边不提供删除/隐藏
    （要删虚机本身请到虚机管理页）；脚本起的虚机才走门户自己的记录：运行中删除 = 隐藏，
    停着可以真删。应用跑在容器里时（c00 桌面），宿主的根
    在 `/host`：路径都从 `/host` 认，宿主的 qemu 靠宿主的 `ld.so` + 宿主的库目录跑起来
    （容器与宿主 glibc 不同），宿主 pid 命名空间与容器共用（`--pid=host`）所以 `kill()` 直接生效；
    开局面前会顺手补出 socket 目录（比如 `/run/ServerToolbox`），省得 QEMU 一上来 bind 就失败
  - **每张卡片都自带「删除」** — 手动卡片、动作卡片按一下就从 `portal.toml` 里删掉；**扫出来的端口
    卡片（真在监听）删除 = 隐藏**，只是不再显示，不会停掉那个服务（工具箱是只读的）。隐藏的卡片会在
    「服务入口」下面显示成「已隐藏 N 张（点此恢复）」，点一下全部回来。
  - **资源卡** — CPU（两次 `/proc/stat` 采样算区间占用）、内存（`MemAvailable`）、磁盘最满的卷（同一个块设备只算一次）
  - **端口速查表** — 表**由扫描生成**：只列本机真在监听的端口，每一行的名字与用途都是按进程认出来的
    （服务没在跑的条目不进表 —— 想留着建卡片请用「新增卡片」）。行尾按机器补上现算的信息：没有 IPMI 就不出现，
    Dell 才写「iDRAC（型号）」，别处只写「带内 IPMI（IPMI/BMC）」；跑着的 QEMU 虚机把「这一格属于哪台虚机」
    补到对应的端口行上（网页 / VNC / 转发口都从这台机器现扫，"第几台虚机用 6090"那种号码是某台机器上的
    私有约定，不写死）。
    **右键任意一行可以直接建卡片**：一行只有一个端口就直接建；一行多个端口（同一个进程开了好几个口，
    比如 Samba 的 445 / 139）会列出来让你挑，也可以「全部创建」。表里的名字与说明直接带进卡片，
    卡片建成手动的，服务停了卡片也留着。已经有的卡片不会再建一张，菜单里改成「编辑卡片」。
    外置 BMC 这类外链不是本机端口，属于某台机器的配置 —— 写成 `portal.toml` 里的卡片，不进这张表。
  - **网页版（8088）** — 同一份数据层的浏览器版本，样式与交互照原来那个 nginx 门户：深色渐变底、
    卡片顶部一道 accent 色、状态圆点呼吸、右上角抓手**拖动排序**（松手即存，还有「恢复默认顺序」）。
    性能卡（CPU / 内存 / 磁盘）与服务卡在**同一个网格**里，性能卡也能拖到服务卡片后面。
    工具箱自己起 HTTP 服务，默认 `http://<本机IP>:8088`，不依赖 nginx、也不依赖静态文件；
    页面每 10 秒拉一次 `/api/state`。顺序 POST 到 `/api/order` 后写进 `portal.toml` 的 `order`，
    所以换浏览器、换设备看到的顺序一致（原来那版只能存本机 localStorage）。
    8088 被占（例如本机那个 nginx 门户还在跑）时不会假装启动：桌面页写明原因并每 5 秒重试，
    也可以点「停掉 nginx 门户」把宿主上的 pod `portal` 停掉并删除（有确认框，逐条列出要跑的命令）。
    端口在 `~/.config/ServerToolbox/portal.toml` 的 `[web]` 里改（`enabled` / `port`）。
    **网页标题也可配**：`[web] title = "家里的服务门户"` —— 浏览器标签和页面大标题都换掉，
    不写就还是「服务门户」（改完刷一下页面即可，不用重启）。
    「只看网页服务」**默认勾上**，网页版跟着它少列卡片（关掉勾选两边一起多出来）——
    留的是已知 HTTP 的端口与手动卡片，SSH / VNC 原生死端口这些不进卡片。
  - **DSH 的 token：输密码解锁（桌面页与网页版都有）** — DSH 的地址是 `…/?token=…`，
    token 每次启动都变。卡片上先显示打码版（前 4 后 4），点「解锁 token」输入**当前用户的
    登录密码**（默认 `cody`，可在 `[gate] user` 改），校验通过后卡片里换成完整 token、
    「打开」自动带上 `?token=…`，「复制」也复制带 token 的地址。
    密码校验走宿主 `/etc/shadow`（永远是最新的登录密码；读不到时退回门户那份
    `.dshpasswd`），token 从 DSH 自己的日志（最后一条 `token=`）或门户的 `dsh.token` 读。
    密码与 token 只在内存里过一遍，不落盘；网页版的解锁只在当前页面有效，刷新就没了。
    网页版的解锁接口连错 5 次会 429 一分钟。
  - **对外地址（多网卡）** — 页面上的「对外地址」是**可编辑下拉框**：列出本机所有 IPv4（还有
    「自动」），选一张或直接输入。自动挑的那个不一定是你能访问的那张 —— 这台机器就有
    `wlp4s0 10.0.1.221`（WiFi）和 `tun0 10.126.126.2`（隧道）两张，默认会挑到前者。
    选对了之后，卡片上的地址、网页版地址、`/api/state` 的 `host` 全跟着变；存在 `[web] host`。
- **📋 日志管理** — 应用日志 + 系统日志查看
- **📂 文件挂载** — 磁盘设备挂载管理
- **📁 NAS** — 挑分区拖线：mdadm 组 RAID 导 iSCSI，mergerfs 把几个分区并成一个目录，或镜像存两份后走 SMB
  - 参数分三页（从左到右就是做事顺序）：**「RAID 带区卷」**（名称、条带粒度、写入策略、
    两份副本、合并目录 —— 盘怎么拼全在这一页）、**「文件共享服务」**（iSCSI / SMB，卷怎么交出去）、
    **「扩展服务」**。阵列设置不再堆在标签页上方，也不再有一个点不动的「RAID 挂载目录」单选
  - **一键安装依赖的组件** — 页顶通栏橘黄按钮，认得 `dnf` / `apt-get` / `pacman` 三家：
    先弹确认框（缺什么 → 装哪些包、会跑哪几条命令，装不了的如实说装不了），
    再要 sudo 密码，包管理器的输出实时进页面上的日志框；装失败贴原话，不假装成功
  - 装齐之后按钮和右上角那句「缺少：…」一起消失；再缺东西时任何一次刷新都会让它回来
  - `configfs` 没挂载、内核里没有 LIO 模块、nasrs 引擎不在 —— 这几样**装包补不了**，
    所以不写在「缺少：…」里（否则会出现"按钮消失了却还在提示缺东西"），
    而是单独写在导出页底部，附现成的处置命令；只在 iSCSI 出口下才提它们
  - 包名按各家叫法给（Debian/Ubuntu 是 `targetcli-fb`、`samba-common-bin`；
    Arch 官方仓库没有 targetcli，就不塞 AUR 包骗人）
  - **mergerfs 合并目录（第三方 FUSE）** — 选 ≥2 个分区：source 就是它们**已有的挂载点**，
    mergerfs 把这几个目录并成 `/mnt/<卷名>` 一个目录。不建大文件、不碰分区、不抹数据，
    普通用户权限就够。可用容量 = **各分区空闲之和**。
    - **它不是 RAID0**，界面也不叫它 RAID0：一个文件整个落在一个分区上，没有条带；
      坏一块盘，丢的是那块盘上的文件，不是整卷。页面上那一行说明是常驻的，不藏进 tooltip。
    - 唯一需要你选的参数是**写入策略**（新文件落到哪个分区）：最空闲优先（mfs，默认，
      各盘使用率均衡）、顺序填满（eol，账好算但第一块盘承担了全部写入）、最紧优先（lfs）。
      选完立刻在状态栏写清后果。原来的「条带粒度」那一行对 mergerfs 整行收掉。
    - 页顶的**一键安装会按系统能力选路**：apt 系仓库里有现成的包，直接 `apt-get install`；
      openEuler / Fedora 的仓库里没有（实测 `dnf list --available mergerfs` 报
      `No matching Packages`），Arch 只在 AUR —— 那两家它会**从源码编一个**：抓 Debian pool
      的 `mergerfs_*.orig.tar.gz`，`make -j` 之后 `strip`，装到 `/usr/local/bin/mergerfs`。
      编得动的原因是 mergerfs 的源码自带 vendored libfuse（作者改过的 fork，Makefile 里先
      编成 `libfuse.a` 再静态链进去），所以**不需要发行版的 fuse3 开发头** —— 那正是 openEuler
      上装不上的那一类包。只要 g++（C++17）、make、curl。约 1.2 MB，编完 `--version` 自检。
      （脚本也单独留着：`packaging/build-mergerfs.sh`，脱离界面也能跑。）
    - 编不出来也不会装成功假象：确认框先列出会跑的每条命令，失败的原话贴进日志框；
      `--version` 跑不通就整条算失败。
    - 出口只有 SMB（它交出来的是目录，没有块设备可导 iSCSI）。挂载合并目录是 mergerfs 自己的
      动作，在「RAID 带区卷」页里点「挂载合并目录」，跟参数放在一起，不再是一个导出单选。
  - **软件镜像 RAID1（`nasrs mirror`）** — 选正好两个分区：两边都是完整的目录副本，
    访问者读其中一份。它是三条路线里唯一**不依赖任何外部包**的一条 —— 引擎随程序一起发布，
    不要 root、不要内核模块、不要 NBD/LIO，连同步本身都不走 pkexec
    - 可用容量是**一份**，不是两块之和。两份落在同一块盘上时红字说清后果（这块盘
      一坏，两份一起没 = 零冗余），右边给一个「知道了」：点了就放行同步与查副本，**整行红字
      随之收起来**（那句"坏盘时照样一起没"已经进了状态栏；换分区组合时它会自己回来）。
      **不硬性挡死** —— 拿它当同一块盘上的备份目录是正当用法，防误删有用、防坏盘
      没用，界面不该替用户决定他不需要一份拷贝。确认记的是**这一对分区**，换分区
      组合就要重新确认（用布尔记的话，一次无关的确认会永久放行最该挡的那条）；
      每 5 分钟那个定时同步也过同一道闸。成员数量不是 2 这条**不给**「知道了」：
      谁是主、坏了顶哪份都没定义，点一下不会让语义变清楚。
    - 同步**只增不删**：主网上误删的文件不会跟着同步过去。要清掉副本上多余的，
      得单独勾选，并且和建阵列一样手输卷名确认
    - 出口只有 SMB（它交出来的是目录，不是块设备）；可以选对外读主副本还是副本网，
      读副本网时共享**强制只读** —— 访客写进去的东西会被下一次同步无声盖掉，
      那比一开始就不给写更糟
  - **根分区与 /boot 不摆上盘位** — 承载 `/`、`/boot`、`/boot/efi` 的分区（包括 LVM / 加密卷
    底下真正的那个分区）根本不列为候选：根分区进 mergerfs 会把系统目录并进合并卷，
    `/boot` 被抹掉机器就起不来。应用跑在容器里时看的是宿主的挂载表（`/host/proc/1/mounts`），
    不然内层容器只看得到自己的 overlay 根，这条判据会静默失效。
  - **盘位下面的彩线** — 已经在阵列/合并卷里的分区，盘位底下画一条该阵列的横线；
    同色 = 同一套卷，鼠标悬停写出是哪一套，面板下面还有一行同色图例。
    三条路线各按自己的证据探测：mdadm 读 `/proc/mdstat`；mergerfs 翻它自己进程的
    argv（挂载表里只剩 source 的 basename —— 实测 `/vol1:/vol2` 挂上之后
    `/proc/mounts` 里是 `vol1:vol2`，路径只在进程 argv 里）；镜像看
    `<挂载点>/<卷名>.nas-mirror` 目录本身（nasrs 不写状态文件）。
    只画、不拦人：镜像与合并卷本来就可以共用分区，能不能选仍由 `Nas::judge` 判；
    但线画出来之后，就不会再有"我以为这两个分区还是空的"这种选择。

## 在容器里跑（Podman / Docker）

程序启动时认一次自己在不在容器里，在的话弹一个警告框：「容器环境下部分功能将无法正常使用」。
这句话必须**弹出来**而不是写在某个页面里 —— 容器里失效的方式是"看起来一切正常"：
读到的磁盘、进程、端口都是容器自己的那一份，无声无息。实测的例子就摆在眼前：容器里
`/proc/mounts` 的根是 overlay，宿主的 `/` 与 `/boot` 根本不在表里，NAS 页一度把
承载根分区的那块盘当成可选分区摆了出来。

- **凭什么说在容器里**（依据列在弹窗的「显示判定依据」里，不空口说一句）：
  `/run/.containerenv`（Podman 留的）、`/.dockerenv`（Docker 留的）、环境变量
  `container=`、以及**我们自己那个 `/`** 是不是容器存储里的 overlay 层。
  最后一条只认根那一行：宿主自己的 `/proc/self/mountinfo` 里本来就有正在跑的容器
  留下的 overlay 行（本机实测 4 行），笼统地搜"有没有 containers/storage"会让
  在宿主上直接跑的人也被警告"你在容器里"
- **警告里说清这台机器上具体哪几块不可信**，按当场实测的来，不是背清单：
  宿主根没挂在 `/host` → 磁盘 / 挂载那几页列的是容器自己的设备；与宿主不共用 PID
  命名空间 → 虚机管理、服务门户、状态仪表看到的是容器里的进程与端口；
  `/dev/kvm` 开不了 → 虚机起不来；容器里没有 systemd → 服务控制没有对象可管。
  共用 PID 命名空间这件事，读宿主的 `/proc/1/ns/pid` 认不出来（那是 magic symlink，
  读别人的要 ptrace 权限，实测 `--privileged` 也 `Permission denied`），于是退一步
  看自己的 ns inode 是不是初始 PID 命名空间那个 `4026531836`；这条只会在"宿主自己
  也是容器"时偏保守（报成没共用），不会反过来骗人
- **`--daemon`（无界面）时写进 stderr**，`QT_QPA_PLATFORM=offscreen`（无头自检）时也写
  stderr —— 那种场合弹模态框只会把主循环卡在一个谁也看不见的框里
- **每次都弹，不记「不再提示」**：这个程序平时的跑法就是那个 rootful 桌面容器，
  记了之后没人会再看见这句话，而它说的事情每次启动都还是真的

## 依赖

- Qt6 (Core, Widgets)
- emoji 字体（界面图标用；多数发行版默认不带，缺了图标显示成 `□`，见「图标字体」）
- toml++ (C++17 TOML 解析库，已集成)
- QEMU (运行时，虚机管理需要)
- `systemd` (服务管理需要)

## 构建

```bash
# 安装依赖 (Arch Linux / Manjaro)
sudo pacman -S qt6-base cmake gcc

# 构建
mkdir build && cd build
cmake ..
make -j$(nproc)

# 运行
./server-toolbox
```

## 配置文件

虚拟机配置存储在 `~/.config/ServerToolbox/vms.toml`，使用 TOML 格式。

## 无界面运行（`--daemon`）

门户网页版可以单独跑：不建窗口、不需要 `DISPLAY`，只有那个 HTTP 服务。

```bash
server-toolbox --daemon --config /etc/servertoolbox/portal.toml
```

- 行为与界面里那套完全一致（同一份 `PortalData` / `PortalWebServer`）：卡片、拖动顺序、
  动作按钮、密码校验、DSH token 都在，只是没有图形界面 —— 改卡片就改那个 TOML。
- `--config <文件>` 指定门户配置（`--daemon` 与界面模式都认）。不给就用默认的
  `~/.config/ServerToolbox/portal.toml`（容器里是宿主的 `c00-app/config`）。
- 端口被占不会退出：日志里写明原因（`The bound address is already in use`），每 5 秒重试，
  对方一停就接管 —— 和界面版同一个行为。
- `SIGTERM` / `SIGINT` 正常退出，可以直接交给 systemd：

```ini
# /etc/systemd/system/server-toolbox-portal.service
[Unit]
Description=Home Server Toolbox portal (web only)
After=network-online.target

[Service]
ExecStart=/usr/local/bin/server-toolbox --daemon --config /etc/servertoolbox/portal.toml
Restart=on-failure
# 用户名按需要改：校验门户动作密码会读宿主 /etc/shadow，读不到会退回
# ~/portal/secrets/.dshpasswd；调 IPMI 还要 sudoers 白名单。
User=root

[Install]
WantedBy=multi-user.target
```

`--help` 列出全部参数（`--health-daemon`、`--reboot` 这些内部用的也在里面）。

## 看门狗自动重启

工具提供 `servertoolbox-watchdog` 系统服务（root 权限，开机自启）。它周期探测 nginx 端口；一旦 nginx 拒绝连接，立即对 SSH 做**协议握手**验证。当 **nginx 拒绝连接且 SSH 无法完成握手**（连接被拒、卡死无响应或超时，即系统 userspace 异常但内核尚存）时，会自动重启本机。

- SSH 健康判定以收到 `SSH-...` 协议标识串为准，而非仅 TCP 连通：sshd 卡死或系统挂起时内核仍可能替监听套接字完成三次握手，只看端口会漏判。
- 触发前会检查**重启冷却期**（`cooldown_sec`），避免频繁重启。
- 重启采用**分层降级**：先尝试 `systemctl reboot`（干净重启），若 15 秒内系统仍无响应，则通过内核 **Magic SysRq**（`sync → umount → reboot`）硬重启，绕过所有 userspace。
- 在「状态」页面点击 **🛡 安装看门狗** 可配置并安装该服务。安装对话框中可勾选 **同时配置内核级死机检测**，复用同一次 sudo 密码一并完成；还可设定 **机器中途休息**（每周定时优雅重启，见下节）；另提供 **🔄 测试硬重启** 按钮与 **♻️ 关闭内核检测** 入口。

### 内核级死机检测

安装看门狗时可一并开启内核级死机检测（写入 `/etc/sysctl.d/95-servertoolbox-hang.conf`，可随时通过「♻️ 关闭内核检测」移除）：

- `softlockup_panic` / `hardlockup_panic` / `panic_on_oops`：CPU 锁死（硬锁死走 NMI，关中断也能检测）或内核 oops 时触发 panic，配合 `kernel.panic = 10` 在 10 秒后自动重启。
- `kdump`：崩溃时由 crash kernel 抓取 vmcore 与内核日志到 `/var/crash/`（`crashkernel` 内存已在启动参数中预留）。
- `hung_task_panic`（默认关闭）：进程 D 状态卡死超过 120s 也自动重启；对磁盘/IO 卡死最有效，但可能因合法的大 I/O 误重启，需要时再勾选。

> 说明：内核级检测依赖内核自身的检测线程仍能运行；若整机彻底冻结（连 NMI 都无法进入），仍需硬件看门狗或外置断电复位。

### 机器中途休息（每周定时优雅重启）

安装看门狗时可勾选 **机器中途休息（每周定时优雅重启）**：选定每周的休息日（周一…周日，可多选）与一个时间段（`HH:mm → HH:mm`），看门狗会在**进入时间段的第一个检测周期**自动重启本机，用于在低峰时段让机器"休息"。

- 走优雅重启（`systemctl reboot`），15 秒未生效则回退内核级 Magic SysRq 硬重启。
- 每个休息日最多触发一次：执行日期写入配置的 `rest_last_run`，重启后守护进程随开机自启，不会在同一个窗口里循环重启。
- 起始时间晚于结束时间表示**跨午夜窗口**（如 22:00 → 02:00，归属起始日）。
- 配置项位于 `~/.config/ServerToolbox/health.toml`：`rest_enabled`、`rest_days`（ISO 星期，1=周一 … 7=周日）、`rest_start`、`rest_end`、`rest_last_run`。

### 强制重启命令行

`server-toolbox` 支持 `--force-reboot` 参数，会直接执行上述内核级硬重启（需要 root 权限）：

```bash
sudo server-toolbox --force-reboot
```

> 说明：`--force-reboot` 通过写入 `/proc/sys/kernel/sysrq` 触发重启，仅在内核可响应时有效；非 root 下会因权限失败而不触发。

## 安装到本地

运行 `build-install.sh` 会自动安装系统依赖、编译并将程序安装到 `~/.local/bin`：

```bash
./build-install.sh
# 或（首次安装依赖时）
sudo ./build-install.sh
```

安装后通过 `~/.local/bin/server-toolbox` 运行。若该路径未在你的 `PATH` 中，可执行 `export PATH="$HOME/.local/bin:$PATH"`。

## 图标字体

界面里的 📊💾🖥️📂⚙️ 等图标是 Unicode emoji，由字体渲染。**多数发行版默认不带
emoji 字体**（Ubuntu server 完全没有，`fc-list | grep -ci emoji` 得 0），图标会
渲染成 `□`。

装上字体通常还不够 —— 还需要 fontconfig 的 emoji 通用名重写规则，它由包的
maintainer script 安装。只解包字体文件（`dpkg-deb -x`）而不跑安装脚本时规则
缺失，症状是 `fc-list` 能列出字体、`fc-match emoji` 也正常，但按字符匹配仍拿
不到 emoji 字体。

```bash
sudo apt install fonts-noto-color-emoji    # Debian/Ubuntu
sudo pacman -S noto-fonts-emoji            # Arch
# 无 sudo 时：字体放 ~/.local/share/fonts/，再补一条 fontconfig 规则
mkdir -p ~/.config/fontconfig/fonts
cat > ~/.config/fontconfig/fonts/99-emoji-fallback.conf <<'EOF'
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig>
  <match target="pattern">
    <test qual="any" name="family"><string>emoji</string></test>
    <edit name="family" mode="assign" binding="same"><string>Noto Color Emoji</string></edit>
  </match>
</fontconfig>
EOF
fc-cache -f
```

验证要用 Qt 的判据，别用 `fc-match <字符>` —— 该命令行不做 charset 匹配，
只证明字体没被索引，不能证明渲染会缺字：

```cpp
QFontMetricsF fm(QFont());        // 真实回退链下的覆盖情况
fm.inFontUcs4(0x1F4CA);           // true = 能画出来
```

`U+FE0F`（变体选择符）在 `inFontUcs4` 下恒为 false，属正常 —— 它本就不该有字形。
实测它在 Qt 里不会画成方块，代码里保留 `⚠️` `▶️` 这类带 FE0F 的写法是安全的。

AppImage 已内置该字体，不受本节影响。

### LIO / iSCSI 的几个坑（本机实证）

导出块设备要加载的是 **target_core_iblock**（= IBLOCK = `/backstores/block`），
不是名字看起来更贴切的 `target_core_file` —— 后者是 FILEIO，对应
`/backstores/fileio`，加载它之后 `/backstores/` 下压根不会出现 `block`。

| 模块 | modinfo description | 对应 backstore |
|---|---|---|
| `target_core_iblock` | TCM IBLOCK subsystem plugin | `block`（块设备） |
| `target_core_file` | TCM FILEIO subsystem plugin | `fileio`（普通文件） |
| `target_core_user` | TCM USER subsystem plugin | `user`（用户态，depends uio） |

持久化：`targetcli saveconfig` 在 Ubuntu 上写到
**`/etc/rtslib-fb-target/saveconfig.json`**，不是老文档里的 `/etc/target/saveconfig.json`。
开机恢复单元 `target.service`（`targetctl restore`）由 **python3-rtslib-fb** 提供，
`targetcli-fb` 只装 `targetclid.service/socket` —— 只装 targetcli 不会有自动恢复。

自研 RAID0 那条（`nasrs serve` + `raid.rs` + `nbd.rs`）已整条删除，这一格改用
第三方 **mergerfs**。删掉的理由就是下面这段：导出成块设备要 loop/NBD + root +
内核模块，而更省事的那条路不存在 —— crates.io 上 `tcmu`/`libtcmu`/`tcmu-rs`
全部不存在，GitHub 上只有两个多年停更的实验仓库，自己裸写 uio + netlink 是按周
起的工作量。`serve` 算完布局就退出码 3，从未端到端跑通过，所以界面里那一格长期
老实写着"引擎未实现"。mergerfs 是别人已经写完、并躺在发行版仓库里的东西，代价是
它给的是目录而不是块设备：这一格因此不声称条带，也不声称冗余，可用容量是各分区
空闲之和。

镜像那条是另一回事，走 `nasrs mirror`：纯用户态的**单向**拷贝 ——
临时文件写完 `sync_all` 再 `rename`，mtime 用 `utimensat` 保住，所以第二轮
只拷真正变过的文件。不一致一律以主网为准，**不比时间戳**（时钟不可信）。
它不碰 FUSE、不碰 NBD 也不碰 LIO，因此上面那条导出层的坑完全不在它的路径上。
nasrs 现在只做这一件事。


## 打包 AppImage

字体已随包（约 27 MB）。`EMOJI_FONT=none` 可去掉字体（省 9.5 MB），
`EMOJI_FONT=/path/to.ttf` 可指定别的字体。

一条命令产出单文件可执行程序（免安装，拷到别的 x86_64 Linux 上直接跑）：

```bash
./packaging/build-appimage.sh
# → dist/server-toolbox-1.1.0-x86_64.AppImage
VERSION=1.2.0 ./packaging/build-appimage.sh     # 自定义版本号
```

适用面是**有 X / GL 的桌面机器**，不是无头服务器：libGL、libEGL、X11 按通行做法留给宿主，
所以在一台没装 GL 的服务器（本机 openEuler 26.09 就是）上跑会停在
`libEGL.so.1: cannot open shared object file`。要在这类机器上跑，用容器镜像
（`Containerfile`，里面带 mesa 与 libglvnd）。

打包范围：程序本体 + `llama-proxy` + **`nasrs`（自研镜像引擎）** + **Qt 自己的库和插件**
（core/gui/widgets/network/dbus、xcb / wayland 平台插件、imageformats），外加
**`libproxy`**（QtGui 的直接依赖，14 KB，服务器发行版常不装）。
**mergerfs 有两种来源，都按「同目录 → ../lib → /usr/local/bin → /usr/bin → PATH」找**：
apt 系装发行版的包；dnf/pacman 系由一键安装从源码编一个（`packaging/build-mergerfs.sh`，
静态链 vendored libfuse，不依赖发行版的 fuse3），编出来可以放程序旁边（同目录），
也可以留在 `/usr/local/bin`。它不随 AppImage 发布 —— 编它要 g++/make，包里带一份
等于把发行版的活提前干完，还多一份要跟着 glibc 走的产物；FUSE 挂载助手与内核 fuse
模块也跟系统走。
libc、libGL、X11、
ICU 等系统库一律不打进去 —— AppImage 的通行做法是依赖宿主已有的系统库，把 glibc 打包反而会在
别的发行版上崩。

自检做三件事，不是"打包机上能跑"那种：
1. AppDir 结构（AppRun / desktop / 图标 / Qt 库 / 平台插件 / emoji 字体 / nasrs）；
2. **依赖闭合**：把包内 `usr/lib` 当成唯一库路径，看谁还 `not found`（白名单里的系统库
   过滤掉，剩下的就是真缺口）；
3. AppRun 必须把包内 `usr/lib` 写进 `LD_LIBRARY_PATH` —— 少了这条，在装了 Qt 的机器上
   照样起（用的是系统 Qt，捆绑那份白打了），到没装 Qt 的机器上才炸。

`nasrs` 少了会**直接终止打包**：少一个引擎属于"产出一个残废包"——包照样能启动，界面只在选
自研引擎时说一句"引擎不在程序旁边"，靠启动自检是发现不了的。确实要打一个不含自研引擎的包，
设 `ALLOW_MISSING_NASRS=1`。emoji 字体与许可证的查找认 Debian 和 RPM 两种布局
（`/usr/share/fonts/truetype/noto/` 与 `/usr/share/fonts/google-noto-emoji/`、
`/usr/share/licenses/…`），在 openEuler 上打出来的包字体是齐的。

跑之前需要 appimagetool 一次：

```bash
curl -L -o build/appimagetool \
  https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage
chmod +x build/appimagetool
```

在**没有 FUSE 的环境**（容器、CI）里跑 AppImage 或 appimagetool，加
`export APPIMAGE_EXTRACT_AND_RUN=1` 绕开挂载。

## 顶部截图

顶部那张图是 `doc/img/screenshot.png`（仓库里的静态图）。
**无头截图脚手架（`preview/` 下的 `app_shot`、`board_shot` 与全部界面探针）已整体移除**，
所以改了界面之后没法再用一条命令重生成这张图 —— 界面验收请在真实桌面上做。
要换图：在桌面上截图，覆盖 `doc/img/screenshot.png` 即可。

## 许可证

MIT + NO CLAUDE 许可协议（MITNC-1.0），详见 [LICENSE](LICENSE) 文件。在 MIT 授权的基础上明确排除 Anthropic/Claude 相关方（含 Claude 系模型与产品、爬虫、训练管线），禁止其以任何形式使用、训练或数据挖掘本作品。
