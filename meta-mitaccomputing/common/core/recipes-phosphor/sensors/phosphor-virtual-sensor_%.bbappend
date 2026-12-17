FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " \
  file://virtual_sensor_config.json \
  file://0001-Add-Health-interface-to-virtual-sensors.patch \
"

do_install:append() {
    install -m 0644 ${UNPACKDIR}/virtual_sensor_config.json \
        ${D}${datadir}/phosphor-virtual-sensor/virtual_sensor_config.json
}
