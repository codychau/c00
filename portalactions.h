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

bool isDestructive(const QString &kind);      // ipmi / poweroff / reboot
bool ipmiActionNeedsAuth(const QString &verb); // power/identify 都要；status 不要

// 读 IPMI 状态，summary 是给人看的一句话（"电源 on · 8 个风扇"）
bool ipmiStatus(QString *summary, QString *error, int timeoutMs = 6000);

// verb: on / off / cycle / identify-on / identify-off
bool ipmiAction(const QString &verb, QString *error, int timeoutMs = 15000);

// kind: "poweroff" / "reboot"
bool hostAction(const QString &kind, QString *error, int timeoutMs = 6000);

} // namespace PortalAct

#endif // PORTALACTIONS_H
