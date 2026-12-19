#!/usr/bin/env bash
# Read a newc archive on stdin. Linux detects the compression by magic bytes.
set -euo pipefail
config="${1:-}"
codec="${INITRAMFS_COMPRESSOR:-auto}"

supports() {
    [[ -r "$config" ]] && grep -qx "CONFIG_RD_${1^^}=y" "$config"
}

if [[ "$codec" == auto ]]; then
    codec=gzip
    for candidate in lz4 zstd; do
        if supports "$candidate" && command -v "$candidate" >/dev/null; then
            codec="$candidate"
            break
        fi
    done
fi

case "$codec" in
    # Linux's initramfs decoder requires the legacy LZ4 stream (02 21 4c 18).
    lz4)  compress=(lz4 -l -9 -q -c) ;;
    zstd) compress=(zstd -3 -q -c) ;;
    gzip) compress=(gzip -n -9 -c) ;;
    *) echo "[build] unknown INITRAMFS_COMPRESSOR" >&2; exit 1 ;;
esac
if [[ -r "$config" ]] && ! supports "$codec"; then
    echo "[build] kernel config lacks CONFIG_RD_${codec^^}=y" >&2
    exit 1
fi
echo "[build] initramfs compressor: ${compress[*]}" >&2
exec "${compress[@]}"
