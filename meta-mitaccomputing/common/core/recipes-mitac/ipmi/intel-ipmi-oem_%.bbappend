FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " \
    file://0001-Added-the-command-for-smbios_blob_transfer-to-allowl.patch \
    file://0002-Added-dcmi-related-commands-to-allowlist.patch \
    file://0003-Support-IPMI-add-sel-entry-command.patch \
    file://0004-Lift-restrictions-of-MasterWriteRead-and-WriteFru.patch \
    file://0005-Remove-set-sel-time-from-intel-ipmi-oem.patch \
    file://0006-Update-IPMI-Firmware-Version-for-miobmc.patch \
    file://0007-Modify-get-device-sdr-interface-privilage.patch \
    file://0008-Align-SEL-sensor-type-and-event-type-parser.patch \
    file://0009-Add-support-for-retrieving-System-UUID-from-SMBIOS.patch \
    file://0010-Fix-GetFanConfig-and-SetFanConfig-commands-failed-during-CPU-preset-check.patch \
    file://0011-intel-ipmi-oem-Add-Set-Payload-and-Set-BIOS-Feature-.patch \
    file://0012-Log-MiOPF-OEM-security-violation-events-as-Redfish-messages.patch \
    file://0013-Log-MiOPF-OEM-firmware-update-events-as-Redfish-messages.patch \
    file://0014-Log-MiOPF-OEM-password-clear-events-as-Redfish-messages.patch \
    file://0015-Add-Redfish-Host-Interface-credential-bootstrapping-.patch \
    "

# Redfish Host Interface credential bootstrapping (certificate hash, PAM)
DEPENDS:append = " openssl libpam"
