FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"

SRC_URI:append = " \
	file://0001-Support-persisting-tuple-and-string-properties.patch \
	file://NMISource.override.yml \
	file://sol-default.override.yml \
	file://powerOnHours.override.yml \
	file://chassis-capabilities.override.yml \
	file://ThermalMode.override.yml \
	file://host-interface-credential-bootstrapping.override.yml \
	"