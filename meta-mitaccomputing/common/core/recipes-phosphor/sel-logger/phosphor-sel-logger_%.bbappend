# PACKAGECONFIG:append = " log-threshold log-pulse send-to-logger"
FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"
PACKAGECONFIG:append = "log-threshold sel-delete log-watchdog log-host log-alarm "

SRC_URI:append = "\
    file://0001-Support-SensorThresholdFatalHigh-and-SensorThreshold.patch \
    file://0002-impv-Add-power-off-event-logs-for-watchdog-timeout.patch \
    file://0003-impv-Add-FRB-2-event-logs-for-FRB-2-timeout.patch \
    "
