#!/usr/bin/env bash
set -euo pipefail
REPO_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ROOTFS_DIR="${REPO_DIR}/rootfs"
BUSYBOX_DEB="$(ls -1 "${REPO_DIR}"/busybox-static_*_amd64.deb 2>/dev/null | head -1 || true)"
if [[ -z "$BUSYBOX_DEB" && "$(command -v apt-get || true)" != "" ]]; then
    echo "[build] busybox-static deb not found, downloading..."
    (cd "$REPO_DIR" && apt-get download busybox-static >/dev/null 2>&1 || true)
    BUSYBOX_DEB="$(ls -1 "${REPO_DIR}"/busybox-static_*_amd64.deb 2>/dev/null | head -1 || true)"
fi
OUT_DIR="${REPO_DIR}/qemu"
OUT_FILE="${OUT_DIR}/lite-initramfs.cpio.gz"
KERNEL_FILE="${OUT_DIR}/vmlinuz-lite-qemu"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

echo "[build] locating kernel..."
if [[ -n "${KERNEL_SRC:-}" && -f "$KERNEL_SRC" ]]; then
    KERNEL_SRC_PATH="$KERNEL_SRC"
else
    KERNEL_SRC_PATH="$(find /boot -maxdepth 1 -name 'vmlinuz-*' -readable 2>/dev/null | sort -V | tail -1 || true)"
    if [[ -z "$KERNEL_SRC_PATH" ]]; then
        KERNEL_SRC_PATH="$(ls -1 /boot/vmlinuz-* 2>/dev/null | sort -V | tail -1 || true)"
    fi
fi
if [[ -z "$KERNEL_SRC_PATH" || ! -f "$KERNEL_SRC_PATH" ]]; then
    echo "[build] no kernel found; set KERNEL_SRC=/path/to/vmlinuz" >&2
    exit 1
fi
KERNEL_VER="$(basename "$KERNEL_SRC_PATH" | sed 's/^vmlinuz-//')"
echo "[build] kernel: ${KERNEL_SRC_PATH} (${KERNEL_VER})"

KERNEL_CONFIG="${KERNEL_CONFIG:-$(dirname "$KERNEL_SRC_PATH")/config-${KERNEL_VER}}"
MODULES_DIR="${MODULES_DIR:-/lib/modules/${KERNEL_VER}}"
REQUIRED_MODS=(qemu_fw_cfg virtio virtio_ring virtio_pci_modern_dev virtio_pci_legacy_dev virtio_pci virtio_blk crc16 crc32c_generic jbd2 mbcache ext4 e1000)
find_module() {
    find "$MODULES_DIR/kernel" \
        \( -name "$1.ko" -o -name "$1.ko.xz" -o -name "$1.ko.zst" -o -name "$1.ko.gz" \) \
        -print -quit 2>/dev/null || true
}
builtin_module() {
    grep -Fq "/$1.ko" "$MODULES_DIR/modules.builtin" 2>/dev/null
}
if [[ "$MODULES_DIR" == "/lib/modules/${KERNEL_VER}" ]]; then
    for m in "${REQUIRED_MODS[@]}"; do
        if ! builtin_module "$m" && [[ -z "$(find_module "$m")" ]]; then
            echo "[build] some modules for ${KERNEL_VER} are missing, installing..."
            sudo apt-get update || true
            sudo apt-get install -y "linux-modules-${KERNEL_VER}" "linux-modules-extra-${KERNEL_VER}" || true
            break
        fi
    done
fi

echo "[build] extracting busybox..."
dpkg-deb -x "$BUSYBOX_DEB" "$STAGE"
# Debian's merged /usr package no longer supplies /bin/busybox.
if [[ ! -x "$STAGE/bin/busybox" ]]; then
    mkdir -p "$STAGE/bin"
    mv "$STAGE/usr/bin/busybox" "$STAGE/bin/busybox"
fi

echo "[build] copying rootfs (this may take a moment)..."
(cd "$ROOTFS_DIR" && tar --exclude=./dev --exclude=./proc --exclude=./data -cf - .) | (cd "$STAGE" && tar -xf -)

echo "[build] installing init..."
install -m 0755 "${OUT_DIR}/init" "$STAGE/init"
if [[ -n "${SSL_CERT_FILE:-}" || ! -s "$STAGE/system/etc/security/cacert.pem" ]]; then
    CA_BUNDLE="${SSL_CERT_FILE:-/etc/ssl/certs/ca-certificates.crt}"
    if [[ ! -s "$CA_BUNDLE" ]]; then
        echo "[build] CA bundle missing; install ca-certificates or set SSL_CERT_FILE" >&2
        exit 1
    fi
    install -D -m 0644 "$CA_BUNDLE" "$STAGE/system/etc/security/cacert.pem"
fi

echo "[build] copying kernel modules..."
# Only use modules from the target kernel. BusyBox insmod expects plain .ko.
for mod in "${REQUIRED_MODS[@]}" libcrc32c; do
    if builtin_module "$mod"; then continue; fi
    src="$(find_module "$mod")"
    dst="$STAGE/$mod.ko"
    case "$src" in
        *.ko) cp "$src" "$dst" ;;
        *.xz) xz -dc "$src" > "$dst" ;;
        *.zst) zstd -dcq "$src" > "$dst" ;;
        *.gz) gzip -dc "$src" > "$dst" ;;
        '') echo "[build] WARNING: ${mod}.ko not found" >&2 ;;
    esac
done

echo "[build] packaging initramfs..."
# Keep the launcher filename for all codecs. Never replace a working image
# with the partial output of a failed compressor.
archive="$(mktemp "${OUT_FILE}.XXXXXX")"
trap 'rm -rf "$STAGE"; rm -f "$archive"' EXIT
(cd "$STAGE" && find . -print0 | cpio --null -o -H newc --quiet) |
    bash "${OUT_DIR}/compress-initramfs.sh" "$KERNEL_CONFIG" > "$archive"
chmod 0644 "$archive"
mv -f "$archive" "$OUT_FILE"

if [[ -r "$KERNEL_SRC_PATH" ]]; then
    cp -f "$KERNEL_SRC_PATH" "$KERNEL_FILE"
else
    echo "[build] kernel not readable, copying with sudo..."
    sudo cp -f "$KERNEL_SRC_PATH" "$KERNEL_FILE"
fi
sudo chmod 0644 "$KERNEL_FILE" 2>/dev/null || chmod 0644 "$KERNEL_FILE"

if [[ ! -f "${OUT_DIR}/data.img" ]]; then
    echo "[build] data disk missing, creating..."
    "${OUT_DIR}/mkdata.sh"
fi

echo "[build] done:"
ls -lh "$OUT_FILE" "$KERNEL_FILE" "${OUT_DIR}/data.img"
