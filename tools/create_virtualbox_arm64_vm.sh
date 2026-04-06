#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

VM_NAME="${VM_NAME:-${1:-SNSX-ARM64}}"
ISO_PATH="${ISO_PATH:-${2:-${ROOT_DIR}/SNSX-VBox-ARM64.iso}}"
MEMORY_MB="${MEMORY_MB:-1024}"
REPLACE="${REPLACE:-0}"

if ! command -v VBoxManage >/dev/null 2>&1; then
    echo "VBoxManage was not found. Install Oracle VirtualBox first." >&2
    exit 1
fi

if [[ ! -f "${ISO_PATH}" ]]; then
    echo "ISO not found: ${ISO_PATH}" >&2
    echo "Build it first with: make vbox-arm64" >&2
    exit 1
fi

existing_arch=""
if VBoxManage showvminfo "${VM_NAME}" >/dev/null 2>&1; then
    existing_arch="$(VBoxManage showvminfo "${VM_NAME}" --machinereadable | awk -F= '/^platformArchitecture=/{gsub(/"/, "", $2); print $2}')"
    if [[ "${existing_arch}" != "ARM" && "${existing_arch}" != "arm" && -n "${existing_arch}" ]]; then
        if [[ "${REPLACE}" == "1" ]]; then
            echo "Replacing existing non-ARM VM: ${VM_NAME}"
            VBoxManage unregistervm "${VM_NAME}" --delete
        else
            echo "Existing VM '${VM_NAME}' is ${existing_arch}, not ARM64." >&2
            echo "Apple Silicon VirtualBox cannot boot x86 guests." >&2
            echo "Use a new VM name, or rerun with REPLACE=1 to recreate it as ARM64." >&2
            exit 1
        fi
    fi
fi

if ! VBoxManage showvminfo "${VM_NAME}" >/dev/null 2>&1; then
    VBoxManage createvm --name "${VM_NAME}" --platform-architecture arm --ostype Other_arm64 --register
fi

VBoxManage modifyvm "${VM_NAME}" \
    --memory "${MEMORY_MB}" \
    --vram 16 \
    --firmware efi \
    --chipset armv8virtual \
    --graphicscontroller qemuramfb \
    --audio-enabled off \
    --nic1 nat \
    --boot1 dvd \
    --boot2 disk \
    --boot3 none \
    --boot4 none

if ! VBoxManage showvminfo "${VM_NAME}" --machinereadable | grep -q '^storagecontrollername0="IDE"$'; then
    VBoxManage storagectl "${VM_NAME}" --name IDE --add ide --controller PIIX4 --bootable on
fi

VBoxManage storageattach "${VM_NAME}" \
    --storagectl IDE \
    --port 1 \
    --device 0 \
    --type dvddrive \
    --medium "${ISO_PATH}"

echo
echo "SNSX VirtualBox VM is ready."
echo "VM name: ${VM_NAME}"
echo "ISO: ${ISO_PATH}"
echo
echo "Start it from the VirtualBox GUI, or run:"
echo "VBoxManage startvm \"${VM_NAME}\" --type gui"
