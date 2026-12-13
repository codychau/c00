#ifndef DISPLAYDETECT_H
#define DISPLAYDETECT_H
#include <QSize>
#include <QString>
// 当前桌面分辨率: sway/niri/hyprland/xrandr，失败时退回 Qt 屏幕几何。source 给出检测来源。
QSize detectDesktopResolution(QString *source = nullptr);
#endif // DISPLAYDETECT_H
