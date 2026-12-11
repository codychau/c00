#include <QApplication>
#include <QAbstractButton>
#include <QCoreApplication>
#include <QFileInfo>
#include <QLockFile>
#include <QMessageBox>
#include <QTimer>
#include <QDir>
#include <QString>

#include <csignal>
#include <cstdio>

#include "containerdetect.h"
#include "mainwindow.h"
#include "theme.h"
#include "healthmonitor.h"
#include "portalservice.h"
#include "portalwebserver.h"

namespace {

volatile std::sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }

void printUsage()
{
    std::printf(
        "用法：server-toolbox [选项]\n"
        "  （不带选项）            打开图形界面\n"
        "  --daemon                 不启动界面，只跑「服务门户」网页版\n"
        "                           （不需要 DISPLAY；适合 systemd / 容器里当服务跑）\n"
        "  --config <文件>          用指定的 portal.toml 当门户卡片配置\n"
        "                           （--daemon 与界面模式都认；默认 ~/.config/ServerToolbox/portal.toml）\n"
        "  --health-daemon          健康监控守护（内部用，配合 --health-config）\n"
        "  --reboot / --force-reboot 重启（优雅 / 强制）\n"
        "  -h, --help               显示这段说明\n"
        "\n"
        "daemon 模式下网页版的行为与界面里那套完全一致（同一份 PortalData /\n"
        "PortalWebServer）：卡片、排序、动作按钮、密码校验、DSH token 都在，\n"
        "只是没有图形界面本身（改卡片就改 portal.toml）。\n");
}

// 只跑门户网页的守护模式：一个 QWidget 都不建，所以不需要 DISPLAY。
// 数据层与网页版复用界面那套（PortalData + PortalWebServer），行为一致；
// 配置从 --config 给的文件读，卡片、排序、动作都在那个文件里。
class PortalDaemon : public QObject
{
public:
    explicit PortalDaemon(const QString &configPath)
        : m_data(configPath), m_web(&m_data) {}

    bool start()
    {
        const QString path = m_data.store().path();
        std::fprintf(stderr, "portal daemon: 配置 %s%s\n", qPrintable(path),
                     QFileInfo::exists(path) ? "" : "（不存在，按默认值启动；保存时会创建）");

        // 先刷一次：日志里直接能看出配置生效了没有、机器上有多少个端口
        m_data.refresh(false);
        std::fprintf(stderr, "portal daemon: 扫到 %d 个监听端口 / %d 张卡片\n",
                     int(m_data.listeners().size()), int(m_data.cards().size()));

        if (!m_data.store().webEnabled()) {
            std::fprintf(stderr, "portal daemon: 配置里 [web] enabled = false，"
                                 "按配置不启动网页版；改完重启本进程\n");
            return false;
        }

        m_web.start(m_data.store().webPort());   // 端口被占会自己每 5 秒重试
        report();

        QObject::connect(&m_tick, &QTimer::timeout, this, [this]() { report(); });
        m_tick.start(3000);
        return true;
    }

private:
    // 只在状态变化时打日志（起了 / 端口被占），别每 3 秒刷一遍
    void report()
    {
        const bool up = m_web.isListening();
        const QString err = m_web.lastError();
        if (up && !m_wasUp) {
            std::fprintf(stderr, "portal daemon: 已监听 %s（%d 张卡片）\n",
                         qPrintable(m_web.url()), int(m_data.cards().size()));
        } else if (!up && err != m_lastErr) {
            std::fprintf(stderr, "portal daemon: 端口 %d 还没起来：%s（每 5 秒重试）\n",
                         int(m_data.store().webPort()), qPrintable(err));
        }
        m_wasUp = up;
        m_lastErr = err;
    }

    PortalData m_data;
    PortalWebServer m_web;
    QTimer m_tick;
    bool m_wasUp = false;
    QString m_lastErr;
};

} // namespace

int main(int argc, char *argv[])
{
    bool healthDaemon = false;
    bool portalDaemon = false;
    bool forceReboot = false;
    bool gracefulReboot = false;
    bool wantHelp = false;
    QString healthConfig;
    QString portalConfig;

    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == "--health-daemon") {
            healthDaemon = true;
        } else if (arg == "--health-config" && i + 1 < argc) {
            healthConfig = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == "--daemon") {
            portalDaemon = true;
        } else if ((arg == "--config" || arg == "--portal-config") && i + 1 < argc) {
            portalConfig = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == "--force-reboot") {
            forceReboot = true;
        } else if (arg == "--reboot") {
            gracefulReboot = true;
        } else if (arg == "-h" || arg == "--help") {
            wantHelp = true;
        }
    }

    if (wantHelp) {
        printUsage();
        return 0;
    }

    if (forceReboot) {
        HealthMonitor monitor;
        return monitor.forceKernelReboot() ? 0 : 1;
    }

    if (gracefulReboot) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName("ServerToolbox");

        HealthMonitor monitor;
        monitor.performReboot(false);

        // 优雅重启未生效时，performReboot 会在 15 秒后触发内核级兜底。
        QTimer::singleShot(22000, &app, &QCoreApplication::quit);
        return app.exec();
    }

    if (healthDaemon) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName("ServerToolbox");

        QLockFile lock(QDir::tempPath() + "/servertoolbox-health.lock");
        if (!lock.tryLock(0))
            return 0;

        HealthMonitor monitor(healthConfig);
        monitor.start();
        return app.exec();
    }

    // ── 门户网页守护：没有界面，只有网页版 ──
    if (portalDaemon) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName("ServerToolbox");

        // 没有界面可弹，容器这事就写进日志：卡片数据来自容器自己的端口扫描，
        // 不是宿主机的，跑 `--daemon` 的人得看得见这句话
        const Container::Info ci = Container::detect();
        if (ci.inContainer)
            std::fprintf(stderr, "portal daemon: 检测到容器环境（%s），"
                                 "卡片里的端口与进程是容器自己的，不是宿主机的\n",
                         qPrintable(ci.runtime));

        std::signal(SIGTERM, onSignal);
        std::signal(SIGINT, onSignal);

        PortalDaemon daemon(portalConfig);
        if (!daemon.start()) return 1;

        QTimer guard;
        QObject::connect(&guard, &QTimer::timeout, []() {
            if (g_stop) {
                std::fprintf(stderr, "portal daemon: 收到退出信号，正在关闭\n");
                QCoreApplication::quit();
            }
        });
        guard.start(300);
        return app.exec();
    }

    QApplication app(argc, argv);
    QApplication::setApplicationName("ServerToolbox");

    // 全局主题（深色机房控制台）。颜色只定义在 theme.h，
    // 页面里不要再写 setStyleSheet 设颜色；需要层级请打 role 属性：
    //     w->setProperty("role", "mute");   // 见 theme.cpp 模板末尾的 QLabel[role=...]
    app.setStyleSheet(Theme::globalStyleSheet());

    MainWindow w(portalConfig);
    w.show();

    // 容器里跑必然有功能失效，而且失效得没有痕迹：读到的磁盘、进程、端口是
    // 容器的不是宿主机的（实测容器里 /proc/mounts 的根是 overlay，宿主的
    // / 与 /boot 不在表里，NAS 页一度把承载根分区的那块盘当成可选分区摆了出来）。
    // 所以启动时说一次。排在 w.show() 之后 + singleShot(0)：窗口先站好，
    // 弹窗作为它的从属窗，不会浮在一个还没画出来的窗口上面。
    {
        const Container::Info ci = Container::detect();
        if (ci.inContainer) {
            // offscreen（无头自检、自动化跑一把）时没人看得见这个弹窗，弹了只会
            // 把主循环卡在一个看不见的模态框里 —— 那种场合写进 stderr。
            if (QApplication::platformName() == QLatin1String("offscreen")) {
                std::fprintf(stderr, "检测到容器环境（%s）：容器环境下部分功能将无法正常使用\n"
                                     "%s\n", qPrintable(ci.runtime),
                             qPrintable(ci.detailText()));
            } else {
                QTimer::singleShot(0, &w, [&w, ci]() {
                    QMessageBox box(QMessageBox::Warning,
                                    QString::fromUtf8("检测到容器环境（%1）").arg(ci.runtime),
                                    QString::fromUtf8("容器环境下部分功能将无法正常使用"),
                                    QMessageBox::Ok, &w);
                    box.setInformativeText(ci.detailText());
                    box.setDetailedText(ci.evidenceText());
                    box.button(QMessageBox::Ok)->setText(QString::fromUtf8("知道了"));
                    // 「显示详情」那颗是 ActionRole 按钮、不在 StandardButton 里，
                    // 而且没加载翻译时 Qt 给的是英文 "Show Details…" —— 一屏中文里
                    // 蹦出个英文按钮，按剩下的非「知道了」按钮找出来改写成中文。
                    for (QAbstractButton *b : box.buttons()) {
                        if (b == box.button(QMessageBox::Ok)) continue;
                        b->setText(QString::fromUtf8("显示判定依据"));
                    }
                    box.exec();
                });
            }
        }
    }

    return app.exec();
}
