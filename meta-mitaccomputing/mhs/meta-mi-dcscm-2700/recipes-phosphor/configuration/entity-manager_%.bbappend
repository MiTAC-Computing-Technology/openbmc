FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

inherit obmc-phosphor-systemd systemd

RDEPENDS:${PN}:append = " bash"

SRC_URI:append = " \
    file://com.mitac.Hardware.Chassis.Model.M810Z6/ \
    file://blacklist.json \
    "

do_install:append() {
    # SDK/PFR bbappends used to rm -rf configurations/ (wiping schemas/). They
    # now only remove *.json; still restore schemas defensively so EM can open
    # configurations/schemas/global.json.
    install -d ${D}${datadir}/${PN}/configurations/schemas
    install -m 0644 ${S}/schemas/*.json \
        ${D}${datadir}/${PN}/configurations/schemas/

    # Drop Aspeed reference boards (ast2700-evb / ast2700-dcscm, Probe: TRUE).
    # Keep Mitac platform-profile JSON only.
    rm -f ${D}${datadir}/${PN}/configurations/ast2700-dcscm.json \
          ${D}${datadir}/${PN}/configurations/ast2700-evb.json

    for profile_name in ${PLATFORM_PROFILES}; do
        install -m 0644 ${UNPACKDIR}/${profile_name}/*.json \
            ${D}${datadir}/${PN}/configurations/
    done

    # Prefer meta-ast2700-pfr FRU blacklist (I2C buses used for PFR/MCTP).
    # The pfr-layer SRC_URI ships blacklist.json but does not install it;
    # meta-ast2700-sdk installs an EVB blacklist that is wrong for DC-SCM.
    install -m 0444 ${UNPACKDIR}/blacklist.json \
        ${D}${datadir}/${PN}/blacklist.json
}
