FILESEXTRAPATHS:append := ":${THISDIR}/obmc-console_aspeed-g7"

# Declare port spcific config files
OBMC_CONSOLE_TTYS = "ttyS2 ttyS3"
CONSOLE_CLIENT = "2200 2201"

SRC_URI += " \
             file://override-ttyS2.conf \
             file://override-ttyS3.conf \
             file://80-obmc-console-uart.rules.ast2700 \
           "

do_install:append() {
    # Remove OpenBMC obmc-console default rules
    rm -rf ${D}${nonarch_base_libdir}/udev/rules.d/80-obmc-console-uart.rules
    install -m 0644 ${UNPACKDIR}/80-obmc-console-uart.rules.ast2700 \
        ${D}${nonarch_base_libdir}/udev/rules.d/80-obmc-console-uart.rules
    # Install the console client configurations
    install -m 0644 ${UNPACKDIR}/client.*.conf ${D}${sysconfdir}/${BPN}/

    # Add obmc-console service override to customize service behavior for each tty.
    for tty in ${OBMC_CONSOLE_TTYS}; do
        if [ -f ${UNPACKDIR}/override-${tty}.conf ]; then
            install -d ${D}${systemd_unitdir}/system/obmc-console@${tty}.service.d
            install -m 0644 ${UNPACKDIR}/override-${tty}.conf \
              ${D}${systemd_unitdir}/system/obmc-console@${tty}.service.d/override.conf
        fi
    done
}
