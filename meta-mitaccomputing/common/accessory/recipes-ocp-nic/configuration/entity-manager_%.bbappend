FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

inherit obmc-phosphor-systemd systemd

PACKAGECONFIG:append = " validate-json"

SRC_URI:append= "\
    file://0001-Allow-thresholds-on-ExternalSensor.patch \
    file://0002-Allow-templated-EntityInstance-on-ExternalSensor.patch \
    file://0003-Support-configuration-only-inventory-records.patch \
    file://0004-Log-configuration-only-records-to-journal-only.patch \
    file://mitac_ocpnic_nvidia_connectx7-ocp3p0.json \
    file://mitac_ocpnic_broadcom_BCM9.json \
    file://mitac_ocpnic_pldm_mctp_temperature.json \
    file://mitac_ocpnic_pldm_mctp_optical_temperature.json \
    file://test_pldm_nic_sensor_config.py \
    "

RDEPENDS:${PN}:append = " bash"

do_install:append() {
    install -m 0644 -D ${UNPACKDIR}/mitac_ocpnic_*.json ${D}${datadir}/${PN}/configurations/

    # Some configuration required to be removed to avoid contention.
    rm -f ${D}${datadir}/${PN}/configurations/cx7_ocp.json
}

do_compile:append() {
    ${PYTHON} ${S}/scripts/validate_configs.py \
        --schema ${S}/schemas/global.json \
        --config ${UNPACKDIR}/mitac_ocpnic_pldm_mctp_temperature.json \
        --threads 1 --verbose
    ${PYTHON} ${S}/scripts/validate_configs.py \
        --schema ${S}/schemas/global.json \
        --config ${UNPACKDIR}/mitac_ocpnic_pldm_mctp_optical_temperature.json \
        --threads 1 --verbose
    ${PYTHON} ${UNPACKDIR}/test_pldm_nic_sensor_config.py \
        --config-dir ${UNPACKDIR}
}
