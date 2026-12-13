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
    void showEvent(QShowEvent *event) override;
private:
    void updateVgaResRow();
    QLineEdit      *m_nameEdit;
    QSpinBox       *m_cpuSpin;
    QSpinBox       *m_memSpin;
    QLineEdit      *m_isoEdit;
    QPushButton    *m_isoBtn;
    QComboBox      *m_qemuCombo;
    QComboBox      *m_machineCombo;
    QComboBox      *m_cpuTypeCombo;
    QCheckBox      *m_kvmCb;
    QComboBox      *m_vgaCombo;
    QCheckBox      *m_venusCb;
    QWidget        *m_vgaResRow;
    QSpinBox       *m_vgaXresSpin;
    QSpinBox       *m_vgaYresSpin;
    QPushButton    *m_resDetectBtn;
    QLabel         *m_resHintLabel;
    QSize          m_desktopRes;
    QComboBox      *m_netCombo;
    QComboBox      *m_nicCombo;
    QSpinBox       *m_vncSpin;
    QCheckBox      *m_ramfbCb;
    QTableWidget   *m_portTable;
    QGroupBox      *m_portGroup;
    QListWidget    *m_diskList;
    QCheckBox      *m_autoStartCb;
    QCheckBox      *m_waitMountCb;
    QCheckBox      *m_runAsServiceCb;
    QLabel         *m_serviceUnitLabel;
    QGroupBox      *m_hptGroup;
    QListWidget    *m_pciList;
    QCheckBox      *m_hugepagesCb;
    QCheckBox      *m_vfioMultiCb;
    QComboBox      *m_hole64Combo;
    QWidget        *m_hole64Row;
    QGroupBox      *m_uefiGroup;
    QCheckBox      *m_uefiCb;
    QLineEdit      *m_uefiCodeEdit;
    QLineEdit      *m_uefiVarsEdit;
    QVBoxLayout *m_leftCol  = nullptr;
    QVBoxLayout *m_midCol   = nullptr;
    QVBoxLayout *m_rightCol = nullptr;
    QHash<QWidget *, QPair<QVBoxLayout *, int>> m_groupSlot;
    QCheckBox      *m_displayNoneCb;
    QCheckBox      *m_fullscreenCb;
    QCheckBox      *m_shutdownOnExitCb;
    QCheckBox      *m_runRootCb;
    QGroupBox      *m_audioGroup;
    QComboBox      *m_audioBackendCombo;
    QComboBox      *m_audioModelCombo;
    QGroupBox      *m_usbGroup;
    QCheckBox      *m_usbXhciCb;
    QCheckBox      *m_usbKbdTabletCb;
    QListWidget    *m_usbList;
    QPushButton    *m_usbAddBtn;
    QPushButton    *m_usbRemoveBtn;
    QPushButton    *m_usbScanBtn;
    QGroupBox      *m_rootHookGroup;
    QPlainTextEdit *m_preRootEdit;
    QPlainTextEdit *m_postRootEdit;
    QPushButton    *m_rootLoadBtn;
    QGroupBox      *m_netGroup;
    QWidget        *m_netPageQemu;
    QWidget        *m_netPageVbox;
    QComboBox      *m_vboxNicTypeCombo;
    QComboBox      *m_vboxNicModelCombo;
    QLineEdit      *m_vboxBridgeEdit;
    QComboBox      *m_vmTypeCombo;
    QGroupBox      *m_vboxGroup;
    QGroupBox      *m_vboxGpuGroup;
    QComboBox      *m_vboxGpuCombo;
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
    void updateVmTypeUI();
    QWidget *m_body = nullptr;
    QWidget *m_btns = nullptr;
    bool     m_fitPending = true;
    void fitToScreen();
    QPlainTextEdit *m_extraEdit;
    QGroupBox      *m_extraGroup;
    QGroupBox      *m_advGroup;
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
