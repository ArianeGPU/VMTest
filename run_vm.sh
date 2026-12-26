#!/usr/bin/env bash
set -euo pipefail

QEMU_VERSION="${QEMU_VERSION:-9.2.0}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SIM_REPO="$(cd "${SCRIPT_DIR}/.." && pwd)"
WORKSPACE_DIR="$(cd "${SIM_REPO}/.." && pwd)"

KMD_REPO="${KMD_REPO:-${WORKSPACE_DIR}/KernelDriver}"
DRIVER_REPO="${DRIVER_REPO:-${WORKSPACE_DIR}/VulkanDriver}"
VRAM_MB="${VRAM_MB:-64}"
MEM="${MEM:-2G}"
CPUS="${CPUS:-4}"
SSH_PORT="${SSH_PORT:-2222}"

HOST_OS="$(uname -s)"
HOST_ARCH="$(uname -m)"

case "${HOST_OS}" in
    Linux)  LIB_EXT="so" ;;
    Darwin) LIB_EXT="dylib" ;;
    *)
        echo "error: unsupported OS: ${HOST_OS}" >&2
        exit 1
        ;;
esac

QEMU_SRC_DIR="${SCRIPT_DIR}/.cache/qemu-${QEMU_VERSION}"
QEMU_BUILD_DIR="${QEMU_SRC_DIR}/build"

case "${HOST_ARCH}" in
    x86_64)
        GUEST_ARCH="x86_64"
        QEMU_BIN="${QEMU_BUILD_DIR}/qemu-system-x86_64"
        EDK2_CODE="${QEMU_BUILD_DIR}/pc-bios/edk2-x86_64-code.fd"
        EDK2_VARS_TEMPLATE="${QEMU_BUILD_DIR}/pc-bios/edk2-i386-vars.fd"
        MACHINE_FLAGS=(-M q35 -accel kvm -cpu host)
        ;;
    arm64|aarch64)
        GUEST_ARCH="aarch64"
        QEMU_BIN="${QEMU_BUILD_DIR}/qemu-system-aarch64"
        EDK2_CODE="${QEMU_BUILD_DIR}/pc-bios/edk2-aarch64-code.fd"
        EDK2_VARS_TEMPLATE="${QEMU_BUILD_DIR}/pc-bios/edk2-arm-vars.fd"
        if [[ "${HOST_OS}" == "Darwin" ]]; then
            MACHINE_FLAGS=(-M virt,highmem=on -accel hvf -cpu host)
        else
            MACHINE_FLAGS=(-M virt,highmem=on -accel kvm -cpu host)
        fi
        ;;
    *)
        echo "error: unsupported arch: ${HOST_ARCH}" >&2
        exit 1
        ;;
esac

VM_DIR="${VM_DIR:-${SCRIPT_DIR}/vm/${GUEST_ARCH}}"

if [[ -z "${VM_IMAGE:-}" ]]; then
    shopt -s nullglob
    candidates=(
        "${VM_DIR}/Image/"*.raw
        "${VM_DIR}/Image/"*.qcow2
        "${VM_DIR}/Image/"*.img
        "${VM_DIR}/"*.raw
        "${VM_DIR}/"*.qcow2
        "${VM_DIR}/"*.img
    )
    shopt -u nullglob
    if [[ ${#candidates[@]} -eq 0 ]]; then
        echo "error: no disk image (.raw/.qcow2/.img) found in ${VM_DIR}" >&2
        exit 1
    fi
    VM_IMAGE="${candidates[0]}"
fi

case "${VM_IMAGE}" in
    *.qcow2) VM_FORMAT="qcow2" ;;
    *)       VM_FORMAT="raw" ;;
esac

EDK2_VARS="${EDK2_VARS:-${VM_DIR}/efivars.fd}"
SIM_LIB="${SIM_LIB:-${SIM_REPO}/zig-out/lib/libmercure_sim.${LIB_EXT}}"

for required in "${QEMU_BIN}" "${SIM_LIB}" "${VM_IMAGE}" "${EDK2_CODE}" "${EDK2_VARS_TEMPLATE}"; do
    if [[ ! -e "${required}" ]]; then
        echo "error: missing ${required} (run ./build_qemu.sh and zig build first)" >&2
        exit 1
    fi
done

if [[ ! -f "${EDK2_VARS}" ]]; then
    cp "${EDK2_VARS_TEMPLATE}" "${EDK2_VARS}"
fi

VIRTFS_FLAGS=()
if [[ -d "${KMD_REPO}" ]]; then
    VIRTFS_FLAGS+=(-virtfs "local,path=${KMD_REPO},mount_tag=kmd,security_model=none")
fi
if [[ -d "${DRIVER_REPO}" ]]; then
    VIRTFS_FLAGS+=(-virtfs "local,path=${DRIVER_REPO},mount_tag=driver,security_model=none")
fi

echo "==> Launching ${GUEST_ARCH} Debian VM (${VM_IMAGE}) with ${SIM_LIB} (Ctrl-A X to quit)"
exec "${QEMU_BIN}" \
    -L "${QEMU_BUILD_DIR}/pc-bios" \
    "${MACHINE_FLAGS[@]}" \
    -smp "${CPUS}" \
    -m "${MEM}" \
    -nographic \
    -drive "if=pflash,format=raw,readonly=on,file=${EDK2_CODE}" \
    -drive "if=pflash,format=raw,file=${EDK2_VARS}" \
    -drive "id=hd0,file=${VM_IMAGE},format=${VM_FORMAT},if=none" \
    -device virtio-blk-pci,drive=hd0,bootindex=1 \
    -netdev "user,id=net0,hostfwd=tcp::${SSH_PORT}-:22" \
    -device virtio-net-pci,netdev=net0 \
    ${VIRTFS_FLAGS[@]+"${VIRTFS_FLAGS[@]}"} \
    -device "ariane-pci,model=${SIM_LIB},vram_mb=${VRAM_MB}" \
    "$@"
