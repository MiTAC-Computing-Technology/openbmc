FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

inherit obmc-phosphor-systemd systemd

RDEPENDS:${PN}:append = " bash"

SRC_URI:append = " \
    file://0002-Support-MUXDEV-and-MUXCH-so-that-configuration-file-.patch \
    file://0003-Recreate-mux-channels-when-deviceIsCreated-return-po.patch \
    file://0004-Adjusted-getBusFRUs-to-avoid-MUX-channels-setting-be.patch \
    file://0005-Changed-the-default-16Bits-detect-mode-from-MODE_1-t.patch \
    file://0006-Fixed-the-issue-that-isDevice16BitMode2-is-unable-to.patch \
    file://0007-Change-the-namespace-of-replace_all-to-fix-build-iss.patch \
    file://0008-Fixed-the-issue-of-invalid-config-when-type-of-I2CMu.patch \
    file://0009-Support-the-association-of-cooling-and-cooledby-for-.patch \
    file://0010-Add-support-for-4KB-0x1000-FRU-header-offset.patch \
    file://0011-Preserve-RedfishMessageArgs-as-strings.patch \
    file://1001-Updated-legacy.json-to-support-MuxIdleMode-and-MuxCh.patch \
    file://1002-Updated-legacy.json-to-support-sensors-used-by-MiOBM.patch \
    file://1003-Extended-to-support-the-device-type-of-Fan.patch \
    file://1004-Fixed-the-issue-that-the-powering-powered_by-associa.patch \
    file://1005-Fix-PartNumber-property-being-converted-to-an-integer-in-DBus.patch \
    file://1006-Add-PEX89000-temperature-sensor-schema.patch \
    file://1007-Allow-SBRMI-DIMM-temperature-sensor-names.patch \
    file://1008-entity-manager-Support-I3C_PID-hwmon-sensors.patch \
    file://1009-Fix-error-when-changing-PID-properties-via-DBus.patch \
    file://1010-Add-hwmon-attribute-Source-to-threshold-schema.patch \
    "
