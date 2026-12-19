# wrapper-lite QEMU

Run wrapper-lite inside `qemu-system-x86_64`.

## Layout

```text
wrapper-lite-qemu.cpp       # launcher source (repository root)
wrapper-lite-qemu           # launcher binary
qemu/
├── vmlinuz-lite-qemu
├── lite-initramfs.cpio.gz
├── data.img
├── build.sh
├── mkdata.sh
├── init
└── README.md
```

## Build QEMU assets

```bash
sudo apt-get install cpio lz4 zstd xz-utils e2fsprogs
apt-get download busybox-static
./qemu/build.sh
```

Build Lite first. The default `INITRAMFS_COMPRESSOR=auto` selects the first
available encoder supported by the **guest** kernel, in this order.

| Encoder | Required config | Build settings |
|---|---|---|
| LZ4 | `CONFIG_RD_LZ4=y` | `lz4 -l -9` (legacy stream) |
| Zstd | `CONFIG_RD_ZSTD=y` | `zstd -3` |
| gzip | `CONFIG_RD_GZIP=y` | `gzip -n -9` |

The script looks for `config-<version>` beside `vmlinuz-<version>`. When the
config is unavailable, auto keeps gzip. For a custom kernel, set `KERNEL_SRC`,
`KERNEL_CONFIG` and the matching `MODULES_DIR` (the directory containing
`kernel/` and `modules.builtin`). Never mix modules from different kernels.

Use `INITRAMFS_COMPRESSOR=zstd ./qemu/build.sh` for a smaller image, or
`INITRAMFS_COMPRESSOR=gzip ./qemu/build.sh` for tools expecting gzip. An
explicit choice requires the encoder and must match the config when present.
All modes keep the launcher path `qemu/lite-initramfs.cpio.gz`. Linux detects
the format from the bytes. Standard LZ4 frames cannot replace the legacy stream.
Hosts running an already built bundle need no encoder.

## Build launcher

```bash
c++ -std=c++11 -O2 -o wrapper-lite-qemu wrapper-lite-qemu.cpp
```

## Run

```bash
./wrapper-lite-qemu --help
./wrapper-lite-qemu --login user:pass --base-dir /data
./wrapper-lite-qemu
```

Launcher options such as `--memory`, `--smp`, `--accel` and `--tb-size` are
consumed by the launcher. Other arguments are forwarded line-by-line to
wrapper-lite inside the guest. See the main README for the full option list.

TCG's translation cache is limited to 64 MiB by default, independently of the
512 MB guest RAM setting. This prevents QEMU's automatic code cache (which can
reach 1 GiB) from growing as more tracks are processed. Use `--tb-size 128`
if a larger cache improves throughput on your host. This option has no effect
on KVM, HVF or WHPX.

## Acceleration

- Linux: auto-detect KVM.
- macOS: try HVF, fall back to TCG.
- Windows: try WHPX, fall back to TCG.

Force acceleration:

```bash
./wrapper-lite-qemu --accel kvm ...
./wrapper-lite-qemu --accel hvf ...
./wrapper-lite-qemu --accel whpx ...
./wrapper-lite-qemu --accel tcg ...
```

Windows WHPX uses:

```text
-accel whpx,kernel-irqchip=off
-cpu qemu64-v1
```

## Environment variables

| Variable | Default | Description |
|----------|---------|-------------|
| `HOST_PORT` | `12340` | host port |
| `GUEST_PORT` | `12340` | guest port |
| `MEMORY` | `512` | guest memory in MB |
| `SMP` | `2` | guest CPU count |
| `LITE_DNS` | — | forwarded as `--dns`; defaults to slirp DNS `10.0.2.3` inside the guest |
| `LITE_CA_BUNDLE` | — | forwarded as `--ca-bundle`; path must exist inside the guest |
| `LITE_QEMU_TB_SIZE` | `64` | TCG translation cache limit in MiB (1–4096) |
| `LITE_QEMU_ACCEL` | auto | force acceleration |
| `QEMU_BIN` | auto | QEMU binary path |

## QEMU lookup order

1. `--qemu-bin` / `QEMU_BIN`
2. `qemu/bin/`
3. `PATH`
