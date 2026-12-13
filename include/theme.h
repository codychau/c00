#pragma once
#include <QColor>
#include <QString>
// 全局主题：深色机房控制台 颜色只有这一个来源。
namespace Theme {
// 换肤只需改这一处：主题名，写入 QSS 顶部注释便于排查。
inline const char *name() { return "深色机房控制台"; }
inline QColor bg()        { return QColor("#0b0f14"); }
inline QColor bgRaised()  { return QColor("#0e141b"); }
inline QColor surface()   { return QColor("#131a23"); }
inline QColor surface2()  { return QColor("#1a2430"); }
inline QColor surface3()  { return QColor("#202d3b"); }
inline QColor border()    { return QColor("#26333f"); }
inline QColor borderHi()  { return QColor("#33475b"); }
inline QColor text()      { return QColor("#e6edf3"); }
inline QColor textDim()   { return QColor("#8b9bab"); }
inline QColor textMute()  { return QColor("#5b6b7b"); }
inline QColor accent()    { return QColor("#38bdf8"); }
inline QColor accent2()   { return QColor("#a78bfa"); }
inline QColor onAccent()  { return QColor("#04121c"); }
inline QColor ok()        { return QColor("#4ade80"); }
inline QColor warn()      { return QColor("#fbbf24"); }
inline QColor bad()       { return QColor("#f87171"); }
inline QColor info()      { return QColor("#60a5fa"); }
// 单独一组而不是复用 warn()：warn 的语义是"出问题了"，会被用在黄字提示上； 这里的语义是"先把我点了"，是召唤而不是报警。
inline QColor install()   { return QColor("#f97316"); }
inline QColor installHi() { return QColor("#fbbf24"); }
inline QColor onInstall() { return QColor("#2b1503"); }
inline QColor levelColor(double ratio)
{
    if (ratio < 0.0)  return accent();
    if (ratio < 0.60) return ok();
    if (ratio < 0.80) return warn();
    return bad();
}
// 半透明叠加（画板上的一次性遮罩、发光等）。
inline QColor alpha(const QColor &c, int a) { QColor r = c; r.setAlpha(a); return r; }
// ── 全局 QSS：在 main() 里 app.setStyleSheet(Theme::globalStyleSheet()) ──。
QString globalStyleSheet();
} // namespace Theme
