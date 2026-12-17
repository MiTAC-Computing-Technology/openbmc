SUMMARY = "PLDM over MCTP NIC discovery and telemetry service"
DESCRIPTION = "Discovers PLDM FRU/PDR topology and sensors and bridges NIC temperatures to ExternalSensor."
LICENSE = "Apache-2.0"
LIC_FILES_CHKSUM = "file://${COREBASE}/meta/files/common-licenses/Apache-2.0;md5=89aea4e17d99a7cacdbeed46a0096b10"

FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI = " \
    file://meson.build \
    file://meson_options.txt \
    file://main.cpp \
    file://mctp_transport.hpp \
    file://mctp_transport.cpp \
    file://pldm_client.hpp \
    file://pldm_client.cpp \
    file://pldm_fru.hpp \
    file://pldm_fru.cpp \
    file://pldm_pdr.hpp \
    file://pldm_pdr.cpp \
    file://pldm_model.hpp \
    file://pldm_model.cpp \
    file://dbus_server.hpp \
    file://dbus_server.cpp \
    file://external_sensor_bridge.hpp \
    file://external_sensor_bridge.cpp \
    file://mctp-pldm-nic-driver.hpp \
    file://mctp-pldm-nic-driver.cpp \
    file://test_pldm.cpp \
    file://README.md \
    file://xyz.openbmc_project.PLDMMctpNIC.service \
    "

S = "${WORKDIR}/sources"
UNPACKDIR = "${S}"

DEPENDS = " \
    boost \
    libpldm \
    mitac-mctp-pcie-vdm-core \
    phosphor-logging \
    sdbusplus \
    systemd \
    "

RDEPENDS:${PN}:append = " dbus-sensors mitac-mctp-pcie-vdm-core"

inherit meson pkgconfig systemd

SYSTEMD_SERVICE:${PN} = "xyz.openbmc_project.PLDMMctpNIC.service"

FILES:${PN} += "${libdir}/mitac-mctp-pcie-vdm-drivers/libmctp-pldm-nic-driver.so"
