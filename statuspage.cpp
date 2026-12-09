#include "statuspage.h"
#include "theme.h"

// 与 MainWindow 的顶栏高度保持一致（见 mainwindow.cpp 的 kTopbarHeight）
static constexpr int kTopbarInset = 52;
#include "shutdowndialog.h"
#include "healthmonitor.h"
#include "adminhelper.h"
#include "watchdoginstalldialog.h"

#include <QVBoxLayout>
#include <QTimer>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QScrollArea>
#include <QShowEvent>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QFile>
#include <QTemporaryFile>
#include <QTemporaryDir>
#include <QLineEdit>
#include <QMessageBox>
#include <QInputDialog>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QMenu>
#include <QAction>
#include <QCoreApplication>
#include <QTextStream>
#include <QProcess>

#include <memory>

// ── 列索引 ──
enum DiskCol { ColDev = 0, ColModel, ColTemp, ColSize, ColUsed, ColMount, ColDiskCount };

StatusPage::StatusPage(QWidget *parent)
    : QWidget(parent)
{
    auto *outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // 必须显式开启横向滚动条：widgetResizable(true) 下默认策略是 Ignored，
    // 横向溢出既不滚动也不提示，内容会被静默裁掉（窄窗口时概览右列首当其冲）
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto *container = new QWidget();
    auto *layout = new QVBoxLayout(container);
    layout->setSpacing(10);
    // 顶部留出一个顶栏的高度：主窗口的堆栈是铺满的，顶栏以浮层形式盖在
    // 内容之上做毛玻璃。留白保证正文不被标题压住，而滚动时正文会滑到玻璃
    // 下方 —— 这正是毛玻璃该有的效果（backdrop 会跟着变）。
    layout->setContentsMargins(16, kTopbarInset, 16, 16);

    // ── 标题 ──
    auto *title = new QLabel("📊 系统状态仪表");
    QFont f = title->font(); f.setPointSize(14); f.setBold(true);
    title->setFont(f);
    layout->addWidget(title);

    // ── 系统概览：左 = 主板画板，右 = 概览信息 ──
    auto *sysGroup = new QGroupBox("系统概览");
    auto *gridOuter = new QVBoxLayout(sysGroup);
    auto *sysRow = new QHBoxLayout();
    sysRow->setSpacing(12);

    m_board = new MotherboardWidget(sysGroup);
    m_board->setMinimumSize(340, 500);
    m_board->setMaximumWidth(500);
    // 主板最小宽 340，右侧概览需要约 520（两组 100px 标签 + 值）。
    // 不锁滚动区最小宽的话，widgetResizable 会把内容压到可视宽，
    // 概览右列直接被挤出边界且不出现滚动条（横向策略形同虚设）。
    scroll->setMinimumWidth(1000);
    sysRow->addWidget(m_board);
    connect(m_board, &MotherboardWidget::partClicked, this, &StatusPage::onBoardPartClicked);

    auto *grid = new QGridLayout();
    grid->setVerticalSpacing(6);

    const char *keys[] = {
        "系统", "内核", "运行时间", "CPU 使用率",
        "内存", "交换分区", "根分区", "Home 分区",
        "网络", "CPU 温度", "NVMe 温度", "GPU 温度"
    };
    for (int i = 0; i < 12; ++i) {
        auto *k = new QLabel(QString("%1：").arg(keys[i]));
        k->setProperty("role", "key");
        k->setFixedWidth(100);
        m_labels[i] = new QLabel("—");
        m_labels[i]->setProperty("role", "val");
        m_labels[i]->setMinimumWidth(150);   // 内核名、磁盘容量等较长文本不被压缩
        grid->addWidget(k, i / 2, (i % 2) * 2);
        grid->addWidget(m_labels[i], i / 2, (i % 2) * 2 + 1);
    }

    sysRow->addLayout(grid, 1);
    gridOuter->addLayout(sysRow);
    layout->addWidget(sysGroup);

    // ── 磁盘监控（折叠分组，默认收起） ──
    m_diskBody = new QWidget();
    auto *diskLayout = new QVBoxLayout(m_diskBody);
    diskLayout->setContentsMargins(0, 8, 0, 0);
    diskLayout->setSpacing(6);

    m_diskTable = new QTableWidget(0, ColDiskCount);
    m_diskTable->setHorizontalHeaderLabels({"设备", "型号", "温度", "容量", "已用", "挂载点"});
    m_diskTable->horizontalHeader()->setStretchLastSection(true);
    m_diskTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_diskTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_diskTable->verticalHeader()->hide();
    m_diskTable->setAlternatingRowColors(true);
    diskLayout->addWidget(m_diskTable);

    m_diskStatus = new QLabel("检测中…");
    m_diskStatus->setProperty("role", "mute");
    diskLayout->addWidget(m_diskStatus);

    layout->addWidget(makeCollapsible("磁盘状态", m_diskBody, true, m_diskToggle));

    // ── GPU 温度监控（折叠分组，默认收起） ──
    m_gpuBody = new QWidget();
    auto *gpuLayout = new QVBoxLayout(m_gpuBody);
    gpuLayout->setContentsMargins(0, 8, 0, 0);

    m_gpuTable = new QTableWidget(0, 7);
    m_gpuTable->setHorizontalHeaderLabels({"GPU", "型号", "PCI 槽位", "核心频率", "显存占用", "风扇", "温度"});
    m_gpuTable->horizontalHeader()->setStretchLastSection(true);
    m_gpuTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_gpuTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_gpuTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_gpuTable->verticalHeader()->hide();
    m_gpuTable->setAlternatingRowColors(true);
    m_gpuTable->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_gpuTable, &QTableWidget::customContextMenuRequested,
            this, &StatusPage::onGpuContextMenu);
    gpuLayout->addWidget(m_gpuTable);

    layout->addWidget(makeCollapsible("显卡温度", m_gpuBody, true, m_gpuToggle));

    scroll->setWidget(container);
    outerLayout->addWidget(scroll);

    // 温度读取按钮
    auto *tempRow = new QHBoxLayout();
    m_tempBtn = new QPushButton("🌡  读取温度");
    connect(m_tempBtn, &QPushButton::clicked, this, &StatusPage::fetchAllTemps);
    tempRow->addWidget(m_tempBtn);

    m_shutdownBtn = new QPushButton("🔌 关机");
    connect(m_shutdownBtn, &QPushButton::clicked, this, [this]() {
        ShutdownDialog dialog("关机", this);
        if (dialog.exec() == QDialog::Accepted && dialog.isContinue()) {
            QString err;
            if (!AdminHelper::runAsRootScript("shutdown -h now", this, nullptr, &err))
                QMessageBox::warning(this, "关机失败", err);
        }
    });
    tempRow->addWidget(m_shutdownBtn);

    m_restartBtn = new QPushButton("🔄 重启");
    connect(m_restartBtn, &QPushButton::clicked, this, [this]() {
        ShutdownDialog dialog("重启", this);
        if (dialog.exec() == QDialog::Accepted && dialog.isContinue()) {
            QString err;
            if (!AdminHelper::runAsRootScript("reboot", this, nullptr, &err))
                QMessageBox::warning(this, "重启失败", err);
        }
    });
    tempRow->addWidget(m_restartBtn);

    auto *watchdogBtn = new QPushButton("🛡  安装看门狗");
    connect(watchdogBtn, &QPushButton::clicked, this, &StatusPage::installWatchdog);
    tempRow->addWidget(watchdogBtn);

    auto *kernelRevertBtn = new QPushButton("♻️  关闭内核检测");
    kernelRevertBtn->setToolTip("移除看门狗写入的内核死机检测参数，并停止 kdump。");
    connect(kernelRevertBtn, &QPushButton::clicked, this, &StatusPage::restoreKernelSettings);
    tempRow->addWidget(kernelRevertBtn);

    auto *exitBtn = new QPushButton("🚪 退出程序");
    connect(exitBtn, &QPushButton::clicked, qApp, []() { qApp->quit(); });
    tempRow->addWidget(exitBtn);

    tempRow->addStretch();
    layout->addLayout(tempRow);
    layout->addStretch();

    // ── 定时刷新 ──
    m_timer = new QTimer(this);
    m_timer->setInterval(8000);
    connect(m_timer, &QTimer::timeout, this, &StatusPage::refresh);
}

void StatusPage::installWatchdog()
{
    const QString bin = QCoreApplication::applicationFilePath();
    const QString cfg = HealthMonitor::defaultConfigPath();

    int nginxPort = 80, sshPort = 22;
    HealthMonitor::configPorts(cfg, &nginxPort, &sshPort);
    bool forceKernelReboot = HealthMonitor::configForceKernelReboot(cfg);

    // 机器中途休息（每周定时优雅重启）：从配置回填，便于重复安装时保留上次设置
    bool restEnabled = false;
    QVector<int> restDays;
    QString restStart, restEnd;
    HealthMonitor::configRestWindow(cfg, &restEnabled, &restDays, &restStart, &restEnd);

    QTemporaryDir dir;
    if (!dir.isValid()) {
        QMessageBox::warning(this, "安装失败", "无法创建临时目录");
        return;
    }

    const QString unitPath = dir.filePath("servertoolbox-watchdog.service");
    QFile unitFile(unitPath);
    if (!unitFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, "安装失败", "无法写入服务文件");
        return;
    }
    {
        QTextStream out(&unitFile);
        out << HealthMonitor::buildUnitContent(bin, cfg);
    }
    unitFile.close();

    auto shellQuote = [](const QString &s) {
        QString q = s;
        q.replace("'", "'\\''");
        return "'" + q + "'";
    };

    const bool needPassword = !AdminHelper::passwordlessSudoAvailable();

    QString lastError;
    for (int attempt = 0; attempt < 3; ++attempt) {
        WatchdogInstallDialog dlg(nginxPort, sshPort, needPassword, forceKernelReboot,
                                  restEnabled, restDays, restStart, restEnd, this);
        if (attempt > 0)
            dlg.setWindowTitle("安装看门狗（密码错误，请重试）");
        if (dlg.exec() != QDialog::Accepted)
            return;

        nginxPort = dlg.nginxPort();
        sshPort = dlg.sshPort();
        forceKernelReboot = dlg.forceKernelReboot();
        const bool enableKernelDetection = dlg.kernelDetection();
        const bool enableKdump = dlg.kdumpEnabled();
        const bool hungTaskPanic = dlg.hungTaskPanic();

        restEnabled = dlg.restEnabled();
        restDays = dlg.restDays();
        restStart = dlg.restStart();
        restEnd = dlg.restEnd();

        HealthMonitor::ensureConfigFile(cfg);
        if (!HealthMonitor::setConfigPorts(cfg, nginxPort, sshPort, forceKernelReboot)) {
            QMessageBox::warning(this, "安装失败", "无法写入配置文件 " + cfg);
            return;
        }
        if (!HealthMonitor::setConfigRestWindow(cfg, restEnabled, restDays, restStart, restEnd)) {
            QMessageBox::warning(this, "安装失败", "无法写入休息窗口配置 " + cfg);
            return;
        }

        // 复用同一次 sudo 会话：服务安装 + 内核级死机检测一并完成。
        QString script =
            "install -m 0644 " + shellQuote(unitPath) + " "
                + shellQuote(HealthMonitor::serviceUnitPath()) + "\n"
            "systemctl daemon-reload\n"
            // 首次安装时服务并非 active，systemctl restart 会报错退出；先重启，失败再启动，确保一定被拉起
            "systemctl restart servertoolbox-watchdog.service || systemctl start servertoolbox-watchdog.service\n"
            "if [ -n \"$SUDO_USER\" ] && [ -f " + shellQuote(cfg)
                + " ]; then chown \"$SUDO_USER\" " + shellQuote(cfg) + "; fi\n";
        if (enableKernelDetection)
            script += HealthMonitor::buildKernelEnableScript(enableKdump, hungTaskPanic);

        const QString password = needPassword ? dlg.password() : QString();
        QString out, err;
        if (AdminHelper::runAsRootScriptWithPassword(script, password, &out, &err)) {
            QString msg = QString("看门狗已安装并启动。\n\n服务：servertoolbox-watchdog\n"
                                  "nginx 端口：%1\nSSH 端口：%2\n重启方式：%3\n配置文件：%4")
                              .arg(nginxPort).arg(sshPort)
                              .arg(forceKernelReboot ? "直接内核级重启" : "优雅重启（失败回退内核级）")
                              .arg(cfg);
            if (enableKernelDetection) {
                msg += "\n\n内核级死机检测：已开启";
                msg += hungTaskPanic ? "\n· CPU 锁死/内核错误/hung_task 自动重启"
                                     : "\n· CPU 锁死/内核错误自动重启（hung_task 仅告警）";
                if (enableKdump) {
                    msg += out.contains("KEXEC_CRASH_LOADED=1")
                               ? "\n· kdump 崩溃转储：已装载"
                               : "\n· kdump 崩溃转储：未装载（请确认 crashkernel 已生效）";
                }
                msg += "\n· 配置文件：" + HealthMonitor::kernelConfigPath();
            }
            if (restEnabled) {
                msg += QString("\n\n机器中途休息：已开启\n· 每周 %1，%2–%3（进入窗口即优雅重启，每个休息日最多一次）")
                           .arg(HealthMonitor::restDaysText(restDays), restStart, restEnd);
            } else {
                msg += "\n\n机器中途休息：未开启";
            }
            QMessageBox::information(this, "安装成功", msg);
            return;
        }

        lastError = err.isEmpty() ? out : err;
        if (!AdminHelper::isAuthFailure(lastError)) {
            QMessageBox::warning(this, "安装失败", lastError);
            return;
        }
    }

    QMessageBox::warning(this, "安装失败", lastError.isEmpty() ? "认证失败" : lastError);
}

void StatusPage::restoreKernelSettings()
{
    if (QMessageBox::question(this, "关闭内核级检测",
            "将移除看门狗写入的内核参数（" + HealthMonitor::kernelConfigPath()
                + "）并停止 kdump。\n\n"
                  "移除后，CPU 锁死/内核错误不再自动重启。\n\n确定继续吗？")
        != QMessageBox::Yes) {
        return;
    }

    QString out, err;
    if (!AdminHelper::runAsRootScript(HealthMonitor::buildKernelDisableScript(), this, &out, &err)) {
        QMessageBox::warning(this, "操作失败", err);
        return;
    }

    QMessageBox::information(this, "已关闭",
        QString("内核级死机检测配置已移除。\n\n")
            + (out.contains("KEXEC_CRASH_LOADED=1") ? "注意：kdump 仍处于装载状态。"
                                                    : "kdump 已卸载。"));
}

void StatusPage::runCmd(const QString &cmd, const QStringList &args,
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

void StatusPage::setLine(int row, const QString &val, const QString &suffix)
{
    if (row < 0 || row >= 12) return;
    const QString text = val + suffix;
    m_labels[row]->setText(text);
    m_lineVals[row] = text;   // 主板画板复用同一份数据
    syncBoard();
}

// ── 折叠分组工具 ──
QWidget *StatusPage::makeCollapsible(const QString &title, QWidget *body, bool collapsed,
                                     QPushButton *&toggle)
{
    auto *wrap = new QWidget();
    auto *lay = new QVBoxLayout(wrap);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(2);

    toggle = new QPushButton();
    toggle->setCursor(Qt::PointingHandCursor);
    // 配色交给全局主题：QPushButton[role="toggle"]（见 theme.cpp）
    toggle->setProperty("role", "toggle");

    body->setVisible(!collapsed);
    toggle->setText(QString("%1  %2").arg(collapsed ? "▸" : "▾", title));

    lay->addWidget(toggle);
    lay->addWidget(body);

    connect(toggle, &QPushButton::clicked, this, [this, body]() {
        const bool open = !body->isVisible();
        body->setVisible(open);
        updateGroupHeaders();
    });
    return wrap;
}

void StatusPage::setGroupOpen(QPushButton *toggle, QWidget *body, bool open)
{
    if (!body || body->isVisible() == open) return;
    body->setVisible(open);
    updateGroupHeaders();
}

void StatusPage::onBoardPartClicked(const QString &id)
{
    if (id.startsWith("gpu"))
        setGroupOpen(m_gpuToggle, m_gpuBody, true);
    else if (id.startsWith("m2") || id.startsWith("sata"))
        setGroupOpen(m_diskToggle, m_diskBody, true);
}

// ── 容量字符串解析（"31.2Gi" / "100G" / "19.58 GiB"） ──
static QPair<double, double> parseSize(const QString &s)
{
    const QString t = s.trimmed();
    static QRegularExpression re(R"(^(\d+(?:\.\d+)?)\s*([KMGT]?i?B?)$)");
    auto m = re.match(t);
    if (!m.hasMatch()) return {-1.0, 1.0};

    const double v = m.captured(1).toDouble();
    const QString u = m.captured(2);
    const double base = u.contains('i') ? 1024.0 : 1000.0;
    double mult = 1.0;
    if (u.startsWith("K"))      mult = base;
    else if (u.startsWith("M")) mult = base * base;
    else if (u.startsWith("G")) mult = base * base * base;
    else if (u.startsWith("T")) mult = base * base * base * base;
    return {v, mult};
}

double StatusPage::parseHumanSize(const QString &s)
{
    auto r = parseSize(s);
    return r.first < 0.0 ? -1.0 : r.first * r.second;
}

double StatusPage::ratioOf(const QString &text)
{
    const QStringList p = text.split(" / ");
    if (p.size() < 2) return -1.0;

    auto a = parseSize(p[0]);
    auto b = parseSize(p[1]);
    if (a.first < 0.0 || b.first <= 0.0) return -1.0;
    // 单位只写一次（如 "19.58 / 31.86 GiB"）时补成同一单位
    if (a.second == 1.0 && b.second != 1.0) a.second = b.second;
    else if (b.second == 1.0 && a.second != 1.0) b.second = a.second;
    return (a.first * a.second) / (b.first * b.second);
}

// ── 把采集到的数据推送到主板画板 ──
void StatusPage::syncBoard()
{
    if (!m_board) return;

    m_board->setBoardInfo(m_lineVals.value(0, "—"), m_lineVals.value(1, "—"),
                          m_lineVals.value(2, "—"));
    m_board->setCpu(m_lineVals.value(3, "—"), m_lineVals.value(9, "—"));
    m_board->setMemory(m_lineVals.value(4, "—"), ratioOf(m_lineVals.value(4, "—")));
    m_board->setSwap(m_lineVals.value(5, "—"), ratioOf(m_lineVals.value(5, "—")));
    m_board->setNetwork(m_lineVals.value(8, "—"));
    m_board->setNvmeTemp(m_lineVals.value(10, "—"));

    QVector<MotherboardWidget::DiskPart> disks;
    for (const auto &d : m_diskRows) {
        MotherboardWidget::DiskPart dp;
        dp.name = d.name; dp.model = d.model; dp.size = d.size;
        dp.used = d.used; dp.mount = d.mount; dp.temp = d.temp;
        dp.nvme = d.nvme; dp.fill = d.fill;
        disks.append(dp);
    }
    m_board->setDisks(disks);

    QVector<MotherboardWidget::GpuPart> gpus;
    for (int i = 0; i < m_gpus.size(); ++i) {
        MotherboardWidget::GpuPart gp;
        gp.name = QString("GPU%1").arg(i);
        gp.model = m_gpus[i].model; gp.slot = m_gpus[i].slot;
        gp.temp  = m_gpus[i].temp;  gp.sclk = m_gpus[i].sclk;
        gp.vram  = m_gpus[i].vram;  gp.fan  = m_gpus[i].fan;
        gp.fill  = ratioOf(m_gpus[i].vram);
        gpus.append(gp);
    }
    m_board->setGpus(gpus);

    updateGroupHeaders();
}

// ── 折叠标题上的摘要：收起时也能一眼看到关键数据 ──
void StatusPage::updateGroupHeaders()
{
    auto chevron = [](QWidget *body) { return (body && body->isVisible()) ? "▾" : "▸"; };

    QString dSum;
    if (m_diskRows.isEmpty()) {
        dSum = "未检测到磁盘";
    } else {
        int hot = -1;
        double usedSum = 0, totalSum = 0;
        for (const auto &d : m_diskRows) {
            const int pos = d.temp.indexOf("°");
            if (pos > 0) hot = qMax(hot, d.temp.left(pos).toInt());
            const QStringList halves = d.used.split(" / ");
            if (halves.size() == 2) {
                usedSum += parseHumanSize(halves[0]);
                totalSum += parseHumanSize(halves[1]);
            }
        }
        dSum = QString("共 %1 块").arg(m_diskRows.size());
        if (hot > 0) dSum += QString(" · 最高 %1°C").arg(hot);
        if (totalSum > 0 && usedSum > 0)
            dSum += QString(" · 已用 %1%").arg(100.0 * usedSum / totalSum, 0, 'f', 1);
    }
    if (m_diskToggle)
        m_diskToggle->setText(QString("%1  磁盘状态  %2").arg(chevron(m_diskBody), dSum));

    QString gSum;
    if (m_gpus.isEmpty())
        gSum = "未检测到显卡";
    else
        gSum = QString("共 %1 块 · %2 · %3").arg(m_gpus.size()).arg(m_gpus[0].model).arg(m_gpus[0].temp);
    if (m_gpuToggle)
        m_gpuToggle->setText(QString("%1  显卡温度  %2").arg(chevron(m_gpuBody), gSum));
}


void StatusPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (!m_hasShown) {
        m_hasShown = true;
        m_timer->start();
        refresh();
    }
}

// ── 获取单块盘的温度 ──

QString StatusPage::smartctlPath() const
{
    QString path = QStandardPaths::findExecutable("smartctl");
    if (!path.isEmpty())
        return path;

    const QStringList candidates = {
        "/usr/sbin/smartctl",
        "/usr/bin/smartctl",
        "/sbin/smartctl",
        "/bin/smartctl",
    };

    for (const QString &candidate : candidates) {
        if (QFile::exists(candidate))
            return candidate;
    }

    return QString();
}

void StatusPage::fetchDiskTemp(const QString &devName, int tableRow)
{
    QString devPath = QString("/dev/%1").arg(devName);
    const QString cacheKey = devName;

    auto *proc = new QProcess();
    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                     proc, [proc, devName, devPath, row = tableRow, cacheKey, this](
                               int, QProcess::ExitStatus) {
        proc->deleteLater();

        QString out = QString::fromUtf8(proc->readAllStandardOutput());
        QString tempStr;

        // NVMe: Temperature: XX Celsius
        static QRegularExpression nvmeRe(R"(Temperature:\s+(\d+)\s+Celsius)");
        auto nm = nvmeRe.match(out);
        if (nm.hasMatch()) {
            tempStr = QString("%1°C").arg(nm.captured(1));
        }

        // ATA: Temperature_Celsius + raw value
        //  194 Temperature_Celsius     0x0022   107   100   000    Old_age   Always   -       45
        //  末尾为温度值，且可能带 (Min/Max …) 后缀
        if (tempStr.isEmpty()) {
            static QRegularExpression ataRe(
                R"(Temperature_Celsius\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+(-?\d+))");
            auto am = ataRe.match(out);
            if (am.hasMatch()) {
                tempStr = QString("%1°C").arg(am.captured(1));
            }
        }

        // SCSI/USB: Current Temperature
        if (tempStr.isEmpty()) {
            static QRegularExpression scsiRe(R"(Current Temperature:\s+(\d+))");
            auto sm = scsiRe.match(out);
            if (sm.hasMatch()) {
                tempStr = QString("%1°C").arg(sm.captured(1));
            }
        }

        if (tempStr.isEmpty()) tempStr = "N/A";

        if (auto *item = m_diskTable->item(row, ColTemp)) {
            item->setText(tempStr);
            // 高温警告
            int degreePos = tempStr.indexOf(QString("°"));
            if (degreePos > 0) {
                int t = tempStr.left(degreePos).toInt();
                if (t > 60)
                    item->setForeground(Theme::bad());
                else if (t > 50)
                    item->setForeground(Theme::warn());
            }
        }
        m_tempCache[cacheKey] = tempStr;

        // 画板上的槽位温度同步
        if (row >= 0 && row < m_diskRows.size()) {
            m_diskRows[row].temp = tempStr;
            syncBoard();
        }
    });
    const QString smartctl = smartctlPath();
    if (smartctl.isEmpty()) {
        m_diskStatus->setText("未找到 smartctl，请先安装 smartmontools");
        if (auto *item = m_diskTable->item(tableRow, ColTemp))
            item->setText("N/A");
        proc->deleteLater();
        return;
    }

    proc->start("sudo", {"-n", smartctl, "-A", devPath});
}

bool StatusPage::hasPasswordlessSmartctl() const
{
    const QString smartctl = smartctlPath();
    if (smartctl.isEmpty())
        return false;

    QProcess check;
    check.start("sudo", {"-n", smartctl, "-V"});
    if (!check.waitForFinished(5000)) return false;
    return check.exitStatus() == QProcess::NormalExit && check.exitCode() == 0;
}

bool StatusPage::setupSmartctlSudo(const QString &password)
{
    const QString smartctl = smartctlPath();
    if (smartctl.isEmpty()) {
        QMessageBox::warning(this, "智能磁盘免密配置失败",
            "未找到 smartctl，请先安装 smartmontools。");
        return false;
    }

    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty()) user = "root";
    QString content = QString("%1 ALL=(root) NOPASSWD: %2\n").arg(user, smartctl);

    auto *tmp = new QTemporaryFile("/tmp/smartctl-sudoers-XXXXXX", this);
    tmp->setAutoRemove(true);
    if (!tmp->open()) return false;
    tmp->write(content.toUtf8());
    tmp->flush();
    QString tmpPath = tmp->fileName();
    tmp->close();

    QString cmd = QString("install -o root -g root -m 0440 '%1' /etc/sudoers.d/smartctl")
                      .arg(tmpPath);

    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start("sudo", {"-S", "-k", "-p", "", "sh", "-c", cmd});
    if (!p.waitForStarted(5000)) return false;
    p.write((password + "\n").toUtf8());
    p.closeWriteChannel();
    if (!p.waitForFinished(15000)) return false;
    QString errOut = QString::fromUtf8(p.readAll()).trimmed();
    bool ok = p.exitCode() == 0;

    // 无论成败都清理临时文件
    QFile::remove(tmpPath);
    delete tmp;

    if (!ok) {
        QMessageBox::warning(this, "智能磁盘免密配置失败",
            QString("无法写入 /etc/sudoers.d/smartctl。\n\n%1").arg(errOut));
        return false;
    }
    m_smartSetupDone = true;
    m_diskStatus->setText("✅ 已配置 smartctl 免密读取");
    return true;
}

void StatusPage::fetchAllTemps()
{
    // 首次：若 sudo -n smartctl 不可用，则询问一次管理员密码并配置免密
    if (!m_smartSetupDone && !m_smartSetupAsked) {
        m_smartSetupAsked = true;

        if (hasPasswordlessSmartctl()) {
            m_smartSetupDone = true; // 已配置过，直接读取
        } else {
            // 推迟到事件循环空闲再弹：本函数由 showEvent → refresh() 同步调用，
            // 在这里直接弹模态框等于"软件刚打开就先索要 root 密码"，
            // 模态循环会挡住首轮渲染，界面还没出来就被对话框盖住。
            QTimer::singleShot(0, this, [this]() {
                bool ok = false;
                const QString password = QInputDialog::getText(
                    this, "首次授权（一次性）",
                    "读取硬盘温度需要调用 smartctl。\n"
                    "请输入管理员(root)密码，将自动配置免密权限（仅一次），\n"
                    "之后每次打开本软件都能直接显示硬盘温度。",
                    QLineEdit::Password, QString(), &ok);
                if (ok) setupSmartctlSudo(password);
                else m_diskStatus->setText("未授权，硬盘温度可能无法读取");
            });
        }
    }

    m_diskStatus->setText("读取温度中…");
    for (int i = 0; i < m_diskTable->rowCount(); ++i) {
        auto *item = m_diskTable->item(i, ColDev);
        if (item) {
            m_diskTable->setItem(i, ColTemp, new QTableWidgetItem("…"));
            fetchDiskTemp(item->text(), i);
        }
    }
}

// ── GPU 温度自动检测（GPU0..GPUx） ──

QString StatusPage::pciSlotOf(const QString &busId)
{
    // nvidia-smi 的 bus_id 形如 "00000000:04:00.0"（8 位 PCI 域），lspci 默认给
    // "04:00.0"。两边都收成"总线:设备.功能"再比 —— 不归一化的话域宽一不同就永远
    // 配不上对，表现就是卡明明列出来了、指标一栏全空。
    const QString s = busId.trimmed().toLower();
    const auto parts = s.split(':');
    if (parts.size() == 3) return parts[1] + ':' + parts[2];
    return s;
}

// nvidia-smi --query-gpu=pci.bus_id,temperature.gpu,fan.speed,
//             clocks.current.graphics,memory.used,memory.total
//       --format=csv,noheader,nounits
// 一行一张卡，形如："00000000:04:00.0, 70, [N/A], 1312, 14385, 16384"。
// 某一项给不了时它回 "[N/A]" 或 "[Not Supported]"：SXM2 形态的 V100 就没有风扇。
QHash<QString, StatusPage::NvMetrics> StatusPage::parseNvidiaSmi(const QString &csv)
{
    QHash<QString, NvMetrics> out;
    const auto lines = csv.split('\n', Qt::SkipEmptyParts);
    for (const auto &line : lines) {
        // 这里不用 SkipEmptyParts：字段为空时要留着占位，
        // 不然后面几列会整体左移，把温度当成显存读
        const auto f = line.split(',');
        if (f.size() < 6) continue;
        // 带中括号的一律当"这张卡给不了这一项"，沿用 sysfs 那条路的写法
        auto val = [](const QString &s) {
            const QString t = s.trimmed();
            return t.startsWith('[') ? QString() : t;
        };
        NvMetrics m;
        const QString temp = val(f[1]);
        m.temp = temp.isEmpty() ? QStringLiteral("N/A") : QString("%1°C").arg(temp);
        const QString fan = val(f[2]);
        m.fan = fan.isEmpty() ? QStringLiteral("—") : QString("%1 RPM").arg(fan);
        const QString clk = val(f[3]);
        m.sclk = clk.isEmpty() ? QStringLiteral("N/A") : QString("~%1 MHz").arg(clk);
        // 显存：nvidia-smi 给的是 MiB。这一列与 sysfs 那条路统一写成 GiB ——
        // 主板画板的使用率是从这个字符串反推的（ratioOf），格式不能随手改
        bool okUsed = false, okTotal = false;
        const double used = val(f[4]).toDouble(&okUsed);
        const double total = val(f[5]).toDouble(&okTotal);
        m.vram = (okUsed && okTotal && total > 0.0)
                     ? QString("%1 / %2 GiB")
                           .arg(used / 1024.0, 0, 'f', 2)
                           .arg(total / 1024.0, 0, 'f', 2)
                     : QStringLiteral("—");
        out.insert(pciSlotOf(f[0]), m);
    }
    return out;
}

void StatusPage::readGpuTemperature(GpuInfo &g)
{
    // 通过 hwmon 按 PCI 槽位段（如 "0000:03:00.0"）匹配
    const QString pciTag = QString("0000:%1").arg(g.slot);
    QDir hwmonDir("/sys/class/hwmon");
    const auto hwmons = hwmonDir.entryList({"hwmon*"}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const auto &h : hwmons) {
        const QString base = QString("/sys/class/hwmon/%1").arg(h);
        QFile nameFile(base + "/name");
        if (!nameFile.open(QIODevice::ReadOnly)) continue;
        const QString name = QString::fromUtf8(nameFile.readAll()).trimmed();
        nameFile.close();
        if (name != "amdgpu" && name != "nvidia") continue;
        (void)name;

        // hwmonN/device -> 0000:xx:xx.x 槽位
        QFileInfo devInfo(base + "/device");
        QString devPath = devInfo.isSymLink()
            ? devInfo.symLinkTarget() : base + "/device";
        if (!devPath.endsWith(pciTag)) continue;

        // 取 temp*_input：优先带 label 的 edge/junction（核心温度）
        QString best;
        const auto temps = QDir(base).entryList({"temp*_input"}, QDir::Files);
        for (const auto &t : temps) {
            QFile f(base + "/" + t);
            if (!f.open(QIODevice::ReadOnly)) continue;
            double v = QString::fromUtf8(f.readAll()).trimmed().toDouble();
            f.close();
            if (v <= 0) continue;

            QString labelPath = t;
            labelPath.replace("_input", "_label");
            QFile lf(base + "/" + labelPath);
            QString label;
            if (lf.open(QIODevice::ReadOnly)) {
                label = QString::fromUtf8(lf.readAll()).trimmed();
                lf.close();
            }
            // edge 或 junction 为核心温度，优先取
            if (label == "edge" || label == "junction") {
                g.temp = QString("%1°C").arg(v / 1000.0, 0, 'f', 0);
            } else if (label.isEmpty() || label.startsWith("temp")) {
                best = QString("%1°C").arg(v / 1000.0, 0, 'f', 0);
            }
        }
        if (g.temp.isEmpty() && !best.isEmpty())
            g.temp = best;
        if (g.temp.isEmpty())
            g.temp = "N/A";

        // 读取 GPU 核心频率（sclk，单位 Hz，转 MHz 显示）
        const auto freqs = QDir(base).entryList({"freq*_input"}, QDir::Files);
        for (const auto &f : freqs) {
            QFile ff(base + "/" + f);
            if (!ff.open(QIODevice::ReadOnly)) continue;
            double hz = QString::fromUtf8(ff.readAll()).trimmed().toDouble();
            ff.close();
            if (hz <= 0) continue;

            QString labelPath = f;
            labelPath.replace("_input", "_label");
            QFile lf2(base + "/" + labelPath);
            QString label;
            if (lf2.open(QIODevice::ReadOnly)) {
                label = QString::fromUtf8(lf2.readAll()).trimmed();
                lf2.close();
            }
            if (label == "sclk") {
                g.sclk = QString("~%1 MHz").arg(hz / 1e6, 0, 'f', 0);
                break;
            }
        }
        if (g.sclk.isEmpty())
            g.sclk = "N/A";

        // 读取风扇转速（RPM，单位转/分）
        const auto fans = QDir(base).entryList({"fan*_input"}, QDir::Files);
        for (const auto &f : fans) {
            QFile ff(base + "/" + f);
            if (!ff.open(QIODevice::ReadOnly)) continue;
            double rpm = QString::fromUtf8(ff.readAll()).trimmed().toDouble();
            ff.close();
            if (rpm > 0) {
                g.fan = QString("%1 RPM").arg(rpm, 0, 'f', 0);
                break;
            }
        }
        if (g.fan.isEmpty())
            g.fan = "—";
        return;
    }
    g.temp = "N/A";
    g.sclk = "N/A";
    g.fan = "—";
}

void StatusPage::checkGpuTools(GpuInfo &g)
{
    // 定位 /sys/class/drm/cardN/device 对应 PCI 槽位
    const QString pciTag = QString("0000:%1").arg(g.slot);
    QDir drmDir("/sys/class/drm");
    const auto cards = drmDir.entryList({"card*"}, QDir::Dirs | QDir::NoDotAndDotDot);
    QString devPath;
    for (const auto &c : cards) {
        // 跳过附带输出接口的目录（cardN-DP-1 等）
        if (c.contains('-')) continue;
        QFileInfo info(QString("/sys/class/drm/%1/device").arg(c));
        if (!info.isSymLink()) continue;
        if (info.symLinkTarget().endsWith(pciTag)) {
            devPath = QString("/sys/class/drm/%1/device").arg(c);
            break;
        }
    }
    if (devPath.isEmpty())
        return;  // 未找到匹配的 drm 设备，视为不可限频

    g.devPath = devPath;

    // 读取显存占用（bytes）
    auto readBytes = [](const QString &p) -> double {
        QFile f(p);
        if (!f.open(QIODevice::ReadOnly)) return -1;
        double v = QString::fromUtf8(f.readAll()).trimmed().toDouble();
        f.close();
        return v;
    };
    double used = readBytes(devPath + "/mem_info_vram_used");
    double total = readBytes(devPath + "/mem_info_vram_total");
    if (used >= 0 && total > 0)
        g.vram = QString("%1 / %2 GiB")
                     .arg(used / 1073741824.0, 0, 'f', 2)
                     .arg(total / 1073741824.0, 0, 'f', 2);
    else
        g.vram = "—";

    // 优先：pp_od_clk_voltage —— 支持直接设 SCLK 上限（“s 1 <max>”）
    if (QFile::exists(devPath + "/pp_od_clk_voltage")) {
        g.hasOd = true;
        g.canLimit = true;
        // OD_SCLK 最大值档作为出厂上限
        QString content;
        QFile od(devPath + "/pp_od_clk_voltage");
        if (od.open(QIODevice::ReadOnly)) {
            content = QString::fromUtf8(od.readAll()).trimmed();
            od.close();
        }
        QRegularExpression mhzRe(R"(OD_SCLK:\s*((?:\d+:\s*\d+Mhz\s*)+))");
        auto m = mhzRe.match(content);
        if (m.hasMatch()) {
            QRegularExpression numRe(R"(\d+Mhz)");
            auto it = numRe.globalMatch(m.captured(1));
            QStringList nums;
            while (it.hasNext()) nums << it.next().captured(0);
            if (!nums.isEmpty())
                g.stockMax = nums.last(); // 如 "2200Mhz"
        }
        return;
    }

    // 一般 amdgpu：power_dpm_force_performance_level + pp_dpm_sclk
    // 用档位集合限频（写 pp_dpm_sclk 仅启用某些档位，从而封顶）
    if (QFile::exists(devPath + "/power_dpm_force_performance_level") &&
        QFile::exists(devPath + "/pp_dpm_sclk")) {
        QString content;
        QFile sclk(devPath + "/pp_dpm_sclk");
        if (sclk.open(QIODevice::ReadOnly)) {
            content = QString::fromUtf8(sclk.readAll()).trimmed();
            sclk.close();
        }
        // 收集带索引的档位行：如 "1: 500Mhz"，跳过 "S:" 深睡眠行
        QRegularExpression lineRe(R"(^\s*(\d+):\s+(\d+)Mhz\s*[\*]?\s*$)",
                                  QRegularExpression::MultilineOption);
        auto it = lineRe.globalMatch(content);
        for (;;) {
            auto m = it.next();
            if (!m.hasMatch()) break;
            g.limitBands << QString("%1:%2").arg(m.captured(1), m.captured(2)) ;
        }
        // stockMax = 最高档 MHz（limitBands 格式 "索引:MHz"）
        int best = 0;
        for (const auto &b : g.limitBands) {
            int v = b.section(':', 1).toInt();
            if (v > best) best = v;
        }
        g.stockMax = QString("%1Mhz").arg(best);
        g.canLimit = !g.limitBands.isEmpty();
        return; // 注意：R9700 档位含 "S:72" S 行被跳过，只剩 500/2350
    }
}

void StatusPage::limitGpuFreq(const GpuInfo &g, const QString &maxMhz)
{
    if (g.devPath.isEmpty()) return;

    QStringList script;
    script << "echo manual > " + g.devPath + "/power_dpm_force_performance_level";

    if (g.hasOd) {
        // OD：设置 SCLK 最大档为给定值
        script << "echo 's 1 " + maxMhz + "' > " + g.devPath + "/pp_od_clk_voltage";
        script << "echo 'c' > " + g.devPath + "/pp_od_clk_voltage";
    } else if (maxMhz.contains(',')) {
        // 档位索引集合（如 "0,1"）：仅启用这些档位
        QString bands = maxMhz;
        script << "echo '" + bands.replace(',', ' ') + "' > " + g.devPath + "/pp_dpm_sclk";
    } else {
        // 按 MHz 上限折算：仅启用 ≤ 上限的档位
        int target = maxMhz.toInt();
        QStringList allowed;
        QRegularExpression idxRe(R"(\d+)");
        for (const auto &b : g.limitBands) {
            // b 形如 "1:500" 或 "2:2350"
            auto mm = idxRe.match(b);
            int idx = 0, mhz = 0;
            if (mm.hasMatch()) {
                idx = mm.captured(0).toInt();
                auto rest = b.mid(mm.capturedEnd(0));
                auto mm2 = idxRe.match(rest);
                if (mm2.hasMatch()) mhz = mm2.captured(0).toInt();
            }
            if (mhz > 0 && mhz <= target)
                allowed << QString::number(idx);
        }
        if (!allowed.isEmpty())
            script << "echo '" + allowed.join(' ') + "' > " + g.devPath + "/pp_dpm_sclk";
    }

    auto *proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [proc, this](int, QProcess::ExitStatus) {
                proc->deleteLater();
                refresh(); // 刷新以反映新频率
            });
    proc->start("pkexec", {"sh", "-c", script.join(" && ")});
}

void StatusPage::resetGpuFreq(const GpuInfo &g)
{
    if (g.devPath.isEmpty()) return;

    QStringList script;
    // 恢复自动调度（不限制）
    script << "echo auto > " + g.devPath + "/power_dpm_force_performance_level";
    if (g.hasOd) {
        // OD 表恢复默认
        script << "echo 'r' > " + g.devPath + "/pp_od_clk_voltage";
        script << "echo 'c' > " + g.devPath + "/pp_od_clk_voltage";
    }

    auto *proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [proc, this](int, QProcess::ExitStatus) {
                proc->deleteLater();
                refresh();
            });
    proc->start("pkexec", {"sh", "-c", script.join(" && ")});
}

void StatusPage::onGpuContextMenu(const QPoint &pos)
{
    int row = m_gpuTable->rowAt(pos.y());
    if (row < 0 || row >= m_gpus.size()) return;

    // 值拷贝而非引用：menu.exec/QInputDialog 的嵌套事件循环中，
    // 定时 refresh() 会重建 m_gpus，引用会悬垂导致崩溃。
    GpuInfo g = m_gpus[row];
    QMenu menu(this);

    QAction *limitAct = menu.addAction("⚙️  编辑频率限制…");
    limitAct->setEnabled(g.canLimit);
    QAction *resetAct = menu.addAction("↩️  恢复默认（不限制）");
    resetAct->setEnabled(g.canLimit);

    menu.addSeparator();
    auto *infoAct = menu.addAction(g.canLimit
        ? QString("支持限制频率（最高 %1）").arg(g.stockMax)
        : "该 GPU 不支持修改频率");
    infoAct->setEnabled(false);

    QAction *chosen = menu.exec(m_gpuTable->viewport()->mapToGlobal(pos));
    if (!chosen) return;

    if (chosen == limitAct) {
        if (g.hasOd) {
            // OD 卡：输入精确上限 MHz
            bool ok = false;
            QString cur = g.stockMax.isEmpty() ? "0" : g.stockMax.mid(0, g.stockMax.size() - 4);
            int base = cur.toInt();
            int max = base > 0 ? base : 3000;
            int val = QInputDialog::getInt(this, "限制 GPU 核心频率",
                QString("%1 (GPU%2) 当前最高 %3\n请输入频率上限 (MHz)：")
                    .arg(g.model).arg(row).arg(g.stockMax),
                max, 100, max, 50, &ok);
            if (ok)
                limitGpuFreq(g, QString::number(val));
        } else if (!g.limitBands.isEmpty()) {
            // 档位卡：下拉选择上限档位
            QStringList items;
            int i = 0;
            for (const auto &b : g.limitBands) {
                int mhz = b.section(':', 1).toInt();
                items << QString("限制到 %1 MHz").arg(mhz);
            }
            items << "恢复默认（不限制）";
            bool ok = false;
            QString pick = QInputDialog::getItem(
                this, "限制 GPU 核心频率",
                QString("%1 (GPU%2) 核心频率档位：\n请选择最低允许的档位（高于它的将被禁用）：")
                    .arg(g.model).arg(row),
                items, 0, false, &ok);
            if (!ok) return;
            if (pick == "恢复默认（不限制）") {
                resetGpuFreq(g);
                return;
            }
            int idx = items.indexOf(pick);
            if (idx >= 0 && idx < g.limitBands.size()) {
                // 只允许 ≤ 所选档位的档位（即只启用 0..idx）
                QStringList allowed;
                QRegularExpression idxRe(R"(\d+)");
                for (int k = 0; k <= idx; ++k) {
                    auto mm = idxRe.match(g.limitBands[k]);
                    if (mm.hasMatch())
                        allowed << mm.captured(0);
                }
                if (!allowed.isEmpty())
                    limitGpuFreq(g, allowed.join(','));
            }
        }
    } else if (chosen == resetAct) {
        resetGpuFreq(g);
    }
}

void StatusPage::fetchGpuTemps()
{
    // 第一步：lspci 列出所有显示控制器
    runCmd("lspci", {}, [this](const QString &out) {
        QList<GpuInfo> gpus;
        const auto lines = out.split('\n');
        for (const auto &l : lines) {
            if (!l.contains("VGA compatible controller") &&
                !l.contains("3D controller") &&
                !l.contains("Display controller"))
                continue;

            QStringList parts = l.split(' ', Qt::SkipEmptyParts);
            if (parts.size() < 2) continue;
            GpuInfo g;
            g.slot = parts[0];           // 如 "03:00.0"
            if (g.slot.endsWith(':')) g.slot.chop(1);

            // 型号：优先取设备描述里最后一个 [..] 括号子串
            QString desc = l.section(' ', 1, -1);
            desc = desc.section(':', 1, -1).trimmed(); // 去掉 controller 分类
            QRegularExpression bracketRe(R"(\[([^\]]+)\])");
            auto it = bracketRe.globalMatch(desc);
            QString bracketed;
            while (it.hasNext()) {
                auto m = it.next();
                QString c = m.captured(1);
                // 跳过供应商代码（形如 AMD/ATI、10de）
                if (!c.contains('/')) bracketed = c;
            }
            if (!bracketed.isEmpty())
                g.model = bracketed;
            else {
                // 去掉厂商前缀与 (rev …)，保留如 "Raphael"
                g.model = desc.remove(QRegularExpression(R"(\([^)]*\))"))
                              .remove(QRegularExpression(R"(Advanced Micro Devices, Inc\.)"))
                              .remove(QRegularExpression(R"(\[[^\]]*\])"))
                              .replace("  ", " ")
                              .trimmed();
                if (g.model.isEmpty()) g.model = desc; // 兜底用原始描述
            }
            gpus.append(g);
        }

        if (gpus.isEmpty()) {
            m_gpus.clear();
            m_gpuTable->setRowCount(1);
            m_gpuTable->setItem(0, 0, new QTableWidgetItem("—"));
            m_gpuTable->setItem(0, 1, new QTableWidgetItem("未检测到独立显卡"));
            m_gpuTable->setItem(0, 2, new QTableWidgetItem("—"));
            m_gpuTable->setItem(0, 3, new QTableWidgetItem("—"));
            m_gpuTable->setItem(0, 4, new QTableWidgetItem("—"));
            m_gpuTable->setItem(0, 5, new QTableWidgetItem("—"));
            m_gpuTable->setItem(0, 6, new QTableWidgetItem("—"));
            setLine(11, "N/A");
            syncBoard();
            return;
        }

        m_gpuTable->setRowCount(gpus.size());
        m_gpus = gpus;
        for (int i = 0; i < gpus.size(); ++i) {
            m_gpuTable->setItem(i, 0, new QTableWidgetItem(QString("GPU%1").arg(i)));
            m_gpuTable->setItem(i, 1, new QTableWidgetItem(gpus[i].model));
            m_gpuTable->setItem(i, 2, new QTableWidgetItem(gpus[i].slot));
            m_gpuTable->setItem(i, 3, new QTableWidgetItem("…"));
            m_gpuTable->setItem(i, 4, new QTableWidgetItem("…"));
            m_gpuTable->setItem(i, 5, new QTableWidgetItem("…"));
            m_gpuTable->setItem(i, 6, new QTableWidgetItem("…"));
        }

        // 第二步：取指标。amdgpu 那类注册了 hwmon 的走 sysfs；NVIDIA 的卡问
        // nvidia-smi（它的 PCI 设备下没有 hwmon，也没有 mem_info_vram_*）。
        // 整轮只起一次 nvidia-smi：单次约 20ms，逐卡起会把这一轮刷新拖成 N 倍。
        // 没装 nvidia-smi、或这张卡不在它的列表里 → 查不到就退回读 sysfs，
        // 所以 AMD 的机器行为一点不变。
        runCmd("nvidia-smi",
               {"--query-gpu=pci.bus_id,temperature.gpu,fan.speed,"
                "clocks.current.graphics,memory.used,memory.total",
                "--format=csv,noheader,nounits"},
               [this, gpus](const QString &smiOut) {
            const QHash<QString, NvMetrics> nv = parseNvidiaSmi(smiOut);
            for (int i = 0; i < gpus.size(); ++i) {
                GpuInfo g = gpus[i];
                const QString key = pciSlotOf(g.slot);
                if (nv.contains(key)) {
                    const NvMetrics &m = nv.value(key);
                    g.temp = m.temp;
                    g.sclk = m.sclk;
                    g.fan  = m.fan;
                    g.vram = m.vram;
                    // 限频不给：canLimit 保持 false。NVIDIA 没有
                    // pp_od_clk_voltage / pp_dpm_sclk 可写，右键菜单里不能摆一个
                    // 做不到的选项（那比没有这个选项更坏）。
                } else {
                    readGpuTemperature(g);
                    checkGpuTools(g); // 期间会读显存
                }
                if (auto *item = m_gpuTable->item(i, 6))
                    item->setText(g.temp);
                if (auto *sclkItem = m_gpuTable->item(i, 3))
                    sclkItem->setText(g.sclk);
                if (auto *fanItem = m_gpuTable->item(i, 5))
                    fanItem->setText(g.fan);
                if (auto *vramItem = m_gpuTable->item(i, 4))
                    vramItem->setText(g.vram);
                if (i == 0)
                    setLine(11, g.temp);
                m_gpus[i] = g;
            }
            syncBoard();   // 主板上的 PCIe 槽位
        });
    });
}

void StatusPage::refresh()
{
    // ───── 系统信息 ─────

    // OS
    runCmd("sh", {"-c", "grep PRETTY_NAME /etc/os-release | cut -d= -f2- | tr -d '\"'"},
           [this](const QString &out) { setLine(0, out); });
    runCmd("uname", {"-r"}, [this](const QString &out) { setLine(1, out); });
    runCmd("uptime", {"-p"}, [this](const QString &out) {
        setLine(2, out.mid(3).trimmed());
    });

    // CPU
    runCmd("sh", {"-c", "cat /proc/stat | head -1"},
           [this](const QString &out) {
        static quint64 prevIdle = 0, prevTotal = 0;
        auto parts = out.split(' ', Qt::SkipEmptyParts);
        if (parts.size() < 5) return;
        quint64 user  = parts[1].toULongLong();
        quint64 nice  = parts[2].toULongLong();
        quint64 sys   = parts[3].toULongLong();
        quint64 idle  = parts[4].toULongLong();
        quint64 total = user + nice + sys + idle;

        if (prevTotal > 0) {
            quint64 dTotal = total - prevTotal;
            quint64 dIdle  = idle  - prevIdle;
            if (dTotal > 0) {
                double pct = 100.0 * (dTotal - dIdle) / dTotal;
                setLine(3, QString("%1%").arg(pct, 0, 'f', 1));
            }
        }
        prevIdle   = idle;
        prevTotal  = total;
    });

    // Memory
    runCmd("free", {"-h"}, [this](const QString &out) {
        auto lines = out.split('\n');
        if (lines.size() >= 2) {
            auto p = lines[1].split(QRegularExpression("\\s+"));
            if (p.size() >= 3) setLine(4, QString("%1 / %2").arg(p[2], p[1]));
        }
        if (lines.size() >= 3) {
            auto p = lines[2].split(QRegularExpression("\\s+"));
            if (p.size() >= 3) setLine(5, QString("%1 / %2").arg(p[2], p[1]));
        }
    });

    // Root & home
    auto dfLine = [this](int row, const QString &mnt) {
        runCmd("df", {"-h", mnt}, [this, row](const QString &out) {
            auto lines = out.split('\n');
            if (lines.size() < 2) return;
            auto p = lines[1].split(QRegularExpression("\\s+"));
            if (p.size() >= 4)
                setLine(row, QString("%1 / %2").arg(p[2], p[1]));
        });
    };
    dfLine(6, "/");
    dfLine(7, "/home");

    // Network
    runCmd("sh", {"-c", "ip -4 -o addr show | grep -v lo | awk '{print $4}' | head -1"},
           [this](const QString &out) {
               setLine(8, out.isEmpty() ? "无连接" : out);
           });

    // CPU temperature
    runCmd("sh", {"-c", "sensors -j 2>/dev/null | grep -oP '\"temp\\d+_input\":\\s*[\\d.]+' | head -1"},
           [this](const QString &out) {
               auto parts = out.split(':');
               if (parts.size() == 2)
                   setLine(9, QString("%1°C").arg(parts[1].trimmed().toDouble(), 0, 'f', 1));
               else
                   setLine(9, "N/A");
           });

    // NVMe temp via sensors
    runCmd("sh", {"-c", "sensors 2>/dev/null | grep 'Composite' | awk '{print $2}' | head -1"},
           [this](const QString &out) {
               QString v = out.trimmed();
               v.remove('+');   // sensors 形如 "+43.9°C"
               if (!v.isEmpty())
                   setLine(10, v.contains("°") ? v : QString("%1°C").arg(v));
               else
                   setLine(10, "N/A");
           });

    // GPU temp（概览行取第一块可用 GPU）
    fetchGpuTemps();

    // ───── 磁盘监控 ─────

    m_diskStatus->setText("正在检测磁盘…");

    runCmd("lsblk", {"-J", "-o", "NAME,SIZE,TYPE,MODEL,MOUNTPOINT"},
           [this](const QString &out) {
        QJsonParseError err;
        auto doc = QJsonDocument::fromJson(out.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError) {
            m_diskStatus->setText("磁盘检测失败");
            return;
        }

        // 只收集 type=disk 的顶层设备
        struct DiskInfo { QString name, size, model, mount; };
        QVector<DiskInfo> disks;
        std::function<void(const QJsonArray &)> collectDisks;
        collectDisks = [&](const QJsonArray &arr) {
            for (const auto &val : arr) {
                auto obj = val.toObject();
                if (obj.value("type").toString() == "disk") {
                    DiskInfo d;
                    d.name  = obj.value("name").toString();
                    d.size  = obj.value("size").toString();
                    d.model = obj.value("model").toString().trimmed();
                    // 收集子分区的挂载点
                    QStringList mounts;
                    std::function<void(const QJsonArray &)> collectMounts;
                    collectMounts = [&](const QJsonArray &children) {
                        for (const auto &c : children) {
                            auto co = c.toObject();
                            auto mnt = co.value("mountpoint");
                            if (!mnt.isNull() && !mnt.toString().isEmpty())
                                mounts << mnt.toString();
                            auto grand = co.value("children").toArray();
                            if (!grand.isEmpty()) collectMounts(grand);
                        }
                    };
                    auto children = obj.value("children").toArray();
                    if (!children.isEmpty()) collectMounts(children);
                    d.mount = mounts.isEmpty() ? "" : mounts.join(", ");
                    disks.append(d);
                }
                auto children = obj.value("children").toArray();
                if (!children.isEmpty()) collectDisks(children);
            }
        };
        collectDisks(doc.object().value("blockdevices").toArray());

        // 填充表格
        m_diskTable->setRowCount(disks.size());
        for (int i = 0; i < disks.size(); ++i) {
            const auto &d = disks[i];
            m_diskTable->setItem(i, ColDev,   new QTableWidgetItem(d.name));
            m_diskTable->setItem(i, ColModel, new QTableWidgetItem(d.model.isEmpty() ? "—" : d.model));
            // 优先复用缓存的温度，避免每次刷新清空
            m_diskTable->setItem(i, ColTemp,  new QTableWidgetItem(
                m_tempCache.value(d.name, "…")));
            m_diskTable->setItem(i, ColSize,  new QTableWidgetItem(d.size));

            // 已用空间 / 挂载点：用 df 取
            QString mountPath = d.mount;
            m_diskTable->setItem(i, ColUsed,  new QTableWidgetItem(
                mountPath.isEmpty() ? "未挂载" : "…"));
            m_diskTable->setItem(i, ColMount, new QTableWidgetItem(
                mountPath.isEmpty() ? "—" : mountPath));
        }

        // 同步一份给主板画板（画板上的 M.2 / SATA 槽位）
        m_diskRows.clear();
        for (const auto &d : disks) {
            DiskRow row;
            row.name  = d.name;
            row.model = d.model;
            row.size  = d.size;
            row.mount = d.mount;
            row.nvme  = d.name.startsWith("nvme");
            row.temp  = m_tempCache.value(d.name, "…");
            row.used  = d.mount.isEmpty() ? "未挂载" : "…";
            row.fill  = -1.0;
            m_diskRows.append(row);
        }
        syncBoard();

        m_diskStatus->setText(QString("共 %1 块物理磁盘").arg(disks.size()));

        // 首次检测到磁盘后自动读取一次温度（含一次性免密授权）
        if (!m_disksInited) {
            m_disksInited = true;
            fetchAllTemps();
        }

        // 已用空间：定时刷新（df 轻量，不需要 root）
        for (int i = 0; i < disks.size(); ++i) {
            const auto &d = disks[i];
            if (!d.mount.isEmpty()) {
                QStringList mountParts = d.mount.split(", ");
                for (const auto &mp : mountParts) {
                    if (!mp.isEmpty()) {
                        runCmd("df", {"-h", mp}, [this, i, mp](const QString &dfOut) {
                            auto lines = dfOut.split('\n');
                            if (lines.size() < 2) return;
                            auto p = lines[1].split(QRegularExpression("\\s+"));
                            if (p.size() >= 4) {
                                const QString txt = QString("%1 / %2").arg(p[2], p[1]);
                                m_diskTable->setItem(i, ColUsed, new QTableWidgetItem(txt));
                                if (i < m_diskRows.size()) {
                                    m_diskRows[i].used = txt;
                                    m_diskRows[i].fill = ratioOf(txt);
                                    syncBoard();
                                }
                            }
                        });
                        break;
                    }
                }
            }
        }
    });
}
