SUMMARY = "DMTF libspdm: SPDM requester/responder library"
DESCRIPTION = "Static libspdm libraries and headers, built against the system \
OpenSSL, for the MCTP SPDM requester driver (mitac-mctp-pcie-vdm-drivers)."
HOMEPAGE = "https://github.com/DMTF/libspdm"
LICENSE = "BSD-3-Clause"
LIC_FILES_CHKSUM = "file://LICENSE.md;md5=8f9b59a81a88da8e812af43728b72dd7"

# Plain git:// (not gitsm://), so no submodules are fetched: the OpenSSL
# headers then come from the sysroot (cryptlib_openssl's submodule include
# paths do not exist and are skipped). Do not switch to gitsm://, or the
# submodule's OpenSSL headers would shadow the system ones the library is
# linked against.
# nobranch=1: the release tag is not required to be on a named branch.
SRC_URI = "git://github.com/DMTF/libspdm.git;protocol=https;nobranch=1;destsuffix=${BP}"
# Tag 3.8.3 (lightweight tag).
SRCREV = "98253fee253c9e0b4313e64b373af3c7614c90e5"

S = "${UNPACKDIR}/${BP}"

DEPENDS = "openssl"

inherit cmake

def libspdm_arch(d):
    arch = d.getVar("TARGET_ARCH")
    if arch == "aarch64":
        return "aarch64"
    if arch.startswith("arm"):
        return "arm"
    if arch in ("x86_64",):
        return "x64"
    if arch in ("i586", "i686"):
        return "ia32"
    if arch.startswith("riscv64"):
        return "riscv64"
    bb.fatal("libspdm: unsupported TARGET_ARCH %s" % arch)

# TOOLCHAIN=NONE uses the OE cross toolchain as is.
# ENABLE_BINARY_BUILD=1 links the system OpenSSL instead of building the
# bundled one (this also disables EdDSA in libspdm 3.8.x).
# Static libraries with PIC: they are linked into a driver shared object.
EXTRA_OECMAKE = " \
    -DARCH=${@libspdm_arch(d)} \
    -DTOOLCHAIN=NONE \
    -DTARGET=Release \
    -DCRYPTO=openssl \
    -DENABLE_BINARY_BUILD=1 \
    -DCOMPILED_LIBCRYPTO_PATH=${STAGING_LIBDIR}/libcrypto.so \
    -DCOMPILED_LIBSSL_PATH=${STAGING_LIBDIR}/libssl.so \
    -DDISABLE_TESTS=1 \
    -DBUILD_LINUX_SHARED_LIB=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    "

# libspdm 3.8.x has no install rules for the static libraries: install the
# headers and every archive from the build tree by hand.
do_install() {
    install -d ${D}${includedir}/libspdm
    cp -R --no-preserve=ownership ${S}/include ${D}${includedir}/libspdm/

    install -d ${D}${libdir}/libspdm
    for a in ${B}/lib/*.a; do
        install -m 0644 "$a" ${D}${libdir}/libspdm/
    done
}

# Static only: nothing goes into the runtime package.
ALLOW_EMPTY:${PN} = "1"
FILES:${PN}-staticdev += "${libdir}/libspdm/*.a"
FILES:${PN}-dev += "${includedir}/libspdm"
