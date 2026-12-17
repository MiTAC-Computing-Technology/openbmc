FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

inherit obmc-phosphor-systemd systemd

SRC_URI:append= "\
    file://mitac_intp_m1639t76intp_0_411B10200064.json \
    file://mitac_intp_m1639t76intp_9_default.json \
    "

RDEPENDS:${PN}:append = " bash"

do_install:append() {
    install -m 0644 -D ${UNPACKDIR}/mitac_intp_*.json ${D}${datadir}/${PN}/configurations/
}
