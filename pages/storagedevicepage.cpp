#include "storagedevicepage.h"
#include "smartdialog.h"
#include "formatdialog.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDialog>
#include <QLineEdit>
#include <QFormLayout>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QMessageBox>
#include <QCheckBox>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QMenu>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>

#include <sys/statvfs.h>

// 自定义角色：存储设备类型
static constexpr int RoleType   = Qt::UserRole + 1;
static constexpr int RoleName   = Qt::UserRole + 2;
static constexpr int RoleFsType = Qt::UserRole + 3;
static constexpr int RoleMount  = Qt::UserRole + 4;
static constexpr int RoleUuid   = Qt::UserRole + 5;
static constexpr int RoleLabel  = Qt::UserRole + 6;

// 列序号。状态列固定最后一列（stretchLastSection 撑着它）。
static constexpr int kColDev    = 0;
static constexpr int kColSize   = 1;
static constexpr int kColType   = 2;
static constexpr int kColFs     = 3;
static constexpr int kColMount  = 4;
static constexpr int kColRW     = 5;   // 读写 / 只读
static constexpr int kColOwner  = 6;   // 挂载点属主：这块盘挂给了谁
static constexpr int kColMode   = 7;   // 挂载点权限位
static constexpr int kColUse    = 8;   // 已用 / 容量
static constexpr int kColState  = 9;
static constexpr int kColCount  = 10;

// 前向声明
static int countAllItems(QTreeWidgetItem *root);
static QString humanSize(qint64 bytes);
static QString canonPath(const QString &path);

StorageDevicePage::StorageDevicePage(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    // ── 树形列表 ──
    m_tree = new QTreeWidget();
    m_tree->setColumnCount(kColCount);
    m_tree->setHeaderLabels({"设备", "大小", "类型", "文件系统", "挂载点",
                             "读写", "属主 / 组", "权限", "已用 / 容量", "状态"});
    m_tree->header()->setStretchLastSection(true);
    m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tree->setAlternatingRowColors(true);
    m_tree->setAnimated(true);
    m_tree->setRootIsDecorated(true);
    m_tree->setAllColumnsShowFocus(true);
    m_tree->header()->setMinimumSectionSize(56);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tree, &QTreeWidget::itemSelectionChanged,
            this, &StorageDevicePage::onSelectionChanged);
    connect(m_tree, &QTreeWidget::customContextMenuRequested,
            this, &StorageDevicePage::onTreeContextMenu);
    connect(m_tree, &QTreeWidget::itemDoubleClicked,
            this, &StorageDevicePage::onItemDoubleClicked);
    layout->addWidget(m_tree, 1);

    // ── 底部按钮行 ──
    auto *row = new QHBoxLayout();
    m_status = new QLabel("右键设备行可挂载 / 卸载 · 双击看挂载详情");
    m_status->setProperty("role", "mute");
    row->addWidget(m_status, 1);

    m_formatBtn = new QPushButton("🔧 格式化");
    m_formatBtn->setVisible(false);
    m_formatBtn->setToolTip("格式化此分区");
    m_formatBtn->setStyleSheet(
        "QPushButton { background: #dc2626; color: white; padding: 2px 12px; "
        "border-radius: 4px; font-weight: bold; }"
        "QPushButton:hover { background: #b91c1c; }");
    connect(m_formatBtn, &QPushButton::clicked, this, &StorageDevicePage::showFormatDialog);
    row->addWidget(m_formatBtn);

    m_mountBtn = new QPushButton("📂 挂载");
    m_mountBtn->setVisible(false);
    m_mountBtn->setToolTip("挂载此分区到指定目录");
    connect(m_mountBtn, &QPushButton::clicked, this, &StorageDevicePage::showMountDialog);
    row->addWidget(m_mountBtn);

    m_smartBtn = new QPushButton("🛡 S.M.A.R.T");
    m_smartBtn->setVisible(false);
    m_smartBtn->setToolTip("查看硬盘健康状态");
    connect(m_smartBtn, &QPushButton::clicked, this, &StorageDevicePage::showSmart);
    row->addWidget(m_smartBtn);

    m_hideLoopsCheck = new QCheckBox("隐藏 loop 设备");
    m_hideLoopsCheck->setChecked(true);
    m_hideLoopsCheck->setToolTip(
        "过滤 lsblk 中的 loop 设备（ISO、Snap、AppImage 等镜像挂载），"
        "保留真实磁盘、分区、LVM、RAID 等块设备。");
    connect(m_hideLoopsCheck, &QCheckBox::toggled,
            this, [this](bool) { refresh(); });
    row->addWidget(m_hideLoopsCheck);

    m_refreshBtn = new QPushButton("刷新");
    connect(m_refreshBtn, &QPushButton::clicked, this, &StorageDevicePage::refresh);
    row->addWidget(m_refreshBtn);
    layout->addLayout(row);

    refresh();
}

StorageDevicePage::~StorageDevicePage()
{
    // 确保清理后台运行的格式化对话框
    if (m_formatDlg) {
        m_formatDlg->close();
        m_formatDlg->deleteLater();
        m_formatDlg = nullptr;
    }
}

void StorageDevicePage::runCmd(const QString &cmd, const QStringList &args,
                               std::function<void(const QString &)> cb)
{
    auto *p = new QProcess(this);
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [p, cb](int, QProcess::ExitStatus) {
                cb(QString::fromUtf8(p->readAllStandardOutput()).trimmed());
                p->deleteLater();
            });
    p->start(cmd, args);
}

static int countAllItems(QTreeWidgetItem *root)
{
    int n = 0;
    for (int i = 0; i < root->childCount(); ++i) {
        auto *child = root->child(i);
        n += 1 + countAllItems(child);
    }
    return n;
}

// ── 递归建树 ──
QTreeWidgetItem *StorageDevicePage::addDevice(
    QTreeWidgetItem *parent,
    const QString &name, const QString &size,
    const QString &type, const QString &fstype,
    const QString &mount)
{
    auto *item = parent
        ? new QTreeWidgetItem(parent)
        : new QTreeWidgetItem(m_tree);

    item->setText(0, name);
    item->setText(1, size);
    item->setText(2, type);
    item->setText(3, fstype.isEmpty() ? "" : fstype);
    item->setText(4, mount.isEmpty() ? "" : mount);

    // 存储原始数据
    item->setData(0, RoleType,   type);
    item->setData(0, RoleName,   name);
    item->setData(0, RoleFsType, fstype);
    item->setData(0, RoleMount,  mount);

    // 状态（由外层 buildTree 通过 fstab 对比填充）
    item->setText(5, "⋯");

    // 磁盘节点加粗
    if (type == "disk") {
        QFont f = item->font(0);
        f.setBold(true);
        for (int c = 0; c < kColCount; ++c)
            item->setFont(c, f);
    }

    return item;
}

// ── 从 lsblk JSON 中递归收集 UUID → 设备名映射 ──
static QMap<QString, QString> collectUuidMap(const QJsonArray &arr)
{
    QMap<QString, QString> map;
    for (const auto &val : arr) {
        auto obj = val.toObject();
        QString name = obj.value("name").toString();
        auto uuid = obj.value("uuid");
        if (!uuid.isNull() && !uuid.toString().isEmpty())
            map[uuid.toString()] = name;

        auto children = obj.value("children").toArray();
        if (!children.isEmpty()) {
            auto childMap = collectUuidMap(children);
            for (auto it = childMap.begin(); it != childMap.end(); ++it)
                map[it.key()] = it.value();
        }
    }
    return map;
}

// FstabEntry 结构体在 storagedevicepage.h 里（collectMounts 的签名要用）。

// ── 解析 /etc/fstab，用 lsblk 的 UUID 映射把 UUID= / PARTUUID= 还原成设备路径 ──
static QList<FstabEntry> parseFstabEntries(const QMap<QString, QString> &uuidToName)
{
    QList<FstabEntry> entries;

    QFile fstab("/etc/fstab");
    if (!fstab.open(QIODevice::ReadOnly | QIODevice::Text))
        return entries;

    QTextStream in(&fstab);
    while (!in.atEnd()) {
        QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;

        auto parts = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        if (parts.size() < 4) continue;

        QString fsSpec     = parts[0];
        QString mountPoint = parts[1];

        if (mountPoint == "swap" || mountPoint == "none") continue;

        QString opts = parts[3];
        const bool autoMount = !opts.contains("noauto", Qt::CaseInsensitive);

        QString devName;
        if (fsSpec.startsWith("UUID=")) {
            devName = uuidToName.value(fsSpec.mid(5));
        } else if (fsSpec.startsWith("PARTUUID=")) {
            devName = uuidToName.value(fsSpec.mid(9));
        } else if (fsSpec.startsWith("LABEL=")) {
            devName = uuidToName.value(fsSpec.mid(6));
        } else if (fsSpec.startsWith("/dev/")) {
            devName = fsSpec.mid(5);   // 去掉 "/dev/"
        }

        if (devName.isEmpty()) continue;

        FstabEntry e;
        e.devPath   = "/dev/" + devName;
        e.spec      = fsSpec;
        e.target    = mountPoint;
        e.fstype    = parts.size() > 2 ? parts[2] : QString();
        e.opts      = opts;
        e.autoMount = autoMount;
        entries.append(e);
    }

    fstab.close();
    return entries;
}

void StorageDevicePage::buildTree(const QString &json)
{
    const bool hideLoops = m_hideLoopsCheck && m_hideLoopsCheck->isChecked();

    // 记住当前选中的设备，刷新后尽量恢复
    QString selectedName;
    if (auto *current = m_tree->currentItem())
        selectedName = current->data(0, RoleName).toString();

    m_tree->clear();

    QJsonParseError err;
    auto doc = QJsonDocument::fromJson(json.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) {
        m_status->setText("解析失败");
        return;
    }

    auto devices = doc.object().value("blockdevices").toArray();

    // 第一步：从 lsblk JSON 中构建 UUID → 设备名映射
    auto uuidMap = collectUuidMap(devices);

    // 第二步：用这个映射解析 fstab，得到需要挂载的设备路径集合
    const auto fstabEntries = parseFstabEntries(uuidMap);
    m_fstabDevices.clear();
    for (const auto &e : fstabEntries) {
        if (e.autoMount && !e.devPath.isEmpty())
            m_fstabDevices.insert(e.devPath);
    }

    // 挂载实况：挂给谁、rw/ro、权限位、还剩多少空间。同步读，量很小。
    m_mounts = collectMounts(fstabEntries);

    // 第三步：递归解析设备树并设置状态
    int hiddenLoops = 0;
    int mountedVisible = 0;   // 树上真实显示出来的「已挂载」行数
    std::function<void(const QJsonArray &, QTreeWidgetItem *)> parseDevices;
    parseDevices = [this, &parseDevices, hideLoops, &hiddenLoops, &mountedVisible](
        const QJsonArray &arr, QTreeWidgetItem *parent) {
        for (const auto &val : arr) {
            auto obj = val.toObject();
            QString name   = obj.value("name").toString();
            QString size   = obj.value("size").toString();
            QString type   = obj.value("type").toString();
            auto fstype    = obj.value("fstype");
            auto mount     = obj.value("mountpoint");

            // loop 设备通常是 ISO / Snap / AppImage 等镜像挂载，
            // 过滤时连同其子分区一起跳过。
            if (hideLoops && type == "loop") {
                ++hiddenLoops;
                continue;
            }

            QString mnt = mount.isNull() ? "" : mount.toString();
            auto *item = addDevice(parent,
                name, size, type,
                fstype.isNull() ? "" : fstype.toString(),
                mnt);

            // 设置状态：对比 fstab 与实际挂载
            QString devPath = "/dev/" + name;
            bool inFstab = m_fstabDevices.contains(devPath);
            if (inFstab) {
                if (mnt.isEmpty()) {
                    item->setText(kColState, "🔴 未就绪");
                    item->setForeground(kColState, QColor("#dc2626"));
                } else {
                    item->setText(kColState, "🟢 就绪");
                    item->setForeground(kColState, QColor("#16a34a"));
                }
            } else if (type == "part" && !fstype.isNull() && !fstype.toString().isEmpty()) {
                // 有文件系统的分区但不在 fstab 中
                item->setText(kColState, "— 未配置");
                item->setForeground(kColState, QColor("#9ca3af"));
            } else if (type == "disk") {
                item->setText(kColState, "");
            } else {
                item->setText(kColState, "—");
                item->setForeground(kColState, QColor("#9ca3af"));
            }

            auto uuidVal  = obj.value("uuid");
            auto labelVal = obj.value("label");
            item->setData(0, RoleUuid,
                          uuidVal.isNull() ? QString() : uuidVal.toString());
            item->setData(0, RoleLabel,
                          labelVal.isNull() ? QString() : labelVal.toString());

            // 挂载实况（挂给谁 / 权限 / 容量），没有挂载就是空
            if (findMount(item)) ++mountedVisible;
            fillMountColumns(item);

            auto children = obj.value("children").toArray();
            if (!children.isEmpty()) {
                parseDevices(children, item);
                item->setExpanded(true);
            }
        }
    };

    parseDevices(devices, nullptr);

    // 恢复选中项；找不到时选中第一个可见设备，避免按钮状态丢失
    QTreeWidgetItem *restoreItem = nullptr;
    std::function<QTreeWidgetItem *(QTreeWidgetItem *)> findByName;
    findByName = [&findByName, &selectedName](QTreeWidgetItem *root) -> QTreeWidgetItem * {
        if (root->data(0, RoleName).toString() == selectedName)
            return root;
        for (int i = 0; i < root->childCount(); ++i) {
            if (auto *found = findByName(root->child(i)))
                return found;
        }
        return nullptr;
    };

    if (!selectedName.isEmpty())
        restoreItem = findByName(m_tree->invisibleRootItem());

    if (!restoreItem && m_tree->topLevelItemCount() > 0)
        restoreItem = m_tree->topLevelItem(0);

    if (restoreItem) {
        auto *parent = restoreItem->parent();
        while (parent) {
            parent->setExpanded(true);
            parent = parent->parent();
        }
        m_tree->setCurrentItem(restoreItem);
    }

    for (int c = 0; c <= kColUse; ++c)
        m_tree->resizeColumnToContents(c);
    // lsblk 里挂载点常是 /vol1 这种短串，自适应后窄到放不下路径中段
    m_tree->setColumnWidth(kColMount, qMax(180, m_tree->columnWidth(kColMount)));

    const int visibleCount = countAllItems(m_tree->invisibleRootItem());

    // 只数树上真实显示出来的行，和前面的「共 N 个块设备」同一口径。
    // 另外两个口径都错过：直接数 m_mounts 的键，一个挂载点的 2~3 个索引键
    // 会被各算一次（4 个挂载数成 12）；遍历 /proc/mounts 去重，又会把根分区、
    // /boot/efi 这些没显示在这张表里的系统挂载也算进来（4 说成 6）。
    QString stat = QString("共 %1 个块设备，%2 个已挂载")
                       .arg(visibleCount).arg(mountedVisible);
    if (hiddenLoops > 0)
        stat += QString("，已隐藏 %1 个 loop 设备").arg(hiddenLoops);
    m_status->setText(stat);
}

void StorageDevicePage::setFormatRunning(bool running)
{
    m_formatRunning = running;

    // 操作按钮禁用/启用（状态栏在 StoragePage，由信号驱动）
    m_formatBtn->setEnabled(!running);
    m_mountBtn->setEnabled(!running);
    m_smartBtn->setEnabled(!running);
    m_refreshBtn->setEnabled(!running);
    m_hideLoopsCheck->setEnabled(!running);
    m_tree->setEnabled(!running);

    m_status->setText(running
        ? "🔴 格式化任务后台运行中..."
        : "就绪");

    if (!running) {
        onSelectionChanged();
    }
}

void StorageDevicePage::onFormatProgress(int percent, const QString &status)
{
    // 直接透传给父页面
    emit formatProgress(percent, status);
}

void StorageDevicePage::refresh()
{
    m_smartBtn->setVisible(false);
    m_mountBtn->setVisible(false);
    m_formatBtn->setVisible(false);
    m_status->setText("正在检测块设备…");

    // LABEL 也要：挂载详情里的「卷标」一行靠它。用户在 fstab 里用
    // LABEL= 找盘时认的就是这个值
    runCmd("lsblk", {"-J", "-o", "NAME,SIZE,TYPE,FSTYPE,MOUNTPOINT,UUID,LABEL"},
           [this](const QString &out) {
        buildTree(out);
    });
}

void StorageDevicePage::onSelectionChanged()
{
    auto *item = m_tree->currentItem();
    if (!item || m_formatRunning) {
        m_smartBtn->setVisible(false);
        m_mountBtn->setVisible(false);
        m_formatBtn->setVisible(false);
        return;
    }

    QString type   = item->data(0, RoleType).toString();
    QString mount  = item->data(0, RoleMount).toString();
    QString fstype = item->data(0, RoleFsType).toString();

    // SMART: 仅 disk 类型
    m_smartBtn->setVisible(type == "disk");

    // 挂载按钮: 有文件系统、未挂载、且不是 disk 本身
    bool canMount = !fstype.isEmpty() && mount.isEmpty() && type != "disk";
    m_mountBtn->setVisible(canMount);

    // 格式化按钮: part 类型且有文件系统
    bool canFormat = type == "part" && !fstype.isEmpty();
    m_formatBtn->setVisible(canFormat);
}

void StorageDevicePage::showSmart()
{
    auto *item = m_tree->currentItem();
    if (!item) return;

    QString type = item->data(0, RoleType).toString();
    if (type != "disk") return;

    QString name = item->data(0, RoleName).toString();
    SmartDialog dlg(QString("/dev/%1").arg(name), this);
    dlg.exec();
}

void StorageDevicePage::showMountDialog()
{
    openMountDialog(m_tree->currentItem());
}

// 挂载对话框。item 由调用方给：底部按钮传当前选中行，右键菜单传被点的那一行。
void StorageDevicePage::openMountDialog(QTreeWidgetItem *item)
{
    if (!item) return;

    QString devName = item->data(0, RoleName).toString();
    QString fstype  = item->data(0, RoleFsType).toString();
    QString mount   = item->data(0, RoleMount).toString();
    QString type    = item->data(0, RoleType).toString();

    if (fstype.isEmpty() || !mount.isEmpty() || type == "disk")
        return;

    QString devPath = QString("/dev/%1").arg(devName);

    // ── 自定义弹窗：路径输入 + 浏览按钮 ──
    QDialog dlg(this);
    dlg.setWindowTitle("挂载分区");
    dlg.resize(520, 210);
    auto *dlgLayout = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout();

    auto *pathEdit = new QLineEdit(QString("/mnt/%1").arg(devName));
    pathEdit->setPlaceholderText("挂载点路径，如 /mnt/data");
    auto *browseBtn = new QPushButton("选择路径…");
    auto *pathRow = new QHBoxLayout();
    pathRow->addWidget(pathEdit, 1);
    pathRow->addWidget(browseBtn);
    QObject::connect(browseBtn, &QPushButton::clicked, [&]() {
        QString dir = QFileDialog::getExistingDirectory(&dlg, "选择挂载点",
            pathEdit->text().isEmpty() ? "/mnt" : pathEdit->text());
        if (!dir.isEmpty()) pathEdit->setText(dir);
    });
    form->addRow(QString("设备: %1 (%2)").arg(devPath, fstype), pathRow);

    auto *roCheck = new QCheckBox("只读挂载（ro）");
    roCheck->setToolTip("只读挂上，谁都写不进去。已挂载的盘要改读写，得先卸载再挂。");
    form->addRow("读写:", roCheck);

    // 「挂给谁」：vfat / exfat / ntfs 这些文件系统自己不带 Unix 属主，
    // 只能靠 mount 的 uid/gid/umask 现编一个出来，不填就是 root:root 077，
    // 普通用户看得见进不去——这是家用服务器最常见的坑。
    // ext4 / btrfs / xfs 的属主来自文件系统内部，传 uid= 会被 mount 直接拒，
    // 所以输入框只对前一类开放，别让用户填完再去猜 mount 的英文报错。
    const bool optsDrivePerms =
        fstype == "vfat" || fstype == "exfat" || fstype == "ntfs" ||
        fstype == "ntfs3" || fstype == "fuse" || fstype.startsWith("fuse.");

    auto *optsEdit = new QLineEdit();
    if (optsDrivePerms) {
        optsEdit->setPlaceholderText("uid=1000,gid=100,umask=022");
        optsEdit->setToolTip(
            QString("%1 没有 Unix 属主，挂载选项决定谁能读写。\n"
                    "uid / gid 指定属主，umask=022 表示目录 755 文件 644，"
                    "fmask / dmask 可分别控制文件和目录。").arg(fstype));
    } else {
        optsEdit->setEnabled(false);
        optsEdit->setPlaceholderText(
            QString("%1 的属主与权限存在文件系统里，不用 mount 指定").arg(fstype));
        optsEdit->setToolTip(
            QString("%1 的「挂给谁」由文件系统里的属主和权限位决定，\n"
                    "挂载后用 chown / chmod 改；mount 传 uid= 会报错。").arg(fstype));
    }
    form->addRow("挂载选项:", optsEdit);

    dlgLayout->addLayout(form);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    QObject::connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    dlgLayout->addWidget(btns);

    if (dlg.exec() != QDialog::Accepted) return;
    QString mnt = pathEdit->text().trimmed();
    if (mnt.isEmpty()) return;

    // ── 校验 ──
    if (!mnt.startsWith('/')) {
        QMessageBox::warning(this, "路径无效", "挂载点必须是绝对路径（以 / 开头）");
        return;
    }

    if (mnt == "/") {
        QMessageBox::warning(this, "路径无效", "不能挂载到根目录");
        return;
    }

    // 不能是已挂载的路径
    QFile mountsFile("/proc/mounts");
    if (mountsFile.open(QIODevice::ReadOnly)) {
        QString all = QString::fromUtf8(mountsFile.readAll());
        mountsFile.close();
        for (const auto &line : all.split('\n')) {
            auto parts = line.split(' ', Qt::SkipEmptyParts);
            if (parts.size() >= 2 && parts[1] == mnt) {
                QMessageBox::warning(this, "挂载点已占用",
                    QString("「%1」已被挂载").arg(mnt));
                return;
            }
        }
    }

    // ── 拼 -o 参数 ──
    QStringList opts;
    if (roCheck->isChecked()) opts << "ro";
    for (const auto &raw : optsEdit->text().split(',', Qt::SkipEmptyParts)) {
        const QString o = raw.trimmed();
        if (o.isEmpty()) continue;
        // mount 是 pkexec 直接 exec 的，不过 shell，选项里的分号、反引号只会
        // 原样进 mount 然后被它拒绝。挡在这里，比让用户读一行英文报错省事。
        if (o.contains(';') || o.contains('`') || o.contains('$') ||
            o.contains('\n') || o.startsWith('-')) {
            QMessageBox::warning(this, "挂载选项无效",
                QString("「%1」不是合法的挂载选项").arg(o));
            return;
        }
        opts << o;
    }

    // ── 创建目录（如果不存在）──
    QDir dir(mnt);
    if (!dir.exists()) {
        if (!dir.mkpath(".")) {
            QMessageBox::warning(this, "目录创建失败",
                QString("无法创建目录 %1\n请检查权限").arg(mnt));
            return;
        }
    } else {
        if (!dir.isEmpty()) {
            auto ret = QMessageBox::question(this, "目录非空",
                QString("「%1」目录非空，仍然挂载？").arg(mnt),
                QMessageBox::Yes | QMessageBox::No);
            if (ret != QMessageBox::Yes) return;
        }
    }

    // ── 执行挂载 ──
    QStringList args{"mount"};
    if (!opts.isEmpty()) args << "-o" << opts.join(',');
    args << devPath << mnt;

    auto *p = new QProcess(this);
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, p, devPath, mnt](int exitCode, QProcess::ExitStatus) {
        QString stderr = QString::fromUtf8(p->readAllStandardError()).trimmed();
        p->deleteLater();

        if (exitCode == 0) {
            QMessageBox::information(this, "挂载成功",
                QString("%1 → %2\n挂载成功！").arg(devPath, mnt));
            refresh();
            QProcess::startDetached("xdg-open", {mnt});
        } else {
            QMessageBox::warning(this, "挂载失败",
                QString("无法挂载 %1 到 %2:\n%3").arg(devPath, mnt, stderr));
        }
    });
    p->start("pkexec", args);
}

void StorageDevicePage::showFormatDialog()
{
    auto *item = m_tree->currentItem();
    if (!item) return;

    QString devName = item->data(0, RoleName).toString();
    QString fstype  = item->data(0, RoleFsType).toString();
    QString mount   = item->data(0, RoleMount).toString();
    QString type    = item->data(0, RoleType).toString();

    if (type != "part" || fstype.isEmpty()) return;

    QString devPath = QString("/dev/%1").arg(devName);
    bool isMounted = !mount.isEmpty();

    // 如果有旧的对话框在运行，提示
    if (m_formatDlg && m_formatDlg->isRunning()) {
        QMessageBox::information(this, "格式化进行中",
            "已有一个格式化任务正在运行，请等待完成。");
        return;
    }

    // 清理旧对话框
    if (m_formatDlg) {
        m_formatDlg->deleteLater();
        m_formatDlg = nullptr;
    }

    // 创建对话框（堆上，支持后台运行后不销毁）
    m_formatDlg = new FormatDialog(devPath, devName, fstype, mount, isMounted, this);
    m_formatDlg->setAttribute(Qt::WA_DeleteOnClose, false); // 我们自己管理

    connect(m_formatDlg, &FormatDialog::formatFinished,
            this, &StorageDevicePage::onFormatFinished);
    connect(m_formatDlg, &FormatDialog::formatProgress,
            this, &StorageDevicePage::onFormatProgress);
    // 进入后台运行 → 立即显示状态栏 + "恢复窗口"按钮
    connect(m_formatDlg, &FormatDialog::enteredBackground,
            this, [this]() {
        m_formatBackground = true;
        setFormatRunning(true);
    });

    // 对话框打开就禁用父页面操作按钮，防止用户误触
    setFormatRunning(true);

    // 模态运行
    m_formatDlg->exec();

    // 如果是后台运行模式，对话框被 hide() 导致 exec() 提前返回，
    // 此时任务仍在进行中，不要清理——由 onFormatFinished() 负责收尾。
    if (m_formatBackground) {
        return;
    }

    // 前台任务已结束（完成/失败/取消），清理
    setFormatRunning(false);
    m_formatDlg->deleteLater();
    m_formatDlg = nullptr;
    refresh();
}

void StorageDevicePage::onFormatFinished(bool success)
{
    m_formatRunning = false;
    setFormatRunning(false);
    // 透传给父页面（StoragePage 的状态栏）
    emit formatFinished(success);

    // 后台任务结束后清理对话框并刷新设备列表
    if (m_formatBackground) {
        m_formatBackground = false;
        if (m_formatDlg) {
            m_formatDlg->deleteLater();
            m_formatDlg = nullptr;
        }
        refresh();
    }
}

// ══════════════════════════════════════════════════════════════════
//  挂载实况
//
//  lsblk 只回答「挂在哪」，回答不了「挂给谁、能不能写、还剩多少」。
//  这几样从三个地方凑：/proc/mounts 的选项列（ro / uid / gid / umask）、
//  挂载点目录本身（属主与权限位，覆盖 ext4/btrfs 这类属主来自文件系统内部的情况）、
//  以及 statvfs（容量与剩余）。
// ══════════════════════════════════════════════════════════════════

// /proc/mounts 把挂载点里的特殊字符写成八进制转义：\040 空格、\011 tab、
// \012 换行、\134 反斜杠。不还原的话「/mnt/my disk」这类挂载点在表里对不上号。
static QString unescapeMount(const QString &raw)
{
    QString out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        if (raw[i] == QLatin1Char('\\') && i + 3 < raw.size()) {
            bool ok = false;
            const int code = raw.mid(i + 1, 3).toInt(&ok, 8);
            if (ok && code >= 1 && code <= 255) {
                out += QChar(code);
                i += 3;
                continue;
            }
        }
        out += raw[i];
    }
    return out;
}

// 设备名索引：/dev/mapper/vg-root 与 lsblk 的 NAME「vg-root」、
// /dev/sda1 与「sda1」，靠最后一段对上。
static QString nameKeyOf(const QString &devPath)
{
    return QStringLiteral("name:") + devPath.section('/', -1);
}

// 选项里是否显式出现了某个裸标记（"ro" 命中，"ro=1"、"readonly" 不算）
static bool hasOptFlag(const QString &opts, const QString &flag)
{
    for (const auto &raw : opts.split(',', Qt::SkipEmptyParts))
        if (raw.trimmed() == flag) return true;
    return false;
}

// 取 key=value 形式的选项值，没有这个 key 返回空串
static QString optValue(const QString &opts, const QString &key)
{
    const QString prefix = key + QLatin1Char('=');
    for (const auto &raw : opts.split(',', Qt::SkipEmptyParts)) {
        const QString o = raw.trimmed();
        if (o.startsWith(prefix)) return o.mid(prefix.size());
    }
    return QString();
}

static QString humanSize(qint64 bytes)
{
    if (bytes <= 0) return QStringLiteral("—");

    double v = double(bytes);
    const char *unit = "B";
    for (const char *u : {"K", "M", "G", "T", "P"}) {
        if (v < 1024.0) break;
        v /= 1024.0;
        unit = u;
    }

    // 和 lsblk 的 SIZE 列同一口味：大数不留小数，小数额外给一位
    QString num = v >= 100.0 ? QString::number(v, 'f', 0)
                             : QString::number(v, 'f', 1);
    if (num.endsWith(".0")) num.chop(2);
    return num + QString::fromLatin1(unit);
}

static QString canonPath(const QString &path)
{
    const QString c = QFileInfo(path).canonicalFilePath();
    // canonicalFilePath 对不存在的路径返回空串。/dev/openeuler-root 这种
    // 「lsblk 叫法」在 /dev 下并不是真存在的链接，原样回传才有比对的价值。
    return c.isEmpty() ? path : c;
}

QMap<QString, MountInfo>
StorageDevicePage::collectMounts(const QList<FstabEntry> &entries) const
{
    QMap<QString, MountInfo> map;

    // fstab 按设备路径建索引。noauto 的条目也要收：它不参与「就绪」判定，
    // 但详情页要写清楚「fstab 里其实有，只是标了 noauto」。
    QMap<QString, int> fstabIdx;
    for (int i = 0; i < entries.size(); ++i) {
        const QString &dev = entries[i].devPath;
        if (dev.isEmpty()) continue;
        fstabIdx.insert(dev, i);
        fstabIdx.insert(canonPath(dev), i);
        fstabIdx.insert(nameKeyOf(dev), i);
    }

    QFile mounts("/proc/mounts");
    if (!mounts.open(QIODevice::ReadOnly | QIODevice::Text))
        return map;   // 读不到就整块留空，设备树本身照旧

    // 整块读进来再切行，不用 QTextStream + atEnd()：/proc/mounts 的 st_size 是 0，
    // atEnd() 第一次就返回 true，循环一次都不进（实测解析出 0 条挂载）。
    // 同一个理由，上面 showMountDialog() 里那份 /proc/mounts 也是 readAll 的写法。
    const QStringList lines =
        QString::fromUtf8(mounts.readAll()).split('\n', Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const auto parts = line.split(' ', Qt::SkipEmptyParts);
        if (parts.size() < 6) continue;

        const QString source = unescapeMount(parts[0]);
        // 只认块设备来源：nfs / cifs / tmpfs 的第一列不是 /dev/…，跟 lsblk 的
        // 设备名永远配不上，收进来只会靠 nameKey 制造误匹配。
        if (!source.startsWith('/')) continue;

        MountInfo mi;
        mi.valid   = true;
        mi.source  = source;
        mi.target  = unescapeMount(parts[1]);
        mi.fstype  = parts[2];
        mi.options = parts[3];
        // 内核在这行后面用 " - " 分隔超级块的类型与选项，overlay / binder 之类才有
        if (parts.size() >= 7 && parts[4] == QLatin1String("-"))
            mi.options += QStringLiteral(" | 超级块: ") + parts.mid(6).join(' ');

        mi.readOnly = hasOptFlag(mi.options, QStringLiteral("ro"));

        // 「挂给谁」：vfat / ntfs 这类文件系统没有 Unix 属主，内核按 mount 的
        // uid/gid/umask 现编一个 inode 属主出来；ext4 / btrfs 则是文件系统里
        // 本来写的属主。两边都表现为挂载点目录的 stat 结果，读它就够了。
        const QFileInfo fi(mi.target);
        if (fi.exists()) {
            mi.owner = fi.owner();
            mi.group = fi.group();
            const QFile::Permissions p = fi.permissions();
            int bits = 0;
            if (p & QFile::ReadOwner)  bits |= 0400;
            if (p & QFile::WriteOwner) bits |= 0200;
            if (p & QFile::ExeOwner)   bits |= 0100;
            if (p & QFile::ReadGroup)  bits |= 0040;
            if (p & QFile::WriteGroup) bits |= 0020;
            if (p & QFile::ExeGroup)   bits |= 0010;
            if (p & QFile::ReadOther)  bits |= 0004;
            if (p & QFile::WriteOther) bits |= 0002;
            if (p & QFile::ExeOther)   bits |= 0001;
            mi.mode = QStringLiteral("0%1").arg(bits, 3, 8, QChar('0'));
        } else {
            mi.owner = QStringLiteral("—");
            mi.group = QString();
            mi.mode  = QStringLiteral("—");
        }

        struct statvfs st;
        if (statvfs(mi.target.toUtf8().constData(), &st) == 0 && st.f_blocks > 0) {
            const qint64 fr = qint64(st.f_frsize ? st.f_frsize : st.f_bsize);
            mi.total = qint64(st.f_blocks) * fr;
            mi.used  = qint64(st.f_blocks - st.f_bfree) * fr;
            mi.avail = qint64(st.f_bavail) * fr;
        }

        const int idx = [&fstabIdx, &source]() {
            for (const QString &k : {source, canonPath(source), nameKeyOf(source)}) {
                auto it = fstabIdx.constFind(k);
                if (it != fstabIdx.constEnd()) return it.value();
            }
            return -1;
        }();
        if (idx >= 0) {
            mi.inFstab   = true;
            mi.fsSpec    = entries[idx].spec;
            mi.fstabOpts = entries[idx].opts;
        }

        // 同一设备可能有多个挂载点（bind、多路径）。第一个当主记录，其余记下来
        // 提示用户，卸载时一并说明，免得卸了「另一个」还以为卸干净了。
        const QStringList keys{source, canonPath(source), nameKeyOf(source)};
        for (const QString &k : keys) {
            if (k.isEmpty()) continue;
            auto it = map.find(k);
            if (it == map.end()) {
                map.insert(k, mi);
            } else if (it->target != mi.target &&
                       !it->otherTargets.contains(mi.target)) {
                it->otherTargets << mi.target;
            }
        }
    }

    mounts.close();
    return map;
}

const MountInfo *StorageDevicePage::findMount(QTreeWidgetItem *item) const
{
    if (!item) return nullptr;

    const QString name = item->data(0, RoleName).toString();
    if (name.isEmpty()) return nullptr;

    const QStringList keys{QStringLiteral("/dev/") + name,
                           canonPath(QStringLiteral("/dev/") + name),
                           nameKeyOf(QStringLiteral("/dev/") + name)};
    for (const QString &k : keys) {
        auto it = m_mounts.constFind(k);
        if (it != m_mounts.constEnd() && it->valid)
            return &it.value();
    }
    return nullptr;
}

// 详情页和悬浮提示共用同一份行，免得两处说法对不上
static QList<QPair<QString, QString>>
mountDetailRows(QTreeWidgetItem *item, const MountInfo &mi)
{
    QList<QPair<QString, QString>> rows;
    const QString devPath = QStringLiteral("/dev/")
                          + item->data(0, RoleName).toString();

    rows.append({QStringLiteral("设备"), devPath});

    const QString uuid  = item->data(0, RoleUuid).toString();
    const QString label = item->data(0, RoleLabel).toString();
    if (!uuid.isEmpty())
        rows.append({QStringLiteral("UUID"), uuid});
    if (!label.isEmpty())
        rows.append({QStringLiteral("卷标"), label});

    const QString fstype = item->data(0, RoleFsType).toString();
    rows.append({QStringLiteral("文件系统"), fstype.isEmpty() ? QStringLiteral("无（未格式化）") : fstype});

    if (!mi.valid || mi.target.isEmpty()) {
        rows.append({QStringLiteral("挂载状态"), QStringLiteral("未挂载")});
        rows.append({QStringLiteral("/etc/fstab"),
                     mi.inFstab ? QStringLiteral("有记录") : QStringLiteral("无记录")});
        return rows;
    }

    rows.append({QStringLiteral("挂载点"), mi.target});
    rows.append({QStringLiteral("读写"),
                 mi.readOnly ? QStringLiteral("只读（ro）") : QStringLiteral("读写（rw）")});
    rows.append({QStringLiteral("挂给谁"),
                 mi.owner + (mi.group.isEmpty() ? QString() : QStringLiteral(":") + mi.group)});
    rows.append({QStringLiteral("目录权限"), mi.mode});
    rows.append({QStringLiteral("挂载选项"), mi.options});

    if (mi.inFstab) {
        rows.append({QStringLiteral("fstab 条目"),
                     QStringLiteral("%1  %2  %3  %4")
                         .arg(mi.fsSpec, mi.target, mi.fstype, mi.fstabOpts)});
        // 只报真正会在意的那种不一致。内核自己加上的 seclabel / nosuid /
        // relatime 也算进「实际选项」，逐字比对的结果是每一行都「有差异」，
        // 那一行就变成噪音了。
        QString diff;
        const bool fstabRo = hasOptFlag(mi.fstabOpts, QStringLiteral("ro"));
        if (mi.readOnly && !fstabRo)
            diff = QStringLiteral("现在是只读，fstab 里没写 ro —— "
                                  "要么被 mount -o remount,ro 过，"
                                  "要么文件系统出错被内核转成了只读");
        else if (!mi.readOnly && fstabRo)
            diff = QStringLiteral("fstab 写的是只读，实际挂成了读写");

        for (const QString &k : {"uid", "gid", "umask", "fmask", "dmask"}) {
            const QString want = optValue(mi.fstabOpts, k);
            const QString got  = optValue(mi.options, k);
            if (!want.isEmpty() && want != got) {
                if (!diff.isEmpty()) diff += QStringLiteral("\n");
                diff += QStringLiteral("%1：fstab 期望 %2，实际 %3")
                            .arg(k, want, got.isEmpty() ? QStringLiteral("没生效") : got);
            }
        }
        if (!diff.isEmpty()) rows.append({QStringLiteral("选项差异"), diff});
    } else {
        rows.append({QStringLiteral("/etc/fstab"),
                     QStringLiteral("无记录 —— 手动挂载，重启后不会自动挂上")});
    }

    if (mi.total > 0) {
        const int pct = int(double(mi.used) / double(mi.total) * 100.0);
        rows.append({QStringLiteral("容量"),
                     QStringLiteral("%1 / %2（已用 %3%，可用 %4）")
                         .arg(humanSize(mi.used), humanSize(mi.total))
                         .arg(pct).arg(humanSize(mi.avail))});
    }

    if (!mi.otherTargets.isEmpty())
        rows.append({QStringLiteral("还挂在"), mi.otherTargets.join(QStringLiteral(", "))});

    return rows;
}

void StorageDevicePage::applyMountTooltip(QTreeWidgetItem *item) const
{
    const MountInfo *p = findMount(item);
    if (!p) { item->setToolTip(kColDev, QString()); return; }

    const MountInfo mi = *p;
    QString html = QStringLiteral("<div style='font-size:12px;'>");
    for (const auto &kv : mountDetailRows(item, mi)) {
        html += QStringLiteral("<b>%1</b>&nbsp;&nbsp;%2<br/>")
                    .arg(kv.first.toHtmlEscaped(), kv.second.toHtmlEscaped());
    }
    html += QStringLiteral("</div>");
    item->setToolTip(kColDev, html);
}

void StorageDevicePage::fillMountColumns(QTreeWidgetItem *item) const
{
    const MountInfo *p = findMount(item);
    if (!p) {
        for (int c = kColRW; c <= kColUse; ++c)
            item->setText(c, QString());
        item->setToolTip(kColDev, QString());
        return;
    }

    const MountInfo mi = *p;

    // lsblk 的 MOUNTPOINT 认不出 by-uuid / mapper 挂载的情况，用挂载表补上，
    // 否则会出现「状态列说就绪、挂载点空着」的自相矛盾。
    if (item->text(kColMount).isEmpty() && !mi.target.isEmpty())
        item->setText(kColMount, mi.target);

    item->setText(kColRW, mi.readOnly ? QStringLiteral("只读") : QStringLiteral("读写"));
    item->setForeground(kColRW, QColor(mi.readOnly ? "#d97706" : "#16a34a"));

    QString who = mi.owner;
    if (!mi.group.isEmpty()) who += QStringLiteral(":") + mi.group;
    item->setText(kColOwner, who);
    item->setText(kColMode, mi.mode);

    if (mi.total > 0) {
        const int pct = int(double(mi.used) / double(mi.total) * 100.0);
        item->setText(kColUse, QStringLiteral("%1 / %2（%3%）")
                                  .arg(humanSize(mi.used), humanSize(mi.total))
                                  .arg(pct));
        if (pct >= 90)
            item->setForeground(kColUse, QColor("#dc2626"));
    } else {
        item->setText(kColUse, QStringLiteral("—"));
    }

    applyMountTooltip(item);
}

// ══════════════════════════════════════════════════════════════════
//  右键菜单与挂载动作
// ══════════════════════════════════════════════════════════════════

void StorageDevicePage::onItemDoubleClicked(QTreeWidgetItem *item, int)
{
    if (item) showMountDetail(item);
}

void StorageDevicePage::onTreeContextMenu(const QPoint &pos)
{
    auto *item = m_tree->itemAt(pos);

    // 右键也选中该行：底部按钮和状态行跟着走，不会出现「菜单点挂载、
    // 挂的却是上一条选中」的错位。
    if (item) m_tree->setCurrentItem(item);

    QMenu menu(this);

    QString devName, devPath, fstype, mount, type;
    QAction *mountAct   = nullptr;
    QAction *unmountAct = nullptr;
    QAction *openAct    = nullptr;
    QAction *ownerAct   = nullptr;
    QAction *detailAct  = nullptr;
    QAction *copyDevAct = nullptr;
    QAction *copyMntAct = nullptr;

    if (item) {
        devName = item->data(0, RoleName).toString();
        devPath = QStringLiteral("/dev/") + devName;
        fstype  = item->data(0, RoleFsType).toString();
        mount   = item->data(0, RoleMount).toString();
        type    = item->data(0, RoleType).toString();

        const MountInfo *mp = findMount(item);
        MountInfo mi;
        if (mp) mi = *mp;
        const bool mounted  = !mount.isEmpty() || !mi.target.isEmpty();
        const bool canMount = !fstype.isEmpty() && mount.isEmpty() && type != "disk";

        mountAct = menu.addAction(QStringLiteral("📂  挂载到…"));
        mountAct->setEnabled(canMount);
        if (!canMount)
            mountAct->setToolTip(type == "disk"
                ? QStringLiteral("整块磁盘不能直接挂载，请选它下面的分区")
                : (fstype.isEmpty()
                    ? QStringLiteral("没有文件系统，先格式化")
                    : QStringLiteral("已经挂载，先卸载才能换挂载点")));

        unmountAct = menu.addAction(QStringLiteral("⏏️  卸载"));
        unmountAct->setEnabled(mounted);

        openAct = menu.addAction(QStringLiteral("📁  在文件管理器中打开"));
        openAct->setEnabled(mounted);

        menu.addSeparator();
        ownerAct = menu.addAction(QStringLiteral("👤  改属主…"));
        ownerAct->setEnabled(mounted);
        ownerAct->setToolTip(QStringLiteral(
            "换这块盘挂给哪个用户。NTFS / exFAT / FAT 是卸载后带新的 uid 重挂；\n"
            "ext4 / XFS / btrfs 属主在文件系统里，走 chown。"));

        detailAct = menu.addAction(QStringLiteral("ℹ️  挂载详情…"));

        menu.addSeparator();
        copyDevAct  = menu.addAction(QStringLiteral("📋  复制设备路径"));
        copyMntAct  = menu.addAction(QStringLiteral("📋  复制挂载点"));
        copyMntAct->setEnabled(mounted);

        menu.addSeparator();
    }

    QAction *refreshAct = menu.addAction(QStringLiteral("🔄  刷新设备列表"));

    QAction *chosen = menu.exec(m_tree->viewport()->mapToGlobal(pos));
    if (!chosen) return;

    if (chosen == refreshAct) { refresh(); return; }
    if (!item) return;

    // 上面的 exec() 跑的是嵌套事件循环，期间后台格式化可能正好结束并 refresh()，
    // 整棵树已经被重建，item 早就是悬垂指针。按设备名重新找一次。
    QTreeWidgetItem *target = item;
    const auto found = m_tree->findItems(devName, Qt::MatchExactly, kColDev);
    if (!found.isEmpty()) target = found.first();

    if (!target) {
        m_status->setText(QStringLiteral("设备列表已刷新，请重新选择"));
        return;
    }

    if (chosen == mountAct)              openMountDialog(target);
    else if (chosen == unmountAct)       unmountDevice(target);
    else if (chosen == detailAct)        showMountDetail(target);
    else if (chosen == ownerAct)         changeMountOwner(target);
    else if (chosen == openAct) {
        const MountInfo *mp = findMount(target);
        const QString mnt = mp && !mp->target.isEmpty()
                          ? mp->target : target->text(kColMount);
        if (!mnt.isEmpty()) QProcess::startDetached("xdg-open", {mnt});
    } else if (chosen == copyDevAct) {
        QApplication::clipboard()->setText(devPath);
        m_status->setText(QStringLiteral("已复制 %1").arg(devPath));
    } else if (chosen == copyMntAct) {
        const MountInfo *mp = findMount(target);
        const QString mnt = mp && !mp->target.isEmpty()
                          ? mp->target : target->text(kColMount);
        QApplication::clipboard()->setText(mnt);
        m_status->setText(QStringLiteral("已复制 %1").arg(mnt));
    }
}

void StorageDevicePage::unmountDevice(QTreeWidgetItem *item)
{
    if (!item) return;

    const MountInfo *mp = findMount(item);
    const QString devName = item->data(0, RoleName).toString();
    const QString devPath = QStringLiteral("/dev/") + devName;
    QString mnt = mp && !mp->target.isEmpty() ? mp->target : item->text(kColMount);
    if (mnt.isEmpty()) return;

    if (mnt == QLatin1String("/")) {
        QMessageBox::warning(this, QStringLiteral("拒绝操作"),
                             QStringLiteral("不能卸载根目录 /"));
        return;
    }
    if (mnt == QLatin1String("/boot") || mnt == QLatin1String("/boot/efi")) {
        QMessageBox::warning(this, QStringLiteral("拒绝操作"),
            QStringLiteral("「%1」是引导分区，卸掉下次就开不了机了。").arg(mnt));
        return;
    }

    QString question = QStringLiteral("%1 → %2\n\n确定卸载？").arg(devPath, mnt);
    if (mp && mp->readOnly)
        question += QStringLiteral("\n（当前是只读挂载）");
    if (mp && !mp->otherTargets.isEmpty())
        question += QStringLiteral("\n注意：同一设备还挂在 %1，这一次只卸 %2。")
                        .arg(mp->otherTargets.join(QStringLiteral(", ")), mnt);

    auto ret = QMessageBox::question(this, QStringLiteral("确认卸载"), question,
                                     QMessageBox::Yes | QMessageBox::No);
    if (ret != QMessageBox::Yes) return;

    m_status->setText(QStringLiteral("正在卸载 %1…").arg(mnt));

    auto *p = new QProcess(this);
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, p, devPath, mnt](int exitCode, QProcess::ExitStatus) {
        const QString err = QString::fromUtf8(p->readAllStandardError()).trimmed();
        p->deleteLater();

        if (exitCode == 0) {
            m_status->setText(QStringLiteral("✅ %1 已卸载").arg(mnt));
            refresh();
        } else {
            m_status->setText(QStringLiteral("❌ 卸载 %1 失败").arg(mnt));
            QMessageBox::warning(this, QStringLiteral("卸载失败"),
                QStringLiteral("无法卸载 %1（%2）:\n%3")
                    .arg(devPath, mnt, err.isEmpty()
                        ? QStringLiteral("没有错误输出；设备可能正被进程占用")
                        : err));
        }
    });
    p->start("pkexec", {"umount", mnt});
}

void StorageDevicePage::showMountDetail(QTreeWidgetItem *item)
{
    if (!item) return;

    const MountInfo *mp = findMount(item);
    MountInfo mi;
    if (mp) mi = *mp;

    const auto rows = mountDetailRows(item, mi);

    QDialog dlg(this);
    dlg.setWindowTitle(mi.valid ? QStringLiteral("挂载详情")
                                : QStringLiteral("设备详情"));
    dlg.resize(560, 380);

    auto *lay = new QVBoxLayout(&dlg);

    auto *title = new QLabel(QStringLiteral("<b>%1</b>")
        .arg((mi.valid && !mi.target.isEmpty())
             ? QStringLiteral("%1 → %2").arg(QStringLiteral("/dev/")
                   + item->data(0, RoleName).toString(), mi.target)
             : QStringLiteral("/dev/%1（未挂载）").arg(item->data(0, RoleName).toString())));
    title->setTextFormat(Qt::RichText);
    lay->addWidget(title);

    auto *form = new QFormLayout();
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    for (const auto &kv : rows) {
        auto *val = new QLabel(kv.second);
        val->setTextInteractionFlags(Qt::TextSelectableByMouse);
        val->setWordWrap(true);
        form->addRow(kv.first + QStringLiteral(":"), val);
    }
    lay->addLayout(form);
    lay->addStretch();

    auto *btns = new QDialogButtonBox();
    auto *copyAll = btns->addButton(QStringLiteral("复制全部"),
                                    QDialogButtonBox::ActionRole);
    btns->addButton(QDialogButtonBox::Close);
    QObject::connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(copyAll, &QPushButton::clicked, [&]() {
        QString plain;
        for (const auto &kv : rows)
            plain += QStringLiteral("%1: %2\n").arg(kv.first, kv.second);
        QApplication::clipboard()->setText(plain);
    });
    lay->addWidget(btns);

    dlg.exec();
}

// ══════════════════════════════════════════════════════════════════
//  改属主（换到别的用户）
//
//  「改成别的用户挂载」在 Linux 上有两条完全不同的路，走哪条由文件系统决定，
//  不是用户能选的：
//
//    · vfat / exfat / ntfs / ntfs3 / udf / fuse.* —— 这类文件系统里没有 Unix
//      属主这回事，inode 的属主是 mount 时按 uid= / gid= / umask= 现编出来的。
//      只能卸载后用新选项重挂。
//    · ext4 / xfs / btrfs … —— 属主写在文件系统里，mount 传 uid= 会被拒
//      （xfs、btrfs 连这个选项都没有）。要改就 chown 挂载点根目录，
//      改动落盘、持久生效，但和「挂载」这件事无关了。
//
//  所以这里把两条路都实现，按 fstype 自动挑，并且在对话框里把将要执行的命令
//  原样写出来 —— 隐藏「到底动了什么」的界面不该有。
// ══════════════════════════════════════════════════════════════════

// 选项里有 uid= 这类属主开关、能靠重挂换用户的文件系统
static bool fsSupportsOwnerOptions(const QString &fstype)
{
    if (fstype == QLatin1String("vfat") || fstype == QLatin1String("msdos") ||
        fstype == QLatin1String("exfat") || fstype == QLatin1String("ntfs")  ||
        fstype == QLatin1String("ntfs3") || fstype == QLatin1String("udf"))
        return true;
    return fstype.startsWith(QLatin1String("fuse."));
}

// 把 0755 这种权限位换算成 mount 的 umask
static QString umaskForMode(const QString &mode)
{
    bool ok = false;
    const int bits = mode.toInt(&ok, 8);
    if (!ok) return QString();
    return QStringLiteral("%1").arg(0777 & ~bits, 4, 8, QChar('0'));
}

// 从挂载选项里去掉所有和属主 / 权限有关的项，剩下的原样保留
// （重挂时要带着 noatime、nodiratime 这些，不能因为改个属主把它们丢了）
static QStringList stripOwnerOptions(const QString &options)
{
    static const QStringList owned{
        QStringLiteral("uid"), QStringLiteral("gid"), QStringLiteral("umask"),
        QStringLiteral("fmask"), QStringLiteral("dmask"), QStringLiteral("mode"),
        QStringLiteral("owner"), QStringLiteral("group")};

    QStringList kept;
    for (const auto &raw : options.split(',', Qt::SkipEmptyParts)) {
        const QString o = raw.trimmed();
        if (o.isEmpty()) continue;
        const QString key = o.section('=', 0, 0);
        if (owned.contains(key)) continue;
        kept << o;
    }
    return kept;
}

namespace MountOwner {

Plan buildPlan(const QString &fstype, const QString &device, const QString &target,
               const QString &currentOptions, const QString &who, quint32 uid,
               const QString &grp, quint32 gid, const QString &mode, bool recursive)
{
    Plan p;

    if (target.isEmpty() || device.isEmpty()) {
        p.error = QStringLiteral("这个设备没有挂载，没有属主可改。");
        return p;
    }
    if (target == QLatin1String("/")) {
        p.error = QStringLiteral("根目录不能改属主，改了系统就起不来了。");
        return p;
    }
    if (who.isEmpty()) {
        p.error = QStringLiteral("得指定一个用户。");
        return p;
    }

    // chown 的参数用组名，用户在预览里看到的就是一行读得懂的东西；
    // 组名解析不出来（手输了个 gid）才退回数字。
    const QString ownerFull = QStringLiteral("%1:%2")
                                  .arg(who, grp.isEmpty() ? QString::number(gid) : grp);

    if (fsSupportsOwnerOptions(fstype)) {
        // ── 路线一：卸载后用新的 uid / gid / umask 重挂 ──
        p.method = QStringLiteral("remount");

        QStringList opts = stripOwnerOptions(currentOptions);
        opts << QStringLiteral("uid=%1").arg(uid)
             << QStringLiteral("gid=%1").arg(gid);   // 这里只认数字，组名会被拒
        if (!mode.isEmpty()) {
            const QString umask = umaskForMode(mode);
            if (!umask.isEmpty()) {
                opts << QStringLiteral("umask=%1").arg(umask);
                // 目录和文件的权限不一样：umask 只给一个值的话，
                // 文件会跟着带上可执行位，所以再单独压掉文件的执行位
                opts << QStringLiteral("fmask=%1")
                            .arg(QStringLiteral("%1")
                                     .arg(umask.toInt(nullptr, 8) | 0111, 4, 8, QChar('0')));
            }
        }

        const QString joined = opts.join(',');
        p.steps = {{"umount", target}, {"mount", "-o", joined, device, target}};
        // 卸载成功但挂载失败 → 盘就掉在半空了。用原来的选项挂回去。
        p.rollback = {"mount", "-o", currentOptions, device, target};
        p.summary = QStringLiteral("卸载后用新选项重新挂载：\n"
                                   "  pkexec umount %1\n"
                                   "  pkexec mount -o %2 %3 %1\n"
                                   "注意：这类文件系统的属主只存在于挂载选项里，"
                                   "重启后按 /etc/fstab 写的选项来，不会记住这次改动。")
                        .arg(target, joined, device);
        p.valid = true;
        return p;
    }

    // ── 路线二：属主在文件系统里，直接 chown 挂载点根目录 ──
    p.method = QStringLiteral("chown");
    QStringList chown{"chown"};
    if (recursive) chown << QStringLiteral("-R");
    chown << ownerFull << target;
    p.steps = {chown};

    if (!mode.isEmpty())
        p.steps.append({QStringLiteral("chmod"),
                        recursive ? QStringLiteral("-R") : QString(),
                        mode, target});
    // chmod 只在明确指定了权限位时才加，空的参数会让 chmod 报错
    for (auto &argv : p.steps)
        argv.removeAll(QString());

    p.summary = QStringLiteral("属主写在文件系统里，改动直接落盘、重启也还在：\n  %1")
                    .arg(
                        [&]() {
                            QString s;
                            for (const auto &argv : p.steps)
                                s += QStringLiteral("\n  pkexec %1").arg(argv.join(' '));
                            return s.trimmed();
                        }());
    if (recursive)
        p.summary += QStringLiteral("\n递归会改盘上所有文件的属主，文件多要等一会儿。");
    p.valid = true;
    return p;
}

} // namespace MountOwner

// 本地账号（/etc/passwd）。用 getent 也行，但那是异步的 —— 对话框一打开
// 就得有内容，读文件是同步的，代价只是 LDAP / SSSD 的账号列不出来，
// 所以输入框做成可编辑的，直接敲名字或 uid 都认。
static QList<Account> loadAccounts()
{
    QList<Account> out;
    QFile f(QStringLiteral("/etc/passwd"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;

    for (const auto &line : QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts)) {
        const auto parts = line.split(':', Qt::KeepEmptyParts);
        if (parts.size() < 4) continue;
        Account a;
        a.name = parts[0];
        bool okUid = false, okGid = false;
        a.uid = parts[2].toUInt(&okUid);
        a.gid = parts[3].toUInt(&okGid);
        if (!okUid || !okGid || a.name.isEmpty()) continue;
        a.gecos = parts.size() > 4 ? parts[4] : QString();
        out.append(a);
    }
    return out;
}

static QList<Group> loadGroups()
{
    QList<Group> out;
    QFile f(QStringLiteral("/etc/group"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;

    for (const auto &line : QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts)) {
        const auto parts = line.split(':', Qt::KeepEmptyParts);
        if (parts.size() < 3) continue;
        Group g;
        g.name = parts[0];
        bool ok = false;
        g.gid = parts[2].toUInt(&ok);
        if (!ok || g.name.isEmpty()) continue;
        g.members = parts.size() > 3 ? parts[3].split(',', Qt::SkipEmptyParts) : QStringList();
        out.append(g);
    }
    return out;
}

void StorageDevicePage::changeMountOwner(QTreeWidgetItem *item)
{
    if (!item) return;

    const MountInfo *mp = findMount(item);
    MountInfo mi;
    if (mp) mi = *mp;

    const QString devName = item->data(0, RoleName).toString();
    const QString devPath = QStringLiteral("/dev/") + devName;
    const QString fstype  = item->data(0, RoleFsType).toString();
    const QString target  = mp && !mp->target.isEmpty() ? mp->target : item->text(kColMount);

    if (target.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("改属主"),
            QStringLiteral("%1 还没挂载，先挂载才能改属主。").arg(devPath));
        return;
    }

    const bool byOptions = fsSupportsOwnerOptions(fstype);
    const auto accounts = loadAccounts();
    const auto groups   = loadGroups();

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("改属主"));
    dlg.resize(560, 340);
    auto *lay = new QVBoxLayout(&dlg);

    auto *head = new QLabel(QStringLiteral("<b>%1 → %2</b>&nbsp;&nbsp;(%3，%4)")
        .arg(devPath.toHtmlEscaped(), target.toHtmlEscaped(), fstype.toHtmlEscaped(),
             mi.readOnly ? QStringLiteral("当前只读") : QStringLiteral("当前读写")));
    head->setTextFormat(Qt::RichText);
    lay->addWidget(head);

    auto *route = new QLabel(byOptions
        ? QStringLiteral("%1 没有自己的属主，属主是挂载时按 <code>uid=</code> / "
                         "<code>gid=</code> 现编的 —— 要换用户就得<strong>卸载后用新选项重挂</strong>。")
              .arg(fstype.toHtmlEscaped())
        : QStringLiteral("%1 的属主写在文件系统里，<code>mount</code> 不认 "
                         "<code>uid=</code> —— 改属主就是<strong>改文件系统本身</strong>，"
                         "落盘、重启也还在。")
              .arg(fstype.toHtmlEscaped()));
    route->setTextFormat(Qt::RichText);
    route->setWordWrap(true);
    lay->addWidget(route);

    if (mi.readOnly) {
        auto *roWarn = new QLabel(QStringLiteral(
            "⚠️ 现在是只读挂载，改属主会失败。要换读写先卸载再用读写重挂（右键「挂载到…」）。"));
        roWarn->setStyleSheet(QStringLiteral("color:#d97706;"));
        roWarn->setWordWrap(true);
        lay->addWidget(roWarn);
    }

    auto *form = new QFormLayout();

    // ── 用户 ──
    auto *userEdit = new QComboBox();
    userEdit->setEditable(true);
    userEdit->setInsertPolicy(QComboBox::NoInsert);
    for (const auto &a : accounts) {
        // 系统账号（uid<1000、nobody）默认不摆出来，但输入框可以直接敲
        if (a.uid < 1000 && a.uid != 0) continue;
        if (a.uid == 65534) continue;
        userEdit->addItem(QStringLiteral("%1 (%2)").arg(a.name).arg(a.uid), a.name);
    }
    if (userEdit->count() == 0)
        userEdit->addItem(QStringLiteral("root (0)"), QStringLiteral("root"));
    form->addRow(QStringLiteral("新用户:"), userEdit);

    // ── 组 ──
    auto *groupEdit = new QComboBox();
    groupEdit->setEditable(true);
    groupEdit->setInsertPolicy(QComboBox::NoInsert);
    for (const auto &g : groups) {
        if (g.gid >= 65534) continue;
        groupEdit->addItem(QStringLiteral("%1 (%2)").arg(g.name).arg(g.gid), g.name);
    }
    form->addRow(QStringLiteral("组:"), groupEdit);

    // ── 权限位 ──
    auto *modeEdit = new QComboBox();
    modeEdit->setEditable(true);
    modeEdit->addItem(QStringLiteral("不改"), QString());
    modeEdit->addItems({QStringLiteral("0755"), QStringLiteral("0775"),
                        QStringLiteral("0777"), QStringLiteral("0700")});
    modeEdit->setCurrentIndex(0);
    form->addRow(QStringLiteral("目录权限:"), modeEdit);

    // ── 递归（只有 chown 这条路有意义） ──
    auto *recCheck = new QCheckBox(QStringLiteral("连盘里所有文件一起改（chown -R）"));
    recCheck->setVisible(!byOptions);
    recCheck->setToolTip(QStringLiteral(
        "不勾只改挂载点这一个目录的属主（普通用户能不能进去看由它决定）。\n"
        "勾上会遍历整块盘改每个文件，文件多的时候很慢，而且改不回来。"));
    form->addRow(QString(), recCheck);

    lay->addLayout(form);

    auto *preview = new QLabel();
    preview->setWordWrap(true);
    preview->setTextInteractionFlags(Qt::TextSelectableByMouse);
    preview->setProperty("role", "mute");
    lay->addWidget(preview);
    lay->addStretch();

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    btns->button(QDialogButtonBox::Ok)->setText(QStringLiteral("执行"));
    lay->addWidget(btns);

    // 当前属主填进输入框，用户在此基础上改
    if (!mi.owner.isEmpty() && mi.owner != QLatin1String("—")) {
        const int idx = userEdit->findData(mi.owner);
        if (idx >= 0) userEdit->setCurrentIndex(idx);
        else userEdit->setEditText(mi.owner);
    } else {
        userEdit->setCurrentIndex(0);
    }
    if (!mi.group.isEmpty()) {
        const int gi = groupEdit->findData(mi.group);
        if (gi >= 0) groupEdit->setCurrentIndex(gi);
        else groupEdit->setEditText(mi.group);
    }

    // 输入变化就重算一遍计划，把「将要执行什么」实时写出来；
    // 解析不出来（用户不存在之类）就把「执行」按钮按住，别让人点了才报错。
    auto recompute = [=]() {
        const QString userText = userEdit->currentText().trimmed();
        const QString grpText  = groupEdit->currentText().trimmed();

        Account a;
        bool found = false;
        for (const auto &x : accounts)
            if (x.name == userText) { a = x; found = true; break; }
        if (!found) {
            bool num = false;
            const quint32 u = userText.toUInt(&num);
            if (num) { for (const auto &x : accounts) if (x.uid == u) { a = x; found = true; break; } }
        }

        QString grpName = grpText.section(' ', 0, 0);
        quint32 gid = found ? a.gid : 0;
        for (const auto &g : groups)
            if (g.name == grpName) { gid = g.gid; break; }
        if (grpName.isEmpty()) grpName = found ? QString::number(a.gid) : QStringLiteral("0");

        const QString mode = modeEdit->currentText().trimmed();
        const auto plan = MountOwner::buildPlan(
            fstype, devPath, target, mi.options,
            found ? a.name : userText, found ? a.uid : userText.toUInt(),
            grpName, gid,
            mode == QStringLiteral("不改") ? QString() : mode,
            recCheck->isChecked());

        if (!plan.valid) {
            preview->setText(QStringLiteral("⚠️ %1").arg(plan.error));
            btns->button(QDialogButtonBox::Ok)->setEnabled(false);
            return;
        }
        if (!found && userText.toUInt() == 0 && userText != QLatin1String("0")) {
            preview->setText(QStringLiteral(
                "⚠️ 本地账号里没有「%1」，也不是一串 uid —— 确认这个名字没写错。").arg(userText));
            btns->button(QDialogButtonBox::Ok)->setEnabled(false);
            return;
        }
        preview->setText(plan.summary);
        btns->button(QDialogButtonBox::Ok)->setEnabled(true);
    };
    QObject::connect(userEdit, &QComboBox::editTextChanged, &dlg, [recompute](const QString &) { recompute(); });
    QObject::connect(groupEdit, &QComboBox::editTextChanged, &dlg, [recompute](const QString &) { recompute(); });
    QObject::connect(modeEdit, &QComboBox::editTextChanged, &dlg, [recompute](const QString &) { recompute(); });
    QObject::connect(recCheck, &QCheckBox::toggled, &dlg, [recompute](bool) { recompute(); });
    recompute();

    QObject::connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted) return;

    // 重算一次拿最终计划（上面 exec() 期间用户可能又改过）
    const QString userText = userEdit->currentText().trimmed();
    const QString grpText  = groupEdit->currentText().trimmed();
    Account a;
    bool found = false;
    for (const auto &x : accounts)
        if (x.name == userText) { a = x; found = true; break; }
    if (!found) {
        bool num = false;
        const quint32 u = userText.toUInt(&num);
        if (num) { for (const auto &x : accounts) if (x.uid == u) { a = x; found = true; break; } }
    }
    QString grpName = grpText.section(' ', 0, 0);
    quint32 gid = found ? a.gid : 0;
    for (const auto &g : groups)
        if (g.name == grpName) { gid = g.gid; break; }
    if (grpName.isEmpty()) grpName = found ? QString::number(a.gid) : QStringLiteral("0");
    const QString mode = modeEdit->currentText().trimmed();

    const auto plan = MountOwner::buildPlan(
        fstype, devPath, target, mi.options,
        found ? a.name : userText, found ? a.uid : userText.toUInt(),
        grpName, gid,
        mode == QStringLiteral("不改") ? QString() : mode, recCheck->isChecked());

    if (!plan.valid) {
        QMessageBox::warning(this, QStringLiteral("改属主"), plan.error);
        return;
    }

    m_status->setText(QStringLiteral("正在改 %1 的属主…").arg(target));
    runSteps(plan, [this, target](bool ok, const QString &err) {
        if (ok) {
            m_status->setText(QStringLiteral("✅ %1 的属主已改").arg(target));
            refresh();
        } else {
            m_status->setText(QStringLiteral("❌ %1 改属主失败").arg(target));
            QMessageBox::warning(this, QStringLiteral("改属主失败"),
                err.isEmpty() ? QStringLiteral("没有错误输出") : err);
            refresh();
        }
    });
}

// 依次跑一串 pkexec 命令。任何一步失败就停，Plan 里带了补救命令的先补救。
void StorageDevicePage::runSteps(const MountOwner::Plan &plan,
                                 std::function<void(bool, QString)> done)
{
    auto steps = plan.steps;
    auto runner = std::make_shared<std::function<void(int)>>();
    *runner = [this, steps, plan, done, runner](int i) {
        if (i >= steps.size()) { done(true, QString()); return; }

        const QStringList argv = steps[i];
        auto *p = new QProcess(this);
        QObject::connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, [this, p, argv, steps, plan, done, runner, i](int code, QProcess::ExitStatus) {
            const QString err = QString::fromUtf8(p->readAllStandardError()).trimmed();
            p->deleteLater();

            if (code == 0) { (*runner)(i + 1); return; }

            const QString full = QStringLiteral("%1：%2")
                .arg(argv.join(' '), err.isEmpty() ? QStringLiteral("命令返回 %1").arg(code) : err);

            // 卸载成功但挂载失败 → 盘掉在半空，用原选项挂回去
            if (i > 0 && !plan.rollback.isEmpty()) {
                auto *r = new QProcess(this);
                QObject::connect(r, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                        this, [r, full, done](int, QProcess::ExitStatus) {
                    const QString rerr = QString::fromUtf8(r->readAllStandardError()).trimmed();
                    r->deleteLater();
                    done(false, full + (rerr.isEmpty()
                        ? QStringLiteral("\n已用原来的选项尝试挂回去。")
                        : QStringLiteral("\n挂回去也失败：%1").arg(rerr)));
                });
                r->start(QStringLiteral("pkexec"), plan.rollback);
                return;
            }
            done(false, full);
        });
        p->start(QStringLiteral("pkexec"), argv);
    };
    (*runner)(0);
}
