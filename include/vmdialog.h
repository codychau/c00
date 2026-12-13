#ifndef VMDIALOG_H
#define VMDIALOG_H

#include <QDialog>
#include <QLineEdit>
#include <QSpinBox>
#include <QComboBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QListWidget>
#include <QCheckBox>
#include <QTableWidget>
#include <QGroupBox>
#include <QHash>
#include <QPair>

#include "vmconfig.h"

class QVBoxLayout;
class QLabel;

class VMDialog : public QDialog
{
    Q_OBJECT

public:
    explicit VMDialog(QWidget *parent = nullptr);

    void setVMConfig(const VMConfig &vm);
    VMConfig vmConfig() const;

protected:
    void showEvent(QShowEvent *event) override;   // 第一次显示时按内容定初始尺寸

private:
    // 左列基本参数
    QLineEdit      *m_nameEdit;
    QSpinBox       *m_cpuSpin;
    QSpinBox       *m_memSpin;
    QLineEdit      *m_isoEdit;
    QPushButton    *m_isoBtn;

    // 右列高级参数
    QComboBox      *m_qemuCombo;
    QComboBox      *m_machineCombo;
    QComboBox      *m_cpuTypeCombo;
    QCheckBox      *m_kvmCb;
    QComboBox      *m_vgaCombo;
    QComboBox      *m_netCombo;
    QComboBox      *m_nicCombo;
    QSpinBox       *m_vncSpin;
    QCheckBox      *m_ramfbCb;

    // 端口转发表
    QTableWidget   *m_portTable;
    QGroupBox      *m_portGroup;

    // 磁盘列表 (系统盘 + 数据盘)
    QListWidget    *m_diskList;

    // 自动启动
    QCheckBox      *m_autoStartCb;

    // 等待挂载
    QCheckBox      *m_waitMountCb;
    QCheckBox      *m_runAsServiceCb;    // 以服务文件执行 (systemd 系统服务)
    QLabel         *m_serviceUnitLabel;  // 显示生成的单元名与钩子归属

    // 硬件直通
    QGroupBox      *m_hptGroup;        // 整组为 QEMU 专属 (VirtualBox 无 PCI 直通)
    QListWidget    *m_pciList;
    QCheckBox      *m_hugepagesCb;
    QCheckBox      *m_vfioMultiCb;      // multifunction=on (同 slot 多 function)
    QComboBox      *m_hole64Combo;       // q35-pcihost.pci-hole64-size
    QWidget        *m_hole64Row;         // 「PCI hole64:」标签 + 下拉整行 (VirtualBox 时整行隐藏)

    // QEMU 固件 (UEFI / pflash)
    QGroupBox      *m_uefiGroup;
    QCheckBox      *m_uefiCb;
    QLineEdit      *m_uefiCodeEdit;
    QLineEdit      *m_uefiVarsEdit;

    // 三列布局: 类型专属组在隐藏时移出布局 (Qt 里隐藏控件仍计入布局最小高度)
    QVBoxLayout *m_leftCol  = nullptr;
    QVBoxLayout *m_midCol   = nullptr;
    QVBoxLayout *m_rightCol = nullptr;
    QHash<QWidget *, QPair<QVBoxLayout *, int>> m_groupSlot;   // 组 → (所在列, 原索引)

    // 显示 (无显示, 与 VNC 互斥)
    QCheckBox      *m_displayNoneCb;
    QCheckBox      *m_fullscreenCb;      // 本地 GTK 窗口全屏 (无菜单栏)
    QCheckBox      *m_shutdownOnExitCb;  // 虚机退出后倒数 10 秒关机主机
    QCheckBox      *m_runRootCb;         // 以 root 运行 QEMU (sudo)

    // 音频 (QEMU audiodev)
    QGroupBox      *m_audioGroup;
    QComboBox      *m_audioBackendCombo;
    QComboBox      *m_audioModelCombo;

    // USB 直通
    QGroupBox      *m_usbGroup;
    QCheckBox      *m_usbXhciCb;
    QCheckBox      *m_usbKbdTabletCb;
    QListWidget    *m_usbList;           // 项 data: "host|vid:pid" 或 "evdev|/dev/…"
    QPushButton    *m_usbAddBtn;
    QPushButton    *m_usbRemoveBtn;
    QPushButton    *m_usbScanBtn;

    // Root 钩子 (GPU 切换)
    QGroupBox      *m_rootHookGroup;
    QPlainTextEdit *m_preRootEdit;
    QPlainTextEdit *m_postRootEdit;
    QPushButton    *m_rootLoadBtn;

    // 网络设置 (QEMU / VirtualBox 各一页)
    QGroupBox      *m_netGroup;
    QWidget        *m_netPageQemu;
    QWidget        *m_netPageVbox;
    QComboBox      *m_vboxNicTypeCombo;
    QComboBox      *m_vboxNicModelCombo;
    QLineEdit      *m_vboxBridgeEdit;

    // 虚拟机类型 / VirtualBox 专属控件
    QComboBox      *m_vmTypeCombo;
    QGroupBox      *m_vboxGroup;
    QGroupBox      *m_vboxGpuGroup;   // 显卡设置 (显存 + 3D 加速)
    QComboBox      *m_vboxGpuCombo;   // 显卡控制器 (VBoxSVGA / VBoxSVGA / VBoxVGA / VBoxGBA)
    QComboBox      *m_ostypeCombo;
    QComboBox      *m_storageBackendCombo;
    QSpinBox       *m_vboxDiskSizeSpin;
    QCheckBox      *m_vboxAcpiCb;
    QCheckBox      *m_vboxIoapicCb;
    QCheckBox      *m_vboxUefiCb;
    QSpinBox       *m_vboxVramSpin;
    QCheckBox      *m_vbox3dCb;
    QCheckBox      *m_vboxRdpCb;
    QSpinBox       *m_vboxRdpPortSpin;

    void updateVmTypeUI();  // 按虚拟机类型显示/隐藏对应控件

    // 滚动区里的三列主体 / 按钮盒（fitToScreen 要用它们的 sizeHint）
    QWidget *m_body = nullptr;
    QWidget *m_btns = nullptr;
    bool     m_fitPending = true;   // 还没按内容定过初始尺寸
    void fitToScreen();     // 初始尺寸：宽度最多 1240，高度按内容需要，屏幕不够就封顶

    // 额外参数
    QPlainTextEdit *m_extraEdit;
    QGroupBox      *m_extraGroup;
    QGroupBox      *m_advGroup;

    // 按钮
    QPushButton    *m_portAddBtn;
    QPushButton    *m_portEditBtn;
    QPushButton    *m_portRemoveBtn;
    QPushButton    *m_diskAddBtn;
    QPushButton    *m_diskEditBtn;
    QPushButton    *m_diskRemoveBtn;
    QPushButton    *m_pciAddBtn;
    QPushButton    *m_pciRemoveBtn;
};

#endif // VMDIALOG_H
