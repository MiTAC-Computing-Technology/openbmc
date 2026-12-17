SUMMARY = "Show BIOS POST code on LEDs/GPIOs (C implementation)"
LICENSE = "Apache-2.0"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/Apache-2.0;md5=89aea4e17d99a7cacdbeed46a0096b10"

inherit systemd pkgconfig

DEPENDS += "systemd json-c"

# Everything lives in the set-post-code-led/ folder next to this recipe.
SRC_URI = "file://set-post-code-led.c \
           file://Makefile \
           file://config.json \
           file://set-post-code-led.service"

S = "${UNPACKDIR}"
# The Makefile is unpacked into S, so build in-tree (B defaults to
# ${WORKDIR}/build on recent releases).
B = "${S}"

SYSTEMD_SERVICE:${PN} = "set-post-code-led.service"
# Not enabled by default; enabled explicitly by whoever needs it.
SYSTEMD_AUTO_ENABLE:${PN} = "disable"

do_compile() {
    oe_runmake CC="${CC}" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}"
}

do_install() {
    install -d ${D}${sbindir}
    install -m 0755 set-post-code-led ${D}${sbindir}/set-post-code-led

    install -d ${D}${datadir}/set-post-code-led
    install -m 0644 ${S}/config.json ${D}${datadir}/set-post-code-led/config.json

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${S}/set-post-code-led.service ${D}${systemd_system_unitdir}/
}
