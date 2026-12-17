#!/bin/bash
source /usr/libexec/amd_venice_apml_lib.sh

FRU_DEVICE="/sys/bus/i2c/devices/7-0050/eeprom"
HOST_COUNT=1
MAC_ADDRESS_BASE="0x2040"
PLATFORM_COMPACT_NAME="com.mitac.Hardware.Chassis.Model.M810Z6"

get_mac_addr_from_fru()
{
    echo "Get MAC Address [$1] from FRU".
    if [ -e $FRU_DEVICE ]; then
        local ETH_INTF_INDEX=$1
        local MAC_ADDRESS_OFFSET=$((MAC_ADDRESS_BASE + ETH_INTF_INDEX * 6))
        local MAC_ADDRESS=`fru-simple-read  -i $FRU_DEVICE -o $MAC_ADDRESS_OFFSET`
        echo "Identified MAC Address: $MAC_ADDRESS".
        eval "$2=$MAC_ADDRESS"
        return $?
    else
        local MAC_ADDRESS="FF:FF:FF:FF:FF:FF"
        echo "Can't find the FRU Device. Please double check the configuration of FRU EEROM in Kernel DTS. ($FRU_DEVICE)"
        echo "Here will return $MAC_ADDRESS to force using random EEPROM."
        eval "$2=$MAC_ADDRESS"
        return -1
    fi
}

exec_before_power_control () {
    echo "before_exec"
}

exec_after_power_control () {
    echo "after_exec"
}

action_keep_minimum_cooling () {
    mapfile array < <(ls /sys/bus/i2c/devices/14-004?/hwmon/*/pwm?)
    for i in "${array[@]}"
    do
        echo $i
        sh -c "echo '10'>$i"
    done
}

action_set_crt_to_host () {
    echo "Switch ownership of VGA/DP output to host."
    DAC_MUX_FILE="/sys/devices/platform/soc\@10000000/12c1d000.disp-intf/dp_src"
    if [ -e $DAC_MUX_FILE ]; then
        echo 0 >$DAC_MUX_FILE
    fi
}

action_set_crt_to_bmc () {
    echo "Switch ownership of VGA/DP output to bmc."
    DAC_MUX_FILE="/sys/devices/platform/soc\@10000000/12c1d000.disp-intf/dp_src"
    if [ -e $DAC_MUX_FILE ]; then
        # TODO: Either 1 or 2 depends on hardware design.
        echo 2 >$DAC_MUX_FILE
    fi
}

action_power_status_on () {
    # Check if SBTSI device exist.
    if [ ! -e /dev/sbtsi-4c ]; then
        # APML doesn't support hot-join so it is required to rescan.
        echo 1 > /sys/bus/i3c/devices/14c25000.i3c5/rescan
        bind_amd_venice_i3c_apml_device 5
    fi
}

action_power_transition_on () {
    action_set_crt_to_bmc
}

action_power_transition_off () {
    # Found that there are timing issue from reset and may not turned off screen.
    # The workaround is to move action_set_crt_to_host to action_power_status_off.
    # action_set_crt_to_host
    unbind_amd_venice_i3c_apml_device

    action_keep_minimum_cooling
}

action_power_status_off () {
    action_set_crt_to_host
}
