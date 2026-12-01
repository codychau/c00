#ifndef PORTALGATE_H
#define PORTALGATE_H

#include <QString>

// ─────────────────────────────────────────────────────────────
//  需要"输密码换 token"的卡片（目前是 DSH Web GUI）
//
//  DSH 的访问地址是 `…/?token=…`，token 每次启动都会变，让用户去日志里翻是
//  不现实的。原来 nginx 门户的做法是：
//    打码 token 显示在卡片上（明文接口）
//    卡片上点「解锁」 → 输本用户登录密码 → nginx 用 htpasswd 校验 → 返回完整 token
//    解锁后「打开」直接带 token
//  这里把同一套逻辑搬进工具箱：密码由工具箱自己校验（宿主 /etc/shadow，
//  退而求其次用门户那份 htpasswd），token 从 DSH 自己的日志/门户 token 文件读。
//  密码与 token 都只在内存里过一遍，不落盘、不进 URL 历史之外的地方。
//
//  这一层**不知道端口**：端口属于配置（portal.toml 的 [gate] port，默认跟
//  端口表里的 DSH Web GUI 走），由调用方判断"哪张卡片要 token"。
//  这样 DSH 换端口不用改这里，更不用重新编译。
// ─────────────────────────────────────────────────────────────
namespace Gate {

struct TokenInfo
{
    bool ok = false;
    QString token;
    QString mask;      // 前 4 + •••• + 后 4
    int len = 0;
    QString error;     // 取不到时的人话
};

// 读 DSH 的 token：先看 DSH 自己的日志（最后一次启动打印的那条），
// 读不到再看门户留的 dsh.token。与端口无关。
TokenInfo token();

// token 走哪个查询参数（DSH 是 ?token=）。只有一处定义，
// 拼地址和删旧参数的代码都用它，别各写各的字符串。
QString tokenQuery();

// 校验宿主上的登录密码。顺序：
//   ① /host/etc/shadow（root 可读，"当前密码"永远是最新的）
//   ② 门户的 htpasswd（.dshpasswd，"cody:$6$…"），shadow 读不到时兜底
// shadowPath / htpasswdPath 为空 = 用内置位置；探针可传临时文件。
bool verifyPassword(const QString &user, const QString &password, QString *error,
                    const QString &shadowPath = QString(),
                    const QString &htpasswdPath = QString());

// 纯函数：crypt(3) 比对（支持 $6$ SHA-512 / $5$ / $1$）。探针直接测它。
bool cryptMatches(const QString &hash, const QString &password);

// "/host" 前缀优先（应用跑在容器里时宿主根在 /host），否则用原路径
QString hostPath(const QString &absPath);

} // namespace Gate

#endif // PORTALGATE_H
