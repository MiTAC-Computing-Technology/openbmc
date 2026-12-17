#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Always start an isolated bus; never operate on the BMC/system Mapper.
set -euo pipefail
if [[ ${1:-} != --private-bus ]]; then
    exec dbus-run-session -- /bin/bash "$0" --private-bus "$@"
fi
shift
: "${DBUS_SESSION_BUS_ADDRESS:?A private session bus is required}"
: "${MAPPER_TEST_FIXTURE:?Set this to the compiled mapper-parent-fixture}"
export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"

mode=retained
if [[ ${1:-} == --expect-lost ]]; then
    mode=lost
    shift
fi
[[ $# == 0 ]] || { printf '%s\n' 'Unexpected arguments' >&2; exit 2; }
mapper_work=${MAPPER_TEST_WORKDIR:-/data/build/2.18.0-MiOBMC_20261007/tmp/work/armv7ahf-vfpv4d16-openbmc-linux-gnueabi/phosphor-objmgr/1.0+git}
pldm_work=/data/build/2.18.0-MiOBMC_20261007/tmp/work/armv7ahf-vfpv4d16-openbmc-linux-gnueabi/pldm-mctp-nic/1.0
mapper_binary=${MAPPER_TEST_BINARY:-$mapper_work/packages-split/phosphor-objmgr/usr/libexec/phosphor-objmgr/mapperx}
qemu=${MAPPER_TEST_QEMU:-$pldm_work/recipe-sysroot-native/usr/bin/qemu-arm}
sysroot=${MAPPER_TEST_SYSROOT:-$mapper_work/recipe-sysroot}
mapper_pid=
fixture_pid=
cleanup() {
    if [[ -n $fixture_pid ]]; then
        kill "$fixture_pid" 2>/dev/null || true
        wait "$fixture_pid" 2>/dev/null || true
    fi
    if [[ -n $mapper_pid ]]; then
        kill "$mapper_pid" 2>/dev/null || true
        wait "$mapper_pid" 2>/dev/null || true
    fi
}
trap cleanup EXIT
busctl_private() { busctl --address="$DBUS_SESSION_BUS_ADDRESS" --timeout=2 "$@"; }
wait_for() {
    local n
    for ((n=0; n<80; ++n)); do
        if "$@" >/dev/null 2>&1; then return 0; fi
        sleep 0.05
    done
    printf 'Timed out waiting for %s\n' "$*" >&2
    return 1
}
get_parent() {
    busctl_private call xyz.openbmc_project.ObjectMapper \
        /xyz/openbmc_project/object_mapper xyz.openbmc_project.ObjectMapper \
        GetObject sas "/xyz/openbmc_project/pldm/nic/net1_eid$1" \
        1 xyz.openbmc_project.PLDM.NIC.FRU
}
get_manager() {
    busctl_private call xyz.openbmc_project.ObjectMapper \
        /xyz/openbmc_project/object_mapper xyz.openbmc_project.ObjectMapper \
        GetObject sas /xyz/openbmc_project/pldm/nic \
        1 xyz.openbmc_project.PLDM.NIC.MapperRegression
}
"$qemu" -L "$sysroot" \
    -E "LD_LIBRARY_PATH=${MAPPER_TEST_LIBRARY_PATH:-$sysroot/usr/lib}" \
    "$mapper_binary" &
mapper_pid=$!
wait_for busctl_private introspect xyz.openbmc_project.ObjectMapper \
    /xyz/openbmc_project/object_mapper
"$qemu" -L "$sysroot" "$MAPPER_TEST_FIXTURE" &
fixture_pid=$!
# Wait until Mapper has finished discovering the fixture's initial root.
# Endpoints are then created dynamically, exactly as AddEndpoint does.
wait_for get_manager
eids=(50 51 54 55 57 65 66 67 69 72 73)
for eid in "${eids[@]}"; do
    busctl_private call xyz.openbmc_project.PLDMMctpNIC \
        /xyz/openbmc_project/pldm/nic \
        xyz.openbmc_project.PLDM.NIC.MapperRegression Create y "$eid"
    wait_for get_parent "$eid"
done
printf '%s\n' 'Initial state: all 11 endpoint FRUs indexed.'
printf '%s\n' 'Initial EID 72 Mapper interface set:'
get_parent 72

declare -A touched=()
verify_all() {
    local eid actual expected missing=0
    for eid in "${eids[@]}"; do
        expected=retained
        if [[ $mode == lost && ${touched[$eid]:-0} == 1 ]]; then expected=lost; fi
        actual=lost
        if get_parent "$eid" >/dev/null 2>&1; then actual=retained; fi
        if [[ $actual != "$expected" ]]; then
            printf 'EID %s: expected %s, got %s\n' "$eid" "$expected" "$actual" >&2
            return 1
        fi
        if [[ $actual == lost ]]; then missing=$((missing + 1)); fi
        # Direct service access must remain healthy in both old and fixed cases.
        busctl_private call xyz.openbmc_project.PLDMMctpNIC \
            "/xyz/openbmc_project/pldm/nic/net1_eid$eid" \
            org.freedesktop.DBus.Properties GetAll s \
            xyz.openbmc_project.PLDM.NIC.FRU >/dev/null
        busctl_private get-property xyz.openbmc_project.PLDMMctpNIC \
            "/xyz/openbmc_project/pldm/nic/net1_eid$eid/controller0" \
            xyz.openbmc_project.PLDM.NIC.Controller Temperature >/dev/null
    done
    printf 'Check passed: %s FRUs missing in Mapper; all 11 directly readable.\n' "$missing"
}
verify_all
for action in '72 false' '72 true' '57 true' '72 false' '57 false' '72 true' '57 true'; do
    read -r eid connected <<< "$action"
    printf 'Rebuild EID %s, connected=%s\n' "$eid" "$connected"
    busctl_private call xyz.openbmc_project.PLDMMctpNIC \
        /xyz/openbmc_project/pldm/nic \
        xyz.openbmc_project.PLDM.NIC.MapperRegression Rebuild yb "$eid" "$connected"
    touched[$eid]=1
    verify_all
done
printf 'Mapper parent lifecycle regression passed (mode=%s).\n' "$mode"
