MITAC_PRODUCT_ENABLE ?= "0"

MACHINE_FEATURES:append = "${@oe.utils.conditional('MITAC_PRODUCT_ENABLE', '1', ' mitac-product', '', d)}"
MACHINEOVERRIDES .= "${@oe.utils.conditional('MITAC_PRODUCT_ENABLE', '1', ':mitac-product', '', d)}"

# Force root to change the factory default password on first login.
EXTRA_USERS_PARAMS:append:pn-obmc-phosphor-image:mitac-product = " passwd-expire root;"
