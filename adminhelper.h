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

// 提权密码的弹框（sudo -S 用）。三个页面共用这一条判据：免密机器不弹框、取消不跑、
// 空密码不跑。**返回枚举而不是 bool**，因为"取消"与"格子空着"是两件事，调用方要给
// 不同的说法（NAS 页那一句"免密的机器不会走到这一格"只适合空密码，不适合取消）。
enum class PrivPrompt { Proceed, Cancelled, EmptyPassword };
PrivPrompt promptSudoPassword(QWidget *parent, const QString &title, QString *pw);

}

#endif // ADMINHELPER_H
