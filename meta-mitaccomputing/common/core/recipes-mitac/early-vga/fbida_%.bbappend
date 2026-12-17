FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"
PACKAGECONFIG = "gif png"

inherit systemd
# systemd.pc lets meson find the unit directory
DEPENDS:append= " systemd"

DEPENDS:append= " dbus"
DEPENDS:append= " json-c"
REQUIRED_DISTRO_FEATURES = ""

SRC_URI:append = "\
    file://0001-Update-meson-build-configuration-to-allow-the-suppor.patch \
    file://0002-Change-the-font-size-and-color-for-shadow_draw_strin.patch \
    file://0003-Copy-from-fbi.c-for-edit.patch \
    file://0004-Removed-unnecessary-function.patch \
    file://0005-Rewrite-early_vga-based-on-fbida-2.14-and-for-the-ch.patch \
    file://0006-Show-ethernet-interfaces-depending-on-presence-of-bo.patch \
    file://0007-early_vga-Rework-status-bar-cut-CPU-usage.patch \
    file://0008-fbida-Base-on-SMBIOS-table-to-load-postcode-map.patch \
    "

# Platform POST code Map. Double check do_install and FILES
SRC_URI:append = "\
    file://postcode-amd-fam1Ah.json \
    "

# busctl is used by postcode-map-select
RDEPENDS:${PN}:append= " systemd"

SYSTEMD_PACKAGES = "${PN}"
SYSTEMD_SERVICE:${PN} += "postcode-map-select.service postcode-map-select.path"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

# must be exactly the path given to early_vga --postcode-map
POSTCODE_MAP_LINK ?= "/run/early_vga/postcode-map.json"
# used until SMBIOS has data: postcode-amd.json / postcode-intel.json / postcode-none.json
POSTCODE_MAP_DEFAULT ?= "postcode-none.json"

do_install:append() {
    sed -i \
        -e 's|^#POSTCODE_MAP_LINK=.*|POSTCODE_MAP_LINK=${POSTCODE_MAP_LINK}|' \
        -e 's|^#POSTCODE_MAP_DEFAULT=.*|POSTCODE_MAP_DEFAULT=${POSTCODE_MAP_DEFAULT}|' \
        ${D}${sysconfdir}/default/postcode-map-select

    install -d ${D}${datadir}/fbida
    install -m 0644 ${UNPACKDIR}/postcode-amd-fam1Ah.json ${D}${datadir}/fbida/postcode-amd-fam1Ah.json
}

FILES:${PN} += " \
    ${libexecdir}/fbida/postcode-map-select \
    ${sysconfdir}/default/postcode-map-select \
    ${datadir}/fbida/postcode-amd-fam1Ah.json \
"
CONFFILES:${PN} += "${sysconfdir}/default/postcode-map-select"
