#ifndef PORTALACTIONS_H
#define PORTALACTIONS_H
#include <QString>
// 门户里的"动作卡片"（特殊卡片）执行层 · IPMI 电源管理：走本机 bmc-ctl.py（127.0.0.1:8093）。
namespace PortalAct {
// 这台机器到底有没有 IPMI：探测结果决定"IPMI 卡片能不能选"。公开分发的版本不能假设对方是服务器 —— 没有 IPMI 就不该让用户选到这些卡片。
struct IpmiEnv
{
    bool    ok = false;
    bool    authorized = false;
    QString name;
    QString reason;
};
const IpmiEnv &ipmiEnv();
bool isDestructive(const QString &kind);
bool ipmiActionNeedsAuth(const QString &verb);
// 读 IPMI 状态，summary 是给人看的一句话（"电源 on · 8 个风扇"）。
bool ipmiStatus(QString *summary, QString *error, int timeoutMs = 6000);
// 读风扇 / 功耗配置（ThermalProfile、FanSpeedOffset、CustomMinimumFanSpeed） fansText 例："风扇档。
bool ipmiCfg(QString *fansText, QString *powerText, QString *error, int timeoutMs = 20000);
// 风扇档 / 最低转速 / ThermalProfile。mode: 0..3，pct: 25..100。
bool ipmiSetFans(int mode, QString *error, int timeoutMs = 15000);
bool ipmiSetMinFan(int pct, QString *error, int timeoutMs = 15000);
bool ipmiSetProfile(int mode, QString *error, int timeoutMs = 15000);
// verb: on / off / cycle / identify-on / identify-off。
bool ipmiAction(const QString &verb, QString *error, int timeoutMs = 15000);
// kind: "poweroff" / "reboot"。
bool hostAction(const QString &kind, QString *error, int timeoutMs = 6000);
} // namespace PortalAct
#endif // PORTALACTIONS_H
