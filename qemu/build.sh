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

# Stage every generated asset before updating the live pair. Never put the
# scratch system image inside the directory being archived.
LAYOUT="${QEMU_BUILD_LAYOUT:-auto}"
case "$LAYOUT" in
    auto|both|legacy) ;;
    *) echo "[build] QEMU_BUILD_LAYOUT must be auto, both or legacy" >&2; exit 1 ;;
esac
BUILD="$(mktemp -d "$OUT_DIR/.build.XXXXXXXX")"
trap 'rm -rf "$BUILD"' EXIT
STAGE="$BUILD/root"
mkdir "$STAGE"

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
VIRTIO_NET_MODS=(failover net_failover virtio_net)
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

# An older toolchain can still build the original standalone image.
split_supported() {
    local mod
    command -v mke2fs >/dev/null && command -v qemu-img >/dev/null || return 1
    for mod in virtio_pci virtio_blk "${VIRTIO_NET_MODS[@]}" ext4 qemu_fw_cfg; do
        builtin_module "$mod" || [[ -n "$(find_module "$mod")" ]] || return 1
    done
    qemu-img create -q -f qcow2 -o compression_type=zstd "$BUILD/probe" 1M
}
if [[ "$LAYOUT" != legacy ]]; then
    if split_supported; then
        LAYOUT=both
    elif [[ "$LAYOUT" == both ]]; then
        echo "[build] split layout requires VirtIO, ext4, qemu_fw_cfg, mke2fs and QEMU with QCOW2 Zstd" >&2
        exit 1
    else
        echo "[build] split dependencies unavailable, building legacy only" >&2
        LAYOUT=legacy
    fi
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
chmod 0755 "$STAGE/system/bin/lite" "$STAGE/system/bin/linker64"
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
copy_module() {
    local mod="$1" src dst
    if builtin_module "$mod"; then return; fi
    src="$(find_module "$mod")"
    dst="$STAGE/$mod.ko"
    case "$src" in
        *.ko) cp "$src" "$dst" ;;
        *.xz) xz -dc "$src" > "$dst" ;;
        *.zst) zstd -dcq "$src" > "$dst" ;;
        *.gz) gzip -dc "$src" > "$dst" ;;
        '') echo "[build] WARNING: ${mod}.ko not found" >&2 ;;
    esac
}
for mod in "${REQUIRED_MODS[@]}" libcrc32c; do copy_module "$mod"; done

pack_initramfs() {
    (cd "$STAGE" && find . -print0 | cpio --null -o -H newc --quiet --owner=0:0) |
        bash "$OUT_DIR/compress-initramfs.sh" "$KERNEL_CONFIG" > "$1"
    chmod 0644 "$1"
}

echo "[build] packaging standalone initramfs..."
pack_initramfs "$BUILD/legacy"

if [[ "$LAYOUT" == both ]]; then
    echo "[build] packaging read-only system disk and VirtIO initramfs..."
    # Only /system belongs here. Leave /usr (including the CA symlink) in
    # the initramfs. No account files or writable data disk are copied.
    mv "$STAGE/system" "$BUILD/system"
    mkdir "$STAGE/system"
    touch "$STAGE/.lite-split"
    rm -f "$STAGE/e1000.ko"
    for mod in "${VIRTIO_NET_MODS[@]}"; do copy_module "$mod"; done
    system_mib="$(du -sm --apparent-size "$BUILD/system" | cut -f1)"
    truncate -s "$((system_mib + system_mib / 4 + 8))M" "$BUILD/system.raw"
    mke2fs -q -t ext4 -m 0 -O ^has_journal -d "$BUILD/system" -F "$BUILD/system.raw"
    qemu-img convert -f raw -O qcow2 -c -o compression_type=zstd \
        "$BUILD/system.raw" "$BUILD/system.qcow2"
    qemu-img check -q -f qcow2 "$BUILD/system.qcow2"
    chmod 0644 "$BUILD/system.qcow2"
    pack_initramfs "$BUILD/split-initramfs"
fi

if [[ -r "$KERNEL_SRC_PATH" ]]; then
    cp "$KERNEL_SRC_PATH" "$BUILD/kernel"
else
    sudo cat "$KERNEL_SRC_PATH" > "$BUILD/kernel"
fi
chmod 0644 "$BUILD/kernel"
if [[ ! -f "$OUT_DIR/data.img" ]]; then
    "$OUT_DIR/mkdata.sh"
fi

# Invalidate the old split pair first, including on legacy-only rebuilds.
# Auto selection requires BOTH files. Publish the small initramfs last.
if [[ -L "$OUT_DIR/split" ]]; then
    echo "[build] refusing to replace files through a split directory symlink" >&2
    exit 1
fi
rm -f "$OUT_DIR/split/initramfs.cpio.gz" "$OUT_DIR/split/system.qcow2"
mv -f "$BUILD/kernel" "$KERNEL_FILE"
mv -f "$BUILD/legacy" "$OUT_FILE"
if [[ "$LAYOUT" == both ]]; then
    mkdir -p "$OUT_DIR/split"
    mv "$BUILD/system.qcow2" "$OUT_DIR/split/system.qcow2"
    mv "$BUILD/split-initramfs" "$OUT_DIR/split/initramfs.cpio.gz"
    ls -lh "$OUT_DIR/split/system.qcow2" "$OUT_DIR/split/initramfs.cpio.gz"
fi
echo "[build] done:"
ls -lh "$OUT_FILE" "$KERNEL_FILE" "$OUT_DIR/data.img"
