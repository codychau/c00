#include "mountpage.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QRegularExpression>
#include <QMessageBox>
#include <QDir>
#include <QFile>
#include <QDialog>
#include <QFormLayout>
#include <QComboBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QLabel>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QObject>

#include "adminhelper.h"

#include <unistd.h>   // geteuid：提权前缀的唯一判据（与 NasController::privPrefix 同一条）

// 与 MainWindow 顶栏高度一致：主窗口的页面堆栈铺满整块主区，顶栏以浮层
// 形式盖在内容上做毛玻璃，因此正文要自行让出这段顶部空间。
static constexpr int kTopbarInset = 52;

// 系统挂载点（/proc/mounts 的挂载点列）。共享路径的危险判定要问它：把 /、/boot、
// /home 共享出去，与共享一个数据分区是完全不同的后果（Nas::isRiskySharePath 的
// 命中不等于禁止，但界面必须强确认）。
static QStringList systemMounts()
{
    QStringList out;
    QFile f("/proc/mounts");
    if (!f.open(QIODevice::ReadOnly)) return out;
    for (const QByteArray &line : f.readAll().split('\n')) {
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() < 2) continue;
        QString mp = QString::fromUtf8(parts.at(1));
        mp.replace("\\040", " ");   // /proc/mounts 把空格转义成 \040
        out << QDir::cleanPath(mp);
    }
    return out;
}

MountPage::MountPage(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, kTopbarInset, 0, 0);

    m_table = new QTableWidget(0, 5);
    m_table->setHorizontalHeaderLabels({"设备", "容量", "已用", "可用", "挂载点"});
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->verticalHeader()->hide();
    connect(m_table, &QTableWidget::itemSelectionChanged,
            this, &MountPage::onSelectionChanged);
    layout->addWidget(m_table);

    auto *row = new QHBoxLayout();
    m_status = new QLabel("就绪");
    m_status->setProperty("role", "mute");
    row->addWidget(m_status, 1);

    m_unmountBtn = new QPushButton("⏏️ 卸载");
    m_unmountBtn->setEnabled(false);
    m_unmountBtn->setToolTip("卸载选中的设备");
    connect(m_unmountBtn, &QPushButton::clicked, this, &MountPage::unmount);
    row->addWidget(m_unmountBtn);

    m_refreshBtn = new QPushButton("刷新");
    connect(m_refreshBtn, &QPushButton::clicked, this, &MountPage::refresh);
    row->addWidget(m_refreshBtn);
    layout->addLayout(row);

    // ── 第二张表：按 SMB 共享名 ──────────────────────────────
    //
    // 上面那张表的维度是**分区**，这一张是**共享名**。两者不是一一对应的：一个分区
    // 可以被共享两次（同一份数据两个入口），[homes] 共享的是运行期的家目录（表里
    // 没有它的路径），[printers] 共享的是打印假象。按分区看，这些都不存在。
    //
    // 行来自 testparm -s 的合并视图（普通用户跑，配置文件与片段目录世界可读），
    // 来源按片段目录里有没有 <共享名>.conf 标：本工具登记的走片段，主配置里手写的
    // （发行版自带的 [homes] [printers] [print$]）要改要删得动整机的共享入口 —— 两类
    // 在界面上分开写，因为删除它们的后果不一样（后者要强确认并手输共享名）。
    m_shareTable = new QTableWidget(0, 5);
    m_shareTable->setHorizontalHeaderLabels({"共享名", "路径", "读写", "谁能连", "来源"});
    m_shareTable->horizontalHeader()->setStretchLastSection(true);
    m_shareTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_shareTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_shareTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_shareTable->verticalHeader()->hide();
    connect(m_shareTable, &QTableWidget::itemSelectionChanged,
            this, &MountPage::onShareSelection);
    layout->addWidget(m_shareTable);

    auto *srow = new QHBoxLayout();
    auto *shint = new QLabel(QString::fromUtf8(
        "SMB 已注册的共享（testparm 的合并视图）。改 / 调整赋权 / 删除都写 Samba 配置，"
        "改主配置里的段要动整机共享的入口，那两类要手输共享名。"));
    shint->setWordWrap(true);
    shint->setMaximumWidth(940);   // 这一页没有横向滚动条可用，说明折行不能比视口宽
    shint->setProperty("role", "mute");
    srow->addWidget(shint, 1);

    m_editBtn = new QPushButton("改");
    m_editBtn->setEnabled(false);
    m_editBtn->setToolTip("改共享的路径、可写、可见、认证模式（写 Samba 配置，要提权）");
    connect(m_editBtn, &QPushButton::clicked, this, &MountPage::editShare);
    srow->addWidget(m_editBtn);

    m_rightsBtn = new QPushButton("调整赋权");
    m_rightsBtn->setEnabled(false);
    m_rightsBtn->setToolTip("只读↔读写、限定用户、目录属主、SELinux 标签（要提权）");
    connect(m_rightsBtn, &QPushButton::clicked, this, &MountPage::rightsShare);
    srow->addWidget(m_rightsBtn);

    m_delBtn = new QPushButton("删除共享");
    m_delBtn->setEnabled(false);
    m_delBtn->setToolTip("把这个共享从 Samba 配置里撤掉（共享目录里的数据不动）");
    connect(m_delBtn, &QPushButton::clicked, this, &MountPage::deleteShare);
    srow->addWidget(m_delBtn);
    layout->addLayout(srow);

    // 跑完点名：这一页的三个动作都是"写配置 + reload"，成功与失败都要说清是哪一条。
    connect(&m_ctl, &NasController::allFinished, this, [this](bool ok) {
        m_status->setText(ok ? QString::fromUtf8("✅ %1 —— 完成").arg(m_pendingTitle)
                             : QString::fromUtf8("❌ %1 —— 中途失败，后面的步骤没跑").arg(m_pendingTitle));
        refresh();
    });
    connect(&m_ctl, &NasController::stepFailed, this, [this](int, const QString &prog,
                                                             const QString &err) {
        // 失败那一条的原话留在状态栏：这一页的失败最常是"密码不对"与"不在 sudoers"，
        // sudo 的原话能分得清是哪一种（见 NasPage::failureDiagnosis 的同一条理由）。
        m_status->setText(QString::fromUtf8("❌ %1 失败：%2").arg(prog).arg(err.left(200)));
    });

    refresh();
}

void MountPage::runCmd(const QString &cmd, const QStringList &args,
                       std::function<void(const QString &)> cb)
{
    auto *p = new QProcess(this);
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [p, cb](int, QProcess::ExitStatus) {
                cb(QString::fromUtf8(p->readAllStandardOutput()).trimmed());
                p->deleteLater();
            });
    p->setProcessChannelMode(QProcess::MergedChannels);
    p->start(cmd, args);
}

void MountPage::refresh()
{
    m_status->setText("正在检测…");

    runCmd("df", {"-h", "--output=source,size,used,avail,target"}, [this](const QString &out) {
        auto lines = out.split('\n');
        if (lines.isEmpty()) return;
        lines.removeFirst();

        m_table->setRowCount(0);
        for (const auto &line : lines) {
            if (line.trimmed().isEmpty()) continue;
            auto parts = line.split(QRegularExpression("\\s+"));
            if (parts.size() < 5) continue;

            if (!parts[0].startsWith("/dev/")) continue;

            int row = m_table->rowCount();
            m_table->insertRow(row);
            m_table->setItem(row, 0, new QTableWidgetItem(parts[0]));
            m_table->setItem(row, 1, new QTableWidgetItem(parts[1]));
            m_table->setItem(row, 2, new QTableWidgetItem(parts[2]));
            m_table->setItem(row, 3, new QTableWidgetItem(parts[3]));
            m_table->setItem(row, 4, new QTableWidgetItem(parts[4]));
        }

        m_status->setText(
            QString("共 %1 个挂载设备").arg(m_table->rowCount()));
        onSelectionChanged();
    });

    // 共享表：testparm -s 的合并视图。这一段不提权 —— 主配置与片段目录都是世界可读，
    // 读不需要 root（这一页的提权只留给真的写配置那三条）。
    runCmd("testparm", {"-s"}, [this](const QString &out) {
        m_shares = Nas::parseTestparmShares(out, m_ctl.smbFragmentNames());
        m_shareTable->setRowCount(0);
        int frag = 0;
        for (const Nas::SmbShareInfo &s : m_shares) {
            int row = m_shareTable->rowCount();
            m_shareTable->insertRow(row);
            m_shareTable->setItem(row, 0, new QTableWidgetItem(s.name));
            // [homes] 没有路径：写"（动态家目录）"而不是留空 —— 空单元格读起来像"坏了"
            m_shareTable->setItem(row, 1, new QTableWidgetItem(
                s.path.isEmpty() ? QString::fromUtf8("（家目录，运行期展开）") : s.path));
            m_shareTable->setItem(row, 2, new QTableWidgetItem(
                s.readOnly ? QString::fromUtf8("只读") : QString::fromUtf8("读写")));
            QString who;
            if (!s.validUsers.isEmpty()) who = s.validUsers.join("、");
            else if (s.guestOk) who = QString::fromUtf8("匿名（guest）");
            else who = QString::fromUtf8("不限定");
            if (s.guestOk && !who.startsWith("匿名")) who += QString::fromUtf8(" + 匿名");
            m_shareTable->setItem(row, 3, new QTableWidgetItem(who));
            m_shareTable->setItem(row, 4, new QTableWidgetItem(
                s.fromFragment ? QString::fromUtf8("本工具登记的（片段）")
                               : QString::fromUtf8("主配置里写的")));
            if (s.fromFragment) ++frag;
        }
        m_status->setText(QString::fromUtf8("SMB 已注册共享 %1 个：本工具登记 %2，主配置里写的 %3")
                              .arg(m_shares.size()).arg(frag).arg(m_shares.size() - frag));
        onShareSelection();
    });
}

void MountPage::onSelectionChanged()
{
    m_unmountBtn->setEnabled(m_table->currentRow() >= 0);
}

void MountPage::onShareSelection()
{
    const bool has = selectedShare() != nullptr;
    m_editBtn->setEnabled(has);
    m_rightsBtn->setEnabled(has);
    m_delBtn->setEnabled(has);
}

const Nas::SmbShareInfo *MountPage::selectedShare() const
{
    const int row = m_shareTable->currentRow();
    if (row < 0 || row >= m_shares.size()) return nullptr;
    return &m_shares.at(row);
}

bool MountPage::strongConfirm(const QString &title, const QString &shareName)
{
    const QString typed = QInputDialog::getText(this, QString::fromUtf8("强确认"),
        QString::fromUtf8("%1\n\n这一条改的是整台机器的共享入口 /etc/samba/smb.conf"
                          "（机器上所有共享都归它管）。要动手，先打出共享名 %2 确认。")
            .arg(title).arg(shareName),
        QLineEdit::Normal, QString(), nullptr);
    if (typed.trimmed() != shareName) {
        m_status->setText(QString::fromUtf8("未确认（没打出 %1），没跑").arg(shareName));
        return false;
    }
    return true;
}

void MountPage::runPrivSteps(const QVector<NasController::Step> &steps, const QString &title)
{
    if (steps.isEmpty()) {
        // 计划生成不出来 = 输入不合法，或解析到的共享与文件里的内容对不上（段定位
        // 落空）。这两种都是"不跑"，不能拼半条链出去。
        m_status->setText(QString::fromUtf8("❌ %1 —— 生成命令失败（共享名/路径不合法，"
                                            "或那一段在文件里对不上）。").arg(title));
        return;
    }

    // 确认闸：把"将要跑什么"逐条摊开，先看见再决定。合成条的 subs 摊开是必须的
    // —— 只说"一条提权脚本"读不出里面有什么（判据在 NasController::privLabel）。
    const QString body = NasController::privLabel(steps).replace(" ; ", "\n");
    if (QMessageBox::question(this, QString::fromUtf8("确认"),
            QString::fromUtf8("%1\n\n将要跑：\n%2").arg(title).arg(body),
            QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
        m_status->setText("未确认，没跑");
        return;
    }

    QString pw;
    if (NasController::needsPriv(steps)) {
        switch (AdminHelper::promptSudoPassword(this, NasController::privLabel(steps), &pw)) {
        case AdminHelper::PrivPrompt::Proceed:
            break;
        case AdminHelper::PrivPrompt::Cancelled:
            m_status->setText("取消，没跑");
            return;
        case AdminHelper::PrivPrompt::EmptyPassword:
            m_status->setText(QString::fromUtf8("❌ 提权密码为空 —— 免密的机器不会走到这一格，"
                                                "所以这一格不能空着。"));
            return;
        }
    }
    m_pendingTitle = title;
    m_ctl.setSudoPassword(pw);
    m_ctl.run(steps);
}

// ── 三条动作 ──────────────────────────────────────────────
//
// 共享定义落在两处，动作的形状不一样，界面上分开写：
//   · 本工具登记的片段（/etc/samba/smb.d/<共享名>.conf）—— 改写就是整段重写回
//     makeShareSection 的那一份形状。不在原片段上改几个键：两处写出来的片段形状
//     必须一样（同一台机器上两条路写出来的东西不是同一份，就是"这轮的导出"与
//     "上轮的导出"长得不一样）。
//   · 主配置里手写的段 —— 只动那一段，其余逐行原样保留（Nas::patchMainSection），
//     链是 备份 → 整份写 → testparm（不过就不 reload）→ reload。这一类要手输共享名。
QVector<NasController::Step> MountPage::planForShare(const Nas::SmbShareInfo &sh,
                                                      const Nas::SmbShare &ed,
                                                      bool chownToUser, bool selinuxLabel)
{
    QVector<NasController::Step> steps;

    if (sh.fromFragment) {
        steps += m_ctl.planSmbExport(sh.name, Nas::makeShareSection(ed));
    } else {
        QVector<QPair<QString, QString>> kv;
        if (!ed.path.isEmpty()) kv.append(qMakePair(QString::fromUtf8("path"), ed.path));
        kv.append(qMakePair(QString::fromUtf8("read only"),
                            ed.writable ? "no" : "yes"));
        kv.append(qMakePair(QString::fromUtf8("browseable"),
                            ed.browseable ? "yes" : "no"));
        kv.append(qMakePair(QString::fromUtf8("guest ok"),
                            ed.auth != Nas::SmbAuth::Password ? "yes" : "no"));
        if (ed.auth == Nas::SmbAuth::Password && !ed.user.isEmpty()) {
            kv.append(qMakePair(QString::fromUtf8("valid users"), ed.user));
            kv.append(qMakePair(QString::fromUtf8("force user"), ed.user));
        } else if (!ed.user.isEmpty()) {
            // 匿名模式不写 valid users：guest 与 valid users 同时写，Samba 把匿名会话
            // 挡在名单外（片段里也是同一份理由，见 makeShareSection 的注释）。
            kv.append(qMakePair(QString::fromUtf8("force user"), ed.user));
        }
        const QString newText = Nas::patchMainSection(m_ctl.mainConfText(), sh.name, kv);
        if (newText.isEmpty()) return {};   // 段在文件里对不上：不猜、不新建
        steps += m_ctl.planMainConfRewrite(newText,
            QString::fromUtf8("改 [%1] 段（%2 个键）").arg(sh.name).arg(kv.size()));
    }

    // 目录赋权要有对象：[homes] 没有目录，chown/标签两条没有东西可改。
    if (!sh.path.isEmpty())
        steps += m_ctl.planSmbShareAccess(sh.path, ed.user, chownToUser, selinuxLabel);
    return steps;
}

// 弹框：共享定义那四样（改）与赋权那几样（赋权）共用一个框，字段按动作显隐。
// 写成一个框而不是两个：两条路读的是同一份当前状态，两个框迟早对"当前是什么"给出
// 不同答案（这一页的惯例）。
namespace {
struct ShareEdit {
    QString path;
    bool    writable;
    bool    browseable;
    Nas::SmbAuth auth;
    QString user;
    bool    chownToUser   = false;
    bool    selinuxLabel   = false;
};

// 返回 false = 用户取消或校验不过（why 里是要显示给用户的那句话）。
bool shareEditDialog(QWidget *parent, const Nas::SmbShareInfo &sh,
                     bool rightsFields, ShareEdit *out, QString *why)
{
    QDialog dlg(parent);
    dlg.setWindowTitle(QString::fromUtf8("%1 共享 %2").arg(rightsFields ? "调整赋权" : "改", sh.name));
    auto *form = new QFormLayout(&dlg);

    auto *path = new QLineEdit(sh.path);
    // [homes] 没有 path（家目录是运行期按登录用户展开的）。这一格填不了：填了等于
    // 给所有登录者共享同一个目录，那不是 [homes]。
    path->setEnabled(!sh.path.isEmpty());
    if (sh.path.isEmpty())
        path->setPlaceholderText(QString::fromUtf8("（家目录，运行期展开，这一格不适用）"));
    auto *writable = new QCheckBox(QString::fromUtf8("可写"));
    writable->setChecked(!sh.readOnly);
    auto *browse = new QCheckBox(QString::fromUtf8("浏览时可见"));
    browse->setChecked(sh.browsable);

    auto *auth = new QComboBox();
    auth->addItem(QString::fromUtf8("需 Samba 账号密码"), QVariant::fromValue(Nas::SmbAuth::Password));
    auth->addItem(QString::fromUtf8("匿名只读"), QVariant::fromValue(Nas::SmbAuth::GuestRO));
    auth->addItem(QString::fromUtf8("匿名可写（危险：局域网里任何机器都能匿名写）"),
                  QVariant::fromValue(Nas::SmbAuth::GuestRW));
    auth->setCurrentIndex(sh.guestOk ? (sh.readOnly ? 1 : 2) : 0);

    // 当前值取回原样：valid users 有名单就用名单，没有就用 force user（片段是
    // force user + valid users 同值的形状，[homes] 是宏，宏原样带进格子）。
    auto *user = new QLineEdit(sh.forceUser.isEmpty() ? sh.validUsers.join(",") : sh.forceUser);

    form->addRow(QString::fromUtf8("共享名"), new QLabel(sh.name));
    form->addRow(QString::fromUtf8("路径"), path);
    form->addRow(QString::fromUtf8("读写"), writable);
    form->addRow(QString::fromUtf8("可见性"), browse);
    form->addRow(QString::fromUtf8("认证"), auth);
    form->addRow(QString::fromUtf8("映射用户"), user);

    QCheckBox *chown = nullptr, *label = nullptr;
    if (rightsFields) {
        chown = new QCheckBox(QString::fromUtf8("把目录整棵树的属主给映射用户"));
        chown->setToolTip("smbd 以 force user 落文件，属主不对时写入报 EACCES，"
                          "日志里看不出根因在目录属主上。-R 动整棵树。");
        chown->setEnabled(!sh.path.isEmpty() && !user->text().isEmpty());
        label = new QCheckBox(QString::fromUtf8("让 SELinux 放行这个目录"));
        label->setToolTip(QString::fromUtf8("Enforcing 下 smbd 除了文件权限还要过标签检查："
                                            "普通分区登记 samba_share_t，FUSE 挂载点走 "
                                            "samba_share_fusefs 布尔值。不是 Enforcing 这一格不跑。"));
        label->setEnabled(!sh.path.isEmpty());
        form->addRow(QString::fromUtf8("目录赋权"), chown);
        form->addRow(QString::fromUtf8("SELinux"), label);
    }

    auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    form->addRow(box);
    // 这个 helper 不在 QObject 里，用 QObject::connect 的全形（页面里的 connect
    // 是成员函数形式，那一路在对话框 helper 里用不了）。
    QObject::connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted) return false;

    const QString p = path->text().trimmed();
    if (!p.isEmpty() && !Nas::validateSharePath(p).isEmpty()) {
        *why = Nas::validateSharePath(p);
        return false;
    }
    if (p.isEmpty() && sh.path.isEmpty()) {
        *why = QString::fromUtf8("这一节没有路径（[homes] 是运行期展开的），"
                                 "共享没有目录可指，不生成命令。");
        return false;
    }
    const QString u = user->text().trimmed();
    if (auth->currentData().value<Nas::SmbAuth>() == Nas::SmbAuth::Password) {
        // 密码模式必须有映射用户：valid users 是空 = 不限定（谁都能连），与"用密码
        // 但没名单"是两件事，不能靠空值蒙过去。
        const QString bad = Nas::validateSmbUser(u);
        if (!bad.isEmpty()) { *why = bad; return false; }
        if (u.isEmpty()) {
            *why = QString::fromUtf8("密码模式要一个映射用户（force user 与 valid users 落它）。");
            return false;
        }
    } else if (!u.isEmpty()) {
        const QString bad = Nas::validateSmbUser(u);
        if (!bad.isEmpty()) { *why = bad; return false; }
    }

    if (!sh.name.isEmpty() && !Nas::validateShareName(sh.name).isEmpty()) {
        *why = Nas::validateShareName(sh.name);
        return false;
    }

    out->path = p;
    out->writable = writable->isChecked();
    out->browseable = browse->isChecked();
    out->auth = auth->currentData().value<Nas::SmbAuth>();
    out->user = u;
    if (chown) out->chownToUser = chown->isChecked();
    if (label) out->selinuxLabel = label->isChecked();
    return true;
}
} // namespace

void MountPage::editShare()
{
    const Nas::SmbShareInfo *sh = selectedShare();
    if (!sh) return;
    ShareEdit e;
    QString why;
    if (!shareEditDialog(this, *sh, false, &e, &why)) {
        if (!why.isEmpty()) m_status->setText(why);
        else m_status->setText("取消，没跑");
        return;
    }

    Nas::SmbShare s;
    s.shareName = sh->name;
    s.path = e.path;
    s.user = e.user;
    s.auth = e.auth;
    s.browseable = e.browseable;
    s.writable = e.writable;

    const QString title = QString::fromUtf8("改共享 %1").arg(sh->name);
    if (!sh->fromFragment && !strongConfirm(title, sh->name)) return;   // 主配置里的段
    runPrivSteps(planForShare(*sh, s, false, false), title);
}

void MountPage::rightsShare()
{
    const Nas::SmbShareInfo *sh = selectedShare();
    if (!sh) return;
    ShareEdit e;
    QString why;
    if (!shareEditDialog(this, *sh, true, &e, &why)) {
        if (!why.isEmpty()) m_status->setText(why);
        else m_status->setText("取消，没跑");
        return;
    }

    Nas::SmbShare s;
    s.shareName = sh->name;
    s.path = e.path;
    s.user = e.user;
    s.auth = e.auth;
    s.browseable = e.browseable;
    s.writable = e.writable;

    const QString title = QString::fromUtf8("调整 %1 的赋权").arg(sh->name);
    if (!sh->fromFragment && !strongConfirm(title, sh->name)) return;   // 主配置里的段
    runPrivSteps(planForShare(*sh, s, e.chownToUser, e.selinuxLabel), title);
}

void MountPage::deleteShare()
{
    const Nas::SmbShareInfo *sh = selectedShare();
    if (!sh) return;

    const QString title = QString::fromUtf8("删除共享 %1").arg(sh->name);
    QVector<NasController::Step> steps;

    if (sh->fromFragment) {
        // 删片段 + 重写索引。索引重写是必须的：删了片段而索引还 include 它，Samba
        // 读一条指向不存在文件的 include（实测 testparm 不报错，smbd 也只是忽略），
        // 留下的是"看着像坏了"的配置。
        steps = m_ctl.planSmbRemove(sh->name);
    } else {
        if (!strongConfirm(title, sh->name)) return;
        const QString newText = Nas::removeMainSection(m_ctl.mainConfText(), sh->name);
        if (newText.isEmpty()) {
            m_status->setText(QString::fromUtf8("❌ 删除 %1 —— 那一段在文件里对不上"
                                                "（解析到的共享与主配置的内容不一致），没跑。")
                                  .arg(sh->name));
            return;
        }
        steps = m_ctl.planMainConfRewrite(newText,
            QString::fromUtf8("删掉 [%1] 段").arg(sh->name));
    }

    // 删共享不碰目录里的数据：共享撤掉，盘里的文件还在。这一句写在确认框里，
    // 因为"删除共享"四个字读起来像"删数据"。
    m_status->setText(QString::fromUtf8("删除共享 %1（共享目录里的数据不动）").arg(sh->name));
    runPrivSteps(steps, title);
}

void MountPage::unmount()
{
    int row = m_table->currentRow();
    if (row < 0) return;

    QString dev  = m_table->item(row, 0)->text();
    QString mnt  = m_table->item(row, 4)->text();

    // 不能卸载根目录
    if (mnt == "/") {
        QMessageBox::warning(this, "拒绝操作", "不能卸载根目录 /");
        return;
    }

    // 提权走 sudo + 程序自己的密码框（这一条是改过的）。原来走 pkexec：它找授权
    // agent 有两条路，① 会话里的 polkit D-Bus agent（弹 GUI 框）② 它自己起文本 agent
    // （要调用者的控制终端 /dev/tty）。这一页的起法两条都不成立，原话是
    // "Error opening current controlling terminal for the process (`/dev/tty'):
    // No such device or address" —— 既弹不了框，也直接失败。sudo -S 从 stdin 读密码，
    // 不需要终端、不需要 agent。判据与 NAS 页同一条（AdminHelper + NasController），
    // 不留两套提权。
    const QStringList priv = (geteuid() == 0) ? QStringList{}
                                               : QStringList{ "-S", "-p", QString() };
    NasController::Step um;
    um.program = priv.isEmpty() ? QStringLiteral("umount") : QStringLiteral("sudo");
    um.args = priv;
    if (!priv.isEmpty()) um.args << QStringLiteral("umount");
    um.args << mnt;
    um.describe = QString::fromUtf8("卸载 %1（%2）").arg(mnt).arg(dev);
    um.destructive = false;

    m_unmountBtn->setEnabled(false);
    runPrivSteps({ um }, QString::fromUtf8("卸载 %1").arg(mnt));
}
