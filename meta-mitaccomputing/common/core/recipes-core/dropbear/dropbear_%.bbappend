# Product images retain the Dropbear utilities and key migration service, but
# do not provide the standard SSH socket activation units.
SYSTEMD_SERVICE:${PN}:remove:mitac-product = "dropbear.socket"
FILES:${PN}:append:mitac-product = " ${datadir}/mitac-product/dropbear-mask"

do_install:append:mitac-product() {
    rm -f \
        ${D}${systemd_system_unitdir}/dropbear.socket \
        ${D}${systemd_system_unitdir}/dropbear@.service

    # Tell the initramfs to remove legacy Dropbear RWFS overrides on every boot
    # before the overlay is mounted.
    install -d ${D}${datadir}/mitac-product
    touch ${D}${datadir}/mitac-product/dropbear-mask
}
