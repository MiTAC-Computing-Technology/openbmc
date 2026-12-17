# Provide Mitac 256 MiB PFR-map offsets; meta-ast2700-pfr installs the
# same filename with SDK 64 MiB offsets. FILESEXTRAPATHS from this higher-
# priority layer makes the board conf win for the SDK do_install.
FILESEXTRAPATHS:prepend := "${THISDIR}/${PN}:"
