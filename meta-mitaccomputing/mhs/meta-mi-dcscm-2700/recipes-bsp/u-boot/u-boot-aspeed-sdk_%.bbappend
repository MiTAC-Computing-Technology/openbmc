FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

require u-boot-common-ast2700-dcscm.inc

SRC_URI:append = " \
    file://display_port.cfg \
    "
