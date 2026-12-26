#!/usr/bin/env bash
set -euo pipefail

QEMU_VERSION="${QEMU_VERSION:-9.2.0}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CACHE_DIR="${SCRIPT_DIR}/.cache"
TARBALL="${CACHE_DIR}/qemu-${QEMU_VERSION}.tar.xz"
SRC_DIR="${CACHE_DIR}/qemu-${QEMU_VERSION}"
BUILD_DIR="${SRC_DIR}/build"
PATCH_FILE="${SCRIPT_DIR}/qemu.patch"
HVF_SME_PATCH="${SCRIPT_DIR}/hvf_sme.patch"
DEVICE_SRC="${SCRIPT_DIR}/ariane_pci.c"
REGS_HDR="${SCRIPT_DIR}/ariane_regs.h"
ABI_HDR="${SCRIPT_DIR}/ariane_sim_abi.h"

for required in "${DEVICE_SRC}" "${REGS_HDR}" "${ABI_HDR}"; do
    if [[ ! -f "${required}" ]]; then
        echo "error: missing ${required}" >&2
        exit 1
    fi
done

HOST_OS="$(uname -s)"
HOST_ARCH="$(uname -m)"

case "${HOST_OS}" in
    Linux)
        ACCEL_FLAGS=(--enable-kvm)
        JOBS="$(nproc)"
        ;;
    Darwin)
        ACCEL_FLAGS=(--enable-hvf)
        JOBS="$(sysctl -n hw.ncpu)"
        ;;
    *)
        echo "error: unsupported OS: ${HOST_OS}" >&2
        exit 1
        ;;
esac

case "${HOST_ARCH}" in
    x86_64)
        QEMU_TARGET="x86_64-softmmu"
        QEMU_BIN_NAME="qemu-system-x86_64"
        EDK2_TARGETS=(pc-bios/edk2-x86_64-code.fd pc-bios/edk2-i386-vars.fd)
        ;;
    arm64|aarch64)
        QEMU_TARGET="aarch64-softmmu"
        QEMU_BIN_NAME="qemu-system-aarch64"
        EDK2_TARGETS=(pc-bios/edk2-aarch64-code.fd pc-bios/edk2-arm-vars.fd)
        ;;
    *)
        echo "error: unsupported arch: ${HOST_ARCH}" >&2
        exit 1
        ;;
esac

mkdir -p "${CACHE_DIR}"

if [[ ! -f "${TARBALL}" ]]; then
    echo "==> Downloading QEMU ${QEMU_VERSION}..."
    curl -fL "https://download.qemu.org/qemu-${QEMU_VERSION}.tar.xz" -o "${TARBALL}.tmp"
    mv "${TARBALL}.tmp" "${TARBALL}"
fi

if [[ ! -d "${SRC_DIR}" ]]; then
    echo "==> Extracting QEMU ${QEMU_VERSION}..."
    tar -xf "${TARBALL}" -C "${CACHE_DIR}"
fi

# Always sync ariane_pci.c, ariane_regs.h, and ariane_sim_abi.h so re-running this script does a fast incremental rebuild
cp "${DEVICE_SRC}" "${SRC_DIR}/hw/misc/ariane_pci.c"
cp "${REGS_HDR}" "${SRC_DIR}/hw/misc/ariane_regs.h"
cp "${ABI_HDR}" "${SRC_DIR}/hw/misc/ariane_sim_abi.h"

if ! grep -q "CONFIG_ARIANE_PCI" "${SRC_DIR}/hw/misc/meson.build"; then
    echo "==> Applying qemu.patch..."
    patch -d "${SRC_DIR}" -p1 < "${PATCH_FILE}"
fi

if [[ -f "${HVF_SME_PATCH}" ]] && ! grep -q "ID_AA64PFR1, SME, 0" "${SRC_DIR}/target/arm/hvf/hvf.c"; then
    echo "==> Applying hvf_sme.patch (Apple M4+ HVF fix)..."
    patch -d "${SRC_DIR}" -p1 < "${HVF_SME_PATCH}"
fi

BASE_PYTHON="${PYTHON_BIN:-}"
if [[ -z "${BASE_PYTHON}" ]]; then
    for candidate in /opt/homebrew/opt/python@3.12/bin/python3.12 \
                     /opt/homebrew/opt/python@3.13/bin/python3.13 \
                     /opt/homebrew/bin/python3 \
                     /usr/local/bin/python3 \
                     python3.12 python3.13 python3.11 python3; do
        if command -v "${candidate}" >/dev/null 2>&1; then
            BASE_PYTHON="$(command -v "${candidate}")"
            break
        fi
    done
fi

HOST_VENV="${CACHE_DIR}/host-venv"
if [[ ! -x "${HOST_VENV}/bin/python3" ]]; then
    echo "==> Creating host Python venv (${BASE_PYTHON})..."
    "${BASE_PYTHON}" -m venv "${HOST_VENV}"
    "${HOST_VENV}/bin/pip" install --quiet distlib
fi
PYTHON_BIN="${HOST_VENV}/bin/python3"

if [[ ! -f "${BUILD_DIR}/build.ninja" ]]; then
    echo "==> Configuring QEMU (${QEMU_TARGET})..."
    mkdir -p "${BUILD_DIR}"
    (
        cd "${BUILD_DIR}"
        ../configure \
            --python="${PYTHON_BIN}" \
            --target-list="${QEMU_TARGET}" \
            "${ACCEL_FLAGS[@]}" \
            --enable-virtfs \
            --disable-docs \
            --disable-gtk \
            --disable-sdl \
            --disable-cocoa \
            --disable-spice \
            --disable-vnc \
            --disable-user \
            --disable-guest-agent
    )
fi

echo "==> Building ${QEMU_BIN_NAME} and UEFI firmware (${JOBS} jobs)..."
ninja -C "${BUILD_DIR}" -j "${JOBS}" "${QEMU_BIN_NAME}" "${EDK2_TARGETS[@]}"

echo "==> Done: ${BUILD_DIR}/${QEMU_BIN_NAME}"
