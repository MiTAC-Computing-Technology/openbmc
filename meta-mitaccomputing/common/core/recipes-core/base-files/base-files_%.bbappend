FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " \
    file://60-tcp-timestamps.conf \
"

do_install:append() {
    install -m 644 -D \
        ${UNPACKDIR}/60-tcp-timestamps.conf \
        ${D}${libdir}/sysctl.d/60-tcp-timestamps.conf
}
