#include "qemuargs.h"
#include <QRegularExpression>
#include "displaydetect.h"
// VGA 类型是否走 -device: QEMU 的 -vga 只接受 none/std/virtio/cirrus/qxl。
bool vgaIsDeviceType(const QString &vga)
{
    static const QStringList aliases = {"none", "std", "virtio", "cirrus", "qxl"};
    return !vga.isEmpty() && !aliases.contains(vga);
}
// BDF / vid:pid 归一。
QString normalizeBDF(const QString &bdf)
{
    QString addr = bdf.trimmed();
    if (!addr.contains(':')) return QString();
    if (addr.count(':') == 1 && !addr.startsWith("0000:"))
        addr = "0000:" + addr;
    return addr;
}
QString usbHostArg(const QString &vidpid)
{
    QString s = vidpid.trimmed().toLower();
    s.remove("0x");
    const QStringList parts = s.split(':', Qt::SkipEmptyParts);
    if (parts.size() != 2) return QString();
    static const QRegularExpression hex4("^[0-9a-f]{4}$");
    if (!hex4.match(parts[0]).hasMatch() || !hex4.match(parts[1]).hasMatch())
        return QString();
    return QString("vendorid=0x%1,productid=0x%2").arg(parts[0], parts[1]);
}
// buildQemuArgs — 由 VMConfig 生成 QEMU 参数 旧配置 (新字段全为缺省) 的输出与重构前逐字节一致。
QStringList buildQemuArgs(const VMConfig &vm, const QString &sockPath)
{
    QStringList args;
    args << "-name" << vm.name;
    args << "-smp" << QString::number(vm.cpu);
    args << "-m" << QString::number(vm.memory);
    QString machineStr = vm.machine;
    if (vm.kvm) machineStr += ",accel=kvm";
    args << "-machine" << machineStr;
    args << "-cpu" << vm.cpuType;
    if (!vm.pciHole64.isEmpty() && vm.machine.startsWith("q35")) {
        args << "-global" << QString("q35-pcihost.pci-hole64-size=%1").arg(vm.pciHole64.trimmed());
    }
    // QMP 管理接口（用于关机/电源管理）。
    args << "-qmp" << QString("unix:%1,server=on,wait=off").arg(sockPath);
    if (vm.uefi) {
        if (!vm.uefiCode.trimmed().isEmpty())
            args << "-drive" << QString("if=pflash,format=raw,readonly=on,file=%1").arg(vm.uefiCode.trimmed());
        if (!vm.uefiVars.trimmed().isEmpty())
            args << "-drive" << QString("if=pflash,format=raw,file=%1").arg(vm.uefiVars.trimmed());
    }
    int diskIdx = 0;
    for (const auto &dd : vm.disks) {
        if (dd.path.isEmpty()) continue;
        QString if_ = dd.iface;
        if (if_ == "sata") if_ = "ide";
        if (if_ != "ide" && if_ != "virtio") if_ = "virtio";
        args << "-drive" << QString("id=drive%1,file=%2,format=%3,if=%4,index=%5,cache=%6,aio=%7")
            .arg(diskIdx).arg(dd.path, dd.format).arg(if_).arg(diskIdx).arg(dd.cache, dd.aio);
        ++diskIdx;
    }
    if (!vm.iso.isEmpty())
        args << "-cdrom" << vm.iso;
    if (vm.net == "user") {
        QString netdev = "user,id=net0";
        for (const auto &pf : vm.portForwards)
            netdev += QString(",hostfwd=%1::%2-:%3").arg(pf.protocol).arg(pf.hostPort).arg(pf.guestPort);
        args << "-netdev" << netdev;
        args << "-device" << QString("%1,netdev=net0").arg(vm.nicModel);
    } else if (vm.net == "bridge") {
        args << "-netdev" << "bridge,id=net0";
        args << "-device" << QString("%1,netdev=net0").arg(vm.nicModel);
    } else if (vm.net == "tap") {
        args << "-netdev" << "tap,id=net0";
        args << "-device" << QString("%1,netdev=net0").arg(vm.nicModel);
    }
    const bool vgaIsDevice = vgaIsDeviceType(vm.vga);
    if (vgaIsDevice) {
        int xres = vm.vgaXres, yres = vm.vgaYres;
        if (xres <= 0 || yres <= 0) {
            const QSize d = detectDesktopResolution();
            if (xres <= 0) xres = d.width();
            if (yres <= 0) yres = d.height();
        }
        QString dev = vm.vga;
        if (vm.venus) dev += ",venus=on";
        if (xres > 0 && yres > 0) dev += QString(",xres=%1,yres=%2").arg(xres).arg(yres);
        args << "-device" << dev;
    } else {
        if (!vm.vga.isEmpty()) args << "-vga" << vm.vga;
        if (vm.venus) args << "-device" << "virtio-gpu,venus=on";
    }
    const bool wantGl = vm.vga.endsWith("-gl");
    if (vm.displayNone && vm.vnc < 0) {
        args << "-display" << "none";
    } else if (vm.vnc >= 0) {
        args << "-vnc" << QString(":%1").arg(vm.vnc);
    } else if (vm.fullscreen) {
        args << "-display" << QString("gtk%1,full-screen=on").arg(wantGl ? ",gl=on" : QString());
    } else if (wantGl) {
        args << "-display" << "gtk,gl=on";
    }
    for (int i = 0; i < vm.pciDevices.size(); ++i) {
        const QString addr = normalizeBDF(vm.pciDevices[i]);
        if (addr.isEmpty()) continue;
        if (vm.vfioMultifunction) {
            args << "-device" << QString("vfio-pci,host=%1,id=vfio%2,multifunction=on")
                        .arg(addr).arg(i);
        } else {
            args << "-device" << QString("vfio-pci,host=%1").arg(addr);
        }
    }
    if (vm.ramfb)
        args << "-device" << "ramfb";
    if (vm.hugepages) {
        args << "-object"
             << QString("memory-backend-file,id=mem,size=%1M,mem-path=/dev/hugepages,share=on")
                        .arg(vm.memory)
             << "-numa" << "node,memdev=mem";
    }
    if (vm.audioBackend != "none" && !vm.audioBackend.isEmpty()) {
        args << "-audiodev" << QString("%1,id=au0").arg(vm.audioBackend);
        args << "-device" << "ich9-intel-hda";
        args << "-device" << QString("%1,audiodev=au0").arg(vm.audioModel);
    }
    const bool needXhci = vm.usbXhci || vm.usbKbdTablet || !vm.usbHostVendors.isEmpty();
    if (needXhci) {
        args << "-device" << "qemu-xhci,id=xh0";
        if (vm.usbKbdTablet) {
            args << "-device" << "usb-kbd,bus=xh0.0";
            args << "-device" << "usb-tablet,bus=xh0.0";
        }
        for (const auto &vp : vm.usbHostVendors) {
            const QString frag = usbHostArg(vp);
            if (frag.isEmpty()) continue;
            args << "-device" << QString("usb-host,%1,bus=xh0.0").arg(frag);
        }
    }
    for (const auto &ev : vm.usbEvdevPaths) {
        const QString p = ev.trimmed();
        if (p.isEmpty()) continue;
        args << "-device" << QString("virtio-input-host-pci,evdev=%1").arg(p);
    }
    if (!vm.extra.isEmpty())
        args << vm.extra.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    return args;
}
// systemd 服务化执行。
// shell 单引号安全包裹: 把内容里的 ' 换成 '\'', 整体用 ' 包起来。
static QString shQuote(const QString &s)
{
    QString r = s;
    r.replace("'", "'\\''");
    return "'" + r + "'";
}
QString serviceUnitName(const QString &vmName)
{
    QString safe = vmName.toLower();
    safe.replace(QRegularExpression("[^a-z0-9\\-]"), "-");
    while (safe.startsWith('-')) safe.remove(0, 1);
    while (safe.endsWith('-')) safe.chop(1);
    if (safe.isEmpty()) safe = "vm";
    return "vm-" + safe + ".service";
}
QString serviceScriptPath(const QString &vmName, bool post)
{
    QString safe = vmName;
    safe.replace(QRegularExpression("[^\\w\\-]"), "_");
    return QString("/var/lib/ServerToolbox/%1%2.sh")
        .arg(serviceUnitName(vmName).remove(".service"), post ? "-post" : "-pre");
}
QString serviceSocketPath(const QString &vmName)
{
    QString safe = vmName;
    safe.replace(QRegularExpression("[^\\w\\-]"), "_");
    return "/run/ServerToolbox/qmp_" + safe + ".sock";
}
QString buildSystemdUnit(const VMConfig &vm, const QStringList &args,
                         const QString &sockPath, int uid)
{
    const QString qemuCmd = vm.qemuBinary + " " + args.join(' ');
    const QString pre  = vm.preStartRoot.trimmed();
    const QString post = vm.postStopRoot.trimmed();
    QStringList L;
    L << "[Unit]";
    L << QString("Description=server-toolbox 虚机 %1 (程序生成, 手改会在下次生成时被覆盖)").arg(vm.name);
    L << "After=network.target";
    L << "DefaultDependencies=no";
    L << "Before=shutdown.target";
    L << "";
    L << "[Service]";
    L << "Type=exec";
    L << "User=root";
    // QMP socket 目录: root 建的 socket 要让普通用户程序连得上, 先把目录开放。
    L << QString("ExecStartPre=/bin/sh -c %1")
             .arg(shQuote("mkdir -p /run/ServerToolbox && chmod 777 /run/ServerToolbox"));
    if (!pre.isEmpty())
        L << QString("ExecStartPre=/bin/sh %1").arg(serviceScriptPath(vm.name, false));
    L << QString("ExecStart=/bin/sh -c %1").arg(shQuote(qemuCmd));
    // socket 是 QEMU 启动时才建的, 用重试等它出现再放行权限。
    L << QString("ExecStartPost=/bin/sh -c %1")
             .arg(shQuote(QString("for i in $(seq 1 60); do [ -S %1 ] && chmod 666 %1 && exit 0; "
                                  "sleep 0.2; done; exit 0").arg(sockPath)));
    if (!post.isEmpty())
        L << QString("ExecStopPost=/bin/sh %1").arg(serviceScriptPath(vm.name, true));
    L << "TimeoutStopSec=45";
    L << "KillMode=mixed";
    L << "Restart=no";
    if (vm.audioBackend == "pa" || vm.audioBackend == "pipewire") {
        L << QString("Environment=XDG_RUNTIME_DIR=/run/user/%1").arg(uid);
        L << QString("Environment=PULSE_SERVER=unix:/run/user/%1/pulse/native").arg(uid);
    }
    L << "";
    L << "[Install]";
    L << "WantedBy=multi-user.target";
    return L.join('\n') + "\n";
}
