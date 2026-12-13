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
        m_data.refresh(false);
        std::fprintf(stderr, "portal daemon: 扫到 %d 个监听端口 / %d 张卡片\n",
                     int(m_data.listeners().size()), int(m_data.cards().size()));
        if (!m_data.store().webEnabled()) {
            std::fprintf(stderr, "portal daemon: 配置里 [web] enabled = false，"
                                 "按配置不启动网页版；改完重启本进程\n");
            return false;
        }
        m_web.start(m_data.store().webPort());
        report();
        QObject::connect(&m_tick, &QTimer::timeout, this, [this]() { report(); });
        m_tick.start(3000);
        return true;
    }
private:
    // 只在状态变化时打日志（起了 / 端口被占），别每 3 秒刷一遍。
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
    if (portalDaemon) {
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName("ServerToolbox");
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
    app.setStyleSheet(Theme::globalStyleSheet());
    MainWindow w(portalConfig);
    w.show();
    {
        const Container::Info ci = Container::detect();
        if (ci.inContainer) {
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
