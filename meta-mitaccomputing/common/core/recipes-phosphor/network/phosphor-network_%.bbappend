FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " \
    file://0001-Ignore-ethernet-interface-when-it-is-running-on-NC-S.patch \
    file://0002-Bind-ifindex-for-VLAN-interfaces-created-over-D-Bus.patch \
    file://0003-Write-VLAN-network-file-on-create.patch \
    file://0004-Persist-MAC-overrides-in-networkd.patch \
"
