FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " \
    file://0001-Fixed-user-enabled-state-is-abnormal-when-renaming.patch \
    file://0002-Add-support-for-correct-lock-status-in-manual-unlock.patch \
    file://0003-Update-boost-process-includes-for-Boost-1.88.patch \
    file://0004-Accept-the-bootstrap-group-without-listing-it-in-All.patch \
    file://bootstrap-group.conf \
    "

# Group that marks Redfish Host Interface bootstrap accounts
GROUPADD_PARAM:${PN}:append = "; bootstrap"

do_install:append() {
    install -d ${D}${systemd_system_unitdir}/xyz.openbmc_project.User.Manager.service.d
    install -m 0644 ${UNPACKDIR}/bootstrap-group.conf \
        ${D}${systemd_system_unitdir}/xyz.openbmc_project.User.Manager.service.d/
}

FILES:${PN} += "${systemd_system_unitdir}/xyz.openbmc_project.User.Manager.service.d/bootstrap-group.conf"
