FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

RDEPENDS:${PN} += "bash"

SRC_URI += " \
             file://pfr_update.sh \
           "

# Enable flash_bios for PFR firmware update.
# verify_signature shall be depending on MITAC_SIGN_ENABLE
PACKAGECONFIG:append = " flash_bios"

EXTRA_OEMESON:append = " \
    -Doptional-images='bios_signed_cap.bin bmc_signed_cap.bin zephyr_signed.bin' \
"

do_install:append() {
    install -d ${D}/usr/sbin
    install -m 0755 ${UNPACKDIR}/pfr_update.sh ${D}/usr/sbin/pfr_update.sh
}
