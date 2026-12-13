#ifndef VMCONFIG_H
#define VMCONFIG_H
#include <QString>
#include <QVector>
#include <QStringList>
// 磁盘配置 —— 系统盘与数据盘统一为一个列表: 标记 system 的条目是系统盘(启动盘), 其余为附加数据盘.。
struct VMDataDisk {
    QString path;
    QString format = "qcow2";
    QString cache  = "none";
    QString aio    = "native";
    QString iface  = "virtio";
    bool    system = false;
};
// 端口转发规则。
struct PortFwd {
    int     hostPort  = 0;
    int     guestPort = 0;
    QString protocol  = "tcp";
};
// 单个虚机配置。
struct VMConfig {
    QString name;
    int     cpu       = 2;
    int     memory    = 2048;   // MB
    QString iso;
    QString qemuBinary = "qemu-system-x86_64";
    bool    qemuRunRoot = false;
    bool    runAsService = false;
    int     vnc       = -1;
    QString machine  = "q35";
    QString cpuType  = "host";
    bool    kvm       = true;
    QString vga       = "virtio";
    bool    venus     = false;
    int     vgaXres   = 0;
    int     vgaYres   = 0;
    QString graphicsController = "vmsvga";
    QString net       = "user";
    QString nicModel  = "virtio-net-pci";
    QString vmType = "qemu";
    QString ostype = "Windows7";
    QString storageBackend = "sata";
    int     vboxDiskSize = 20480;
    bool    vboxAcpi = true;
    bool    vboxIoapic = true;
    bool    vboxUefi = false;
    int     vboxVram = 128;
    bool    vbox3d   = false;
    bool    vboxRdp = false;
    int     vboxRdpPort = 3389;
    QString vboxNicType = "nat";
    QString vboxNicModel = "82545EM";
    QString vboxBridgeDev = "";
    bool    uefi     = false;
    QString uefiCode = "/usr/share/OVMF/x64/OVMF_CODE.4m.fd";
    QString uefiVars = "/usr/share/OVMF/x64/OVMF_VARS.4m.fd";
    bool    vfioMultifunction = false;
    QString pciHole64 = "";
    bool    displayNone = false;
    bool    fullscreen  = false;
    QString audioBackend = "none";
    QString audioModel   = "hda-duplex";
    bool        usbXhci       = false;
    bool        usbKbdTablet  = false;
    QStringList usbHostVendors;
    QStringList usbEvdevPaths;
    QString preStartRoot;
    QString postStopRoot;
    QVector<PortFwd> portForwards;
    QVector<VMDataDisk> disks;
    bool ramfb = false;
    bool autoStart = false;
    bool shutdownOnExit = false;
    bool waitMount = false;
    QStringList pciDevices;
    bool        hugepages = false;
    QString extra;
    // 系统盘条目索引 (-1 = 无系统盘)。
    int systemDiskIndex() const {
        for (int i = 0; i < disks.size(); ++i)
            if (disks[i].system) return i;
        return -1;
    }
    // 系统盘路径 (无系统盘时为空)。
    QString systemDiskPath() const {
        int i = systemDiskIndex();
        return i >= 0 ? disks[i].path : QString();
    }
    // 归一化: 只保留一个系统盘标记, 并把它挪到列表首位 (index=0 即启动盘)。
    void normalizeDisks() {
        int sys = systemDiskIndex();
        if (sys > 0) {
            VMDataDisk d = disks[sys];
            disks.removeAt(sys);
            disks.prepend(d);
            sys = 0;
        }
        if (sys < 0) {
            if (!disks.isEmpty()) disks[0].system = true;
            return;
        }
        for (int i = 1; i < disks.size(); ++i)
            disks[i].system = false;
    }
};
// 虚机配置管理器 —— 读写 TOML 文件。
class VMConfigManager {
public:
    explicit VMConfigManager(const QString &configPath);
    bool load();
    bool save() const;
    const QVector<VMConfig> &vms() const { return m_vms; }
    void addVM(const VMConfig &vm);
    void removeVM(int index);
    void updateVM(int index, const VMConfig &vm);
    QString configPath() const { return m_path; }
    static QString defaultConfigPath();
private:
    QString m_path;
    QVector<VMConfig> m_vms;
};
#endif // VMCONFIG_H
