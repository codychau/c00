#include "displaydetect.h"
#include <QProcess>
#include <QStandardPaths>
#include <dirent.h>
#include <unistd.h>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QGuiApplication>
#include <QScreen>
#include <QRegularExpression>

// 跑一条命令取 stdout；不存在或超时返回空串。
static QString capture(const QString &prog, const QStringList &args)
{
    if (QStandardPaths::findExecutable(prog).isEmpty()) return QString();
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(prog, args);
    if (!p.waitForStarted(2000) || !p.waitForFinished(3000)) return QString();
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

// 顶层 JSON 数组里的 width/height: 取面积最大的显示器。
static bool jsonSize(const QString &out, int &w, int &h)
{
    const auto doc = QJsonDocument::fromJson(out.toUtf8());
    if (!doc.isArray()) return false;
    int bestW = 0, bestH = 0;
    for (const auto &v : doc.array()) {
        const QJsonObject o = v.toObject();
        const int cw = o.value("width").toInt();
        const int ch = o.value("height").toInt();
        if (cw > 0 && ch > 0 && cw * ch > bestW * bestH) { bestW = cw; bestH = ch; }
    }
    if (bestW <= 0) return false;
    w = bestW; h = bestH;
    return true;
}

// sway get_outputs: output 节点的 rect。
static bool swayRectSize(const QString &out, int &w, int &h)
{
    const auto doc = QJsonDocument::fromJson(out.toUtf8());
    if (!doc.isArray()) return false;
    int bestW = 0, bestH = 0;
    for (const auto &v : doc.array()) {
        const QJsonObject o = v.toObject();
        if (o.value("type").toString() != "output") continue;
        const QJsonObject r = o.value("rect").toObject();
        const int cw = r.value("width").toInt(), ch = r.value("height").toInt();
        if (cw > 0 && ch > 0 && cw * ch > bestW * bestH) { bestW = cw; bestH = ch; }
    }
    if (bestW <= 0) return false;
    w = bestW; h = bestH;
    return true;
}

// sway IPC socket: SWAYSOCK，否则扫 /run/user/<uid>/sway-ipc.*.sock。
static QString swaySocket()
{
    const QString env = qEnvironmentVariable("SWAYSOCK");
    if (!env.isEmpty()) return env;
    QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtime.isEmpty()) runtime = QString("/run/user/%1").arg(getuid());
    DIR *d = opendir(runtime.toLocal8Bit().constData());
    if (!d) return QString();
    QString best;
    while (const dirent *e = readdir(d)) {
        const QString name = QString::fromUtf8(e->d_name);
        if (name.startsWith("sway-ipc.") && name.endsWith(".sock")) best = runtime + "/" + name;
    }
    closedir(d);
    return best;
}

QSize detectDesktopResolution(QString *source)
{
    int w = 0, h = 0;
    QString src;

    const QString sock = swaySocket();
    if (!sock.isEmpty()) {
        if (jsonSize(capture("swaymsg", { "-s", sock, "-t", "get_monitors" }), w, h))
            src = "sway";
        else if (swayRectSize(capture("swaymsg", { "-s", sock, "-t", "get_outputs" }), w, h))
            src = "sway";
    }
    if (w <= 0 && qEnvironmentVariableIsSet("NIRI_SOCKET")) {
        QRegularExpression re(R"(Current mode:\s*(\d+)x(\d+))");
        const auto m = re.match(capture("niri", { "msg", "outputs" }));
        if (m.hasMatch()) { w = m.captured(1).toInt(); h = m.captured(2).toInt(); src = "niri"; }
    }
    if (w <= 0 && qEnvironmentVariableIsSet("HYPRLAND_INSTANCE_SIGNATURE")) {
        if (jsonSize(capture("hyprctl", { "monitors", "-j" }), w, h)) {
            src = "hyprland";
        } else {
            QRegularExpression re(R"(Resolution:\s*(\d+)x(\d+))");
            const auto m = re.match(capture("hyprctl", { "monitors" }));
            if (m.hasMatch()) { w = m.captured(1).toInt(); h = m.captured(2).toInt(); src = "hyprland"; }
        }
    }
    if (w <= 0 && !qEnvironmentVariable("DISPLAY").isEmpty()) {
        QRegularExpression re(R"(\s(\d+)x(\d+)\s+[\d.]+\*+)");
        const auto m = re.match(capture("xrandr", { "--query" }));
        if (m.hasMatch()) { w = m.captured(1).toInt(); h = m.captured(2).toInt(); src = "xrandr"; }
    }
    if (w <= 0 || h <= 0) {
        const QScreen *scr = QGuiApplication::instance() ? QGuiApplication::primaryScreen() : nullptr;
        if (scr) {
            const QString plat = QGuiApplication::platformName();
            if (plat != "offscreen" && plat != "minimal") {
                const QRect g = scr->geometry();
                if (g.width() > 0 && g.height() > 0) { w = g.width(); h = g.height(); src = "qt"; }
            }
        }
    }
    if (source) *source = src;
    return QSize(w, h);
}
