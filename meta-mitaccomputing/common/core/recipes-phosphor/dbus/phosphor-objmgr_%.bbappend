FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " file://0001-mapper-preserve-parents-with-application-interfaces.patch"
