FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " \
    file://systemd-networkd-only-wait-for-one.conf \
    file://0001-network-ipv4ll-drop-stale-IPv4LL-address-on-lost.patch \
"

do_install:append() {
    install -m 644 -D \
        ${UNPACKDIR}/systemd-networkd-only-wait-for-one.conf \
        ${D}${systemd_system_unitdir}/systemd-networkd-wait-online.service.d/systemd-networkd-only-wait-for-one.conf
}

