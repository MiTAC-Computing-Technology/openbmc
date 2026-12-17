RMCPP_IFACE = "${@bb.utils.contains("MACHINE_FEATURES", "bonding", "bond0", "${DEFAULT_RMCPP_IFACE}", d)}"
FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " \
    file://0001-impv-Adjust-invalid-login-logging.patch \
    file://0002-Set-ipmi-net-restart-limit.patch \
    file://0003-Order-ipmi-net-after-network-manager.patch \
    file://90-phosphor-ipmi-net-vlan.rules \
    file://phosphor-ipmi-net-vlan-restart@.service \
    file://phosphor-ipmi-net-vlan-restart \
"

do_install:append() {
    install -d ${D}${nonarch_base_libdir}/udev/rules.d
    install -m 0644 ${UNPACKDIR}/90-phosphor-ipmi-net-vlan.rules \
        ${D}${nonarch_base_libdir}/udev/rules.d/
    sed -i -e 's|@SYSTEMCTL@|${bindir}/systemctl|g' \
        ${D}${nonarch_base_libdir}/udev/rules.d/90-phosphor-ipmi-net-vlan.rules
    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${UNPACKDIR}/phosphor-ipmi-net-vlan-restart@.service \
        ${D}${systemd_system_unitdir}/
    sed -i -e 's|@LIBEXECDIR@|${libexecdir}|g' \
        ${D}${systemd_system_unitdir}/phosphor-ipmi-net-vlan-restart@.service
    install -d ${D}${libexecdir}
    install -m 0755 ${UNPACKDIR}/phosphor-ipmi-net-vlan-restart ${D}${libexecdir}/
}

FILES:${PN} += " \
    ${nonarch_base_libdir}/udev/rules.d/90-phosphor-ipmi-net-vlan.rules \
    ${systemd_system_unitdir}/phosphor-ipmi-net-vlan-restart@.service \
    ${libexecdir}/phosphor-ipmi-net-vlan-restart \
"

SYSTEMD_SERVICE:${PN}:append = "\
    ${PN}@eth0.service \
    ${PN}@eth0.socket \
    "

SYSTEMD_SERVICE:${PN}:append = "\
    ${PN}@eth1.service \
    ${PN}@eth1.socket \
    "
