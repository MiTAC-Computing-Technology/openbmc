#!/bin/bash
# ==============================================================================
# amd_venice_apml_lib.sh
#
# Shared helper library: bind / unbind AMD Venice I3C APML devices.
#
# Usage (from a platform service script):
#     source /usr/libexec/amd_venice_apml_lib.sh
#
#     bind_amd_venice_i3c_apml_device   "${CPU0_I3C_BUS_NUM}"
#     unbind_amd_venice_i3c_apml_device "${CPU0_I3C_BUS_NUM}"
#
# Return values:
#     0 : all device operations succeeded
#     1 : invalid or missing argument
#     2 : at least one device operation failed (remaining devices are still
#         processed)
#
# Notes:
#     - This file is meant to be sourced, not executed.
#     - It does not change the caller's shell options (no set -e / set -u).
# ==============================================================================

# --- Guard against being sourced more than once -------------------------------
[[ -n "${_AMD_VENICE_APML_LIB_LOADED:-}" ]] && return 0
_AMD_VENICE_APML_LIB_LOADED=1

# ==============================================================================
# Configuration
# ==============================================================================

readonly SYSFS_I3C_DRIVERS="/sys/bus/i3c/drivers"
readonly SYSFS_PLATFORM_DRIVERS="/sys/bus/platform/drivers"

# I3C device table: one entry per driver, plus the device address suffixes
# that driver manages. The full device name is "<I3C_BUS_NUM>-<suffix>".
#
#   Format: "<label>|<driver name>|<suffix1> <suffix2> <suffix3>"
#
readonly -a APML_I3C_DEVICE_GROUPS=(
    "sbtsi |sbtsi_venice_i3c|118  22400000119 2240000011a 22400000120"
    "sbrmi |sbrmi_venice_i3c|1118 22400001119 2240000111a 22400001120"
    "scoob |mctp-i3c        |2118 22400002119 2240000211a 22400002120"
)

# Platform device table (not on I3C, so no bus number is needed).
#
#   Format: "<label>|<driver name>|<device name>"
#
readonly -a APML_PLATFORM_DEVICES=(
    "alertl|apml_alertl|alertl_sock0"
)

# ==============================================================================
# Internal helpers (prefixed with "_", treat as private)
# ==============================================================================

_apml_log()  { echo "[apml] $*"; }
_apml_err()  { echo "[apml] ERROR: $*" >&2; }

# Strip leading and trailing whitespace from a string.
_apml_trim() {
    local s="$1"
    s="${s#"${s%%[![:space:]]*}"}"
    s="${s%"${s##*[![:space:]]}"}"
    printf '%s' "$s"
}

# Bind or unbind a single device.
#   $1: action      (bind | unbind)
#   $2: driver dir  (e.g. /sys/bus/i3c/drivers/sbtsi_venice_i3c)
#   $3: device name (e.g. 0-118)
# Returns 0 on success, 1 on failure (the reason is printed to stderr).
_apml_write_device() {
    local action="$1" driver_dir="$2" device="$3"
    local errmsg

    if [[ ! -d "${driver_dir}" ]]; then
        _apml_err "${action} ${device}: driver not found: ${driver_dir}"
        return 1
    fi

    if ! errmsg=$( { echo "${device}" > "${driver_dir}/${action}"; } 2>&1 ); then
        _apml_err "${action} ${device} via ${driver_dir}: ${errmsg}"
        return 1
    fi
    return 0
}

# Core routine: apply one action to every device in the tables above.
#   $1: action         (bind | unbind)
#   $2: I3C bus number
_apml_apply_all() {
    local action="$1" bus="$2"
    local rc=0
    local entry label driver devices suffix

    # --- Validate arguments ---
    if [[ -z "${bus}" ]]; then
        _apml_err "${action}: I3C bus number is required"
        return 1
    fi
    if [[ ! "${bus}" =~ ^[0-9]+$ ]]; then
        _apml_err "${action}: invalid I3C bus number '${bus}'"
        return 1
    fi

    # --- I3C devices ---
    for entry in "${APML_I3C_DEVICE_GROUPS[@]}"; do
        IFS='|' read -r label driver devices <<< "${entry}"
        label=$(_apml_trim "${label}")
        driver=$(_apml_trim "${driver}")

        _apml_log "${action} ${label} (bus ${bus})"
        for suffix in ${devices}; do
            _apml_write_device "${action}" \
                "${SYSFS_I3C_DRIVERS}/${driver}" \
                "${bus}-${suffix}" || rc=2
        done
    done

    # --- Platform devices ---
    for entry in "${APML_PLATFORM_DEVICES[@]}"; do
        IFS='|' read -r label driver devices <<< "${entry}"
        _apml_log "${action} ${label}"
        _apml_write_device "${action}" \
            "${SYSFS_PLATFORM_DRIVERS}/${driver}" \
            "${devices}" || rc=2
    done

    return "${rc}"
}

# ==============================================================================
# Public API
# ==============================================================================

# bind_amd_venice_i3c_apml_device <cpu_i3c_bus_num>
bind_amd_venice_i3c_apml_device() {
    _apml_apply_all bind "$1"
}

# unbind_amd_venice_i3c_apml_device <cpu_i3c_bus_num>
unbind_amd_venice_i3c_apml_device() {
    _apml_apply_all unbind "$1"
}
