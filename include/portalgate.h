#ifndef PORTALGATE_H
#define PORTALGATE_H
#include <QString>
// 需要"输密码换 token"的卡片（目前是 DSH Web GUI） DSH 的访问地址是 `…/?token=…`，token 每次启动都会变。
namespace Gate {
struct TokenInfo
{
    bool ok = false;
    QString token;
    QString mask;
    int len = 0;
    QString error;
};
// 读 DSH 的 token：先看 DSH 自己的日志（最后一次启动打印的那条）， 读不到再看门户留的 dsh.token。与端口无关。
TokenInfo token();
// token 走哪个查询参数（DSH 是 ?token=）。只有一处定义， 拼地址和删旧参数的代码都用它，别各写各的字符串。
QString tokenQuery();
// 校验宿主上的登录密码。
bool verifyPassword(const QString &user, const QString &password, QString *error,
                    const QString &shadowPath = QString(),
                    const QString &htpasswdPath = QString());
// 纯函数：crypt(3) 比对（支持 $6$ SHA-512 / $5$ / $1$）。探针直接测它。
bool cryptMatches(const QString &hash, const QString &password);
// "/host" 前缀优先（应用跑在容器里时宿主根在 /host），否则用原路径。
QString hostPath(const QString &absPath);
} // namespace Gate
#endif // PORTALGATE_H
