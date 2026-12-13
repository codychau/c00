#ifndef ADMINHELPER_H
#define ADMINHELPER_H
#include <QString>
class QWidget;
namespace AdminHelper {
bool passwordlessSudoAvailable();
bool isAuthFailure(const QString &error);
bool runAsRootScriptWithPassword(const QString &script, const QString &password,
                                 QString *output = nullptr, QString *error = nullptr);
bool runAsRootScript(const QString &script, QWidget *parent,
                     QString *output = nullptr, QString *error = nullptr);
// 提权密码的弹框（sudo -S 用）。三个页面共用这一条判据：免密机器不弹框、取消不跑、 空密码不跑。
enum class PrivPrompt { Proceed, Cancelled, EmptyPassword };
PrivPrompt promptSudoPassword(QWidget *parent, const QString &title, QString *pw);
}
#endif // ADMINHELPER_H
