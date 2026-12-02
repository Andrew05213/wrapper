#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "usage: $0 Wrapper.arm64.latest.zip <new-rootfs-directory>" >&2
    exit 2
fi

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
archive="$1"
output="$2"
expected_sha=8de5da67e375038ff5a08761c71ccaf90ac5ec711a6d0924ba7328b5e116e0a6
printf '%s  %s\n' "$expected_sha" "$archive" | sha256sum --check --strict

if [[ -e "$output" || -L "$output" ]]; then
    echo "ARM64 runtime output already exists: $output" >&2
    exit 1
fi
mkdir -p "$(dirname "$output")"
stage="$(mktemp -d "$(dirname "$output")/.arm64-rootfs.XXXXXX")"
trap 'rm -rf "$stage"' EXIT

unzip -q "$archive" 'rootfs/system/bin/linker64' 'rootfs/system/lib64/*' -d "$stage"
rootfs="$stage/rootfs"
install -m 0644 -D "$repo/rootfs/system/etc/security/cacert.pem" "$rootfs/system/etc/security/cacert.pem"
install -m 0644 -D "$repo/rootfs/system/usr/share/zoneinfo/tzdata" "$rootfs/system/usr/share/zoneinfo/tzdata"
mkdir -p "$rootfs/usr/local/android"
cp -P "$repo/rootfs/usr/local/android/cert.pem" "$rootfs/usr/local/android/"
chmod 0755 "$rootfs/system/bin/linker64"
mv -T "$rootfs" "$output"
