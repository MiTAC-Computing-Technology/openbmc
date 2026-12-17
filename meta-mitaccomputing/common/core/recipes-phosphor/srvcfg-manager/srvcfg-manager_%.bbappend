FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = "\
    file://0001-meson-add-option-to-disable-dropbear-D-Bus-object.patch \
    "

EXTRA_OEMESON:append:mitac-product = " -Ddropbear=disabled"
