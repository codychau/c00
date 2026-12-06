#include "adminhelper.h"

#include <QProcess>
#include <QInputDialog>
#include <QLineEdit>

namespace {

bool passwordlessSudoWorks()
{
    QProcess p;
    p.start("sudo", {"-n", "true"});
    if (!p.waitForFinished(2000)) {
        p.kill();
        p.waitForFinished(500);
        return false;
    }
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

}

bool AdminHelper::passwordlessSudoAvailable()
{
    return passwordlessSudoWorks();
}

bool AdminHelper::isAuthFailure(const QString &err)
{
    // 英文那几句是 locale 没翻译时的原话。**中文 locale 下 sudo 说的是另一套**
    // （本机实测："对不起，请重试。" / "sudo: 未提供密码" / "sudo: 1 次错误密码尝试"），
    // 只认英文就等于在中文机器上漏判 —— 提权失败时界面只会报"退出码 1"。
    return err.contains("incorrect password", Qt::CaseInsensitive)
        || err.contains("Sorry, try again", Qt::CaseInsensitive)
        || err.contains("a password is required", Qt::CaseInsensitive)
        || err.contains("no password was provided", Qt::CaseInsensitive)
        || err.contains(QString::fromUtf8("错误密码尝试"))
        || err.contains(QString::fromUtf8("未提供密码"))
        || err.contains(QString::fromUtf8("需要密码"))
        || err.contains(QString::fromUtf8("请重试"));
}

AdminHelper::PrivPrompt AdminHelper::promptSudoPassword(QWidget *parent,
                                                         const QString &title,
                                                         QString *pw)
{
    // 免密（sudo -n 直接过）就不问 —— 已经能免密的人还弹框，那一格是白填的。
    if (passwordlessSudoAvailable()) { if (pw) *pw = QString(); return PrivPrompt::Proceed; }
    bool ok = false;
    const QString text = QInputDialog::getText(parent, QString::fromUtf8("提权密码"),
        // \n\n 是字符串里的换行（想让"将要跑什么"和"要密码"分行，只能靠转义，
        // 不能靠源码里的换行 —— 那会把字面量截断）。
        QString::fromUtf8("%1\n\n需要 root 权限（sudo，密码是你自己的）。"
                          "这一条不靠桌面的授权 agent：机器上没有 polkit 的 agent 时，"
                          "pkexec 会直接失败在 /dev/tty 上。").arg(title),
        QLineEdit::Password, QString(), &ok);
    if (!ok) return PrivPrompt::Cancelled;
    if (text.isEmpty()) return PrivPrompt::EmptyPassword;
    if (pw) *pw = text;
    return PrivPrompt::Proceed;
}

bool AdminHelper::runAsRootScriptWithPassword(const QString &script, const QString &password,
                                              QString *output, QString *error)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.start("sudo", {"-S", "-p", "", "bash", "-c", script});

    if (!p.waitForStarted(5000)) {
        if (error) *error = QString("无法启动 sudo：%1").arg(p.errorString());
        return false;
    }

    if (!password.isEmpty())
        p.write((password + "\n").toUtf8());
    p.closeWriteChannel();

    if (!p.waitForFinished(120000)) {
        p.kill();
        p.waitForFinished(500);
        if (error) *error = "执行超时";
        return false;
    }

    const QString out = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();

    if (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
        if (output) *output = out;
        return true;
    }

    if (error) *error = err.isEmpty() ? out : err;
    return false;
}

bool AdminHelper::runAsRootScript(const QString &script, QWidget *parent,
                                  QString *output, QString *error)
{
    if (passwordlessSudoWorks())
        return runAsRootScriptWithPassword(script, QString(), output, error);

    QString lastError;
    for (int attempt = 0; attempt < 3; ++attempt) {
        bool ok = false;
        const QString prompt = attempt == 0 ? QString("请输入管理员密码：")
                                            : QString("密码错误，请重新输入：");
        const QString password = QInputDialog::getText(parent, "管理员权限", prompt,
                                                       QLineEdit::Password, QString(), &ok);
        if (!ok) {
            if (error) *error = "已取消";
            return false;
        }

        if (runAsRootScriptWithPassword(script, password, output, &lastError))
            return true;

        if (!isAuthFailure(lastError)) {
            if (error) *error = lastError;
            return false;
        }
    }

    if (error) *error = lastError.isEmpty() ? QString("认证失败") : lastError;
    return false;
}
