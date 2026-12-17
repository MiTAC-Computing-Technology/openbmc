FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

# Broadcom SAS controller and drive temperature sensors. The probed D-Bus
# objects are published by brcm-vdm-storelib7-gadget; ConfigurationParent
# relies on 0003-Support-configuration-only-inventory-records.patch, applied
# by recipes-ocp-nic/configuration/entity-manager_%.bbappend.
SRC_URI:append = "\
    file://mitac_brcm_sas_controller.json \
    file://mitac_brcm_sas_drive_temperature.json \
    "

do_install:append() {
    install -m 0644 -D ${UNPACKDIR}/mitac_brcm_sas_*.json ${D}${datadir}/${PN}/configurations/
}

do_compile:append() {
    for config in ${UNPACKDIR}/mitac_brcm_sas_*.json; do
        ${PYTHON} ${S}/scripts/validate_configs.py \
            --schema ${S}/schemas/global.json \
            --config ${config} \
            --threads 1 --verbose
    done
}
