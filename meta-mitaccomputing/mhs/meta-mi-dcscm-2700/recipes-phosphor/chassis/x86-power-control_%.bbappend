FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

RDEPENDS:${PN}:append = " bash"

SRC_URI:append = " \
    file://com.mitac.Hardware.Chassis.Model.M810Z6/ \
    "

do_install:append() {
    # Drop Aspeed DC-SCM flat config from meta-ast2700-pfr. Mitac
    # power-control.sh selects profile-scoped JSON under
    # ${datadir}/${PN}/${PLATFORM_COMPACT_NAME}/ at runtime.
    rm -f ${D}${datadir}/${PN}/power-config-host0.json

    for profile_name in ${PLATFORM_PROFILES}; do
        install -d ${D}${datadir}/${PN}/${profile_name}
        install -m 0644 ${UNPACKDIR}/${profile_name}/power-config-host0.json \
            ${D}${datadir}/${PN}/${profile_name}/
    done
}
