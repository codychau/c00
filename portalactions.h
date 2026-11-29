#ifndef PORTALACTIONS_H
#define PORTALACTIONS_H

#include <QString>

// ─────────────────────────────────────────────────────────────
//  门户里的"动作卡片"（特殊卡片）执行层
//
//  · IPMI 电源管理：走本机 bmc-ctl.py（127.0.0.1:8093），和旧门户同一条链：
//      GET  /bmc/status          读状态（免密，服务端自己缓存）
//      POST /bmc/power?act=on|off|cycle     电源
//      POST /bmc/identify?act=on|off        定位灯
//  · 主机关机 / 重启：systemctl poweroff / reboot
//
//  全部是"会改变机器状态"的动作，所以调用方**必须**先确认；
//  网页版还要求输当前用户密码（见 /api/action 的实现）。
// ─────────────────────────────────────────────────────────────
namespace PortalAct {

// 这台机器到底有没有 IPMI：探测结果决定"IPMI 卡片能不能选"。
// 公开分发的版本不能假设对方是服务器 —— 没有 IPMI 就不该让用户选到这些卡片。
struct IpmiEnv
{
    bool    ok = false;         // 能不能用（助手在 + 有权限）
    bool    authorized = false; // bmc-ctl 能免密调 ipmitool
    QString name;               // 人话名字："iDRAC（PowerEdge R430）" 或 "IPMI/BMC（…）"
    QString reason;             // 不能用时，缺什么
};
const IpmiEnv &ipmiEnv();       // 30 秒缓存，免得每次建卡片都去探

bool isDestructive(const QString &kind);      // ipmi / poweroff / reboot
bool ipmiActionNeedsAuth(const QString &verb); // power/identify 都要；status 不要

// 读 IPMI 状态，summary 是给人看的一句话（"电源 on · 8 个风扇"）
bool ipmiStatus(QString *summary, QString *error, int timeoutMs = 6000);

// 读风扇 / 功耗配置（ThermalProfile、FanSpeedOffset、CustomMinimumFanSpeed）
// fansText 例："风扇档：中 · 最低 30%"，powerText 例："ThermalProfile：最大性能"
bool ipmiCfg(QString *fansText, QString *powerText, QString *error, int timeoutMs = 20000);

// 风扇档 / 最低转速 / ThermalProfile。mode: 0..3，pct: 25..100
bool ipmiSetFans(int mode, QString *error, int timeoutMs = 15000);
bool ipmiSetMinFan(int pct, QString *error, int timeoutMs = 15000);
bool ipmiSetProfile(int mode, QString *error, int timeoutMs = 15000);

// verb: on / off / cycle / identify-on / identify-off
bool ipmiAction(const QString &verb, QString *error, int timeoutMs = 15000);

// kind: "poweroff" / "reboot"
bool hostAction(const QString &kind, QString *error, int timeoutMs = 6000);

} // namespace PortalAct

#endif // PORTALACTIONS_H
