# wrapper-lite QEMU

Run wrapper-lite inside `qemu-system-x86_64`.

## Layout

```text
wrapper-lite-qemu.cpp       # launcher source (repository root)
wrapper-lite-qemu           # launcher binary
qemu/
├── vmlinuz-lite-qemu
├── lite-initramfs.cpio.gz
├── split/                  # optional, deploy both files together
│   ├── initramfs.cpio.gz
│   └── system.qcow2
├── data.img
├── build.sh
├── mkdata.sh
├── init
└── README.md
```

## Build QEMU assets

```bash
sudo apt-get install cpio lz4 zstd xz-utils e2fsprogs qemu-utils
apt-get download busybox-static
./qemu/build.sh
```

Build Lite first. Run the build with the guest stopped. The build uses the
kernel and matching modules for both layouts.

| `QEMU_BUILD_LAYOUT` | Output |
|---|---|
| `auto` (default) | Build both when the split prerequisites are available, otherwise build legacy only. |
| `both` | Require both layouts. Missing split prerequisites fail the build. |
| `legacy` | Build only the standalone image and remove the two generated split files on success. |

The split build needs `mke2fs`, `qemu-img` with QCOW2 Zstd compression, and
guest support for VirtIO PCI, block and network, ext4 and `qemu_fw_cfg`.
The build stages both images before replacing boot files. Both use the same
Lite executable, shared libraries and CA bundle. The system disk contains
only the staged `/system` tree. Shipping both layouts costs an extra copy of
the compressed system files.

Keep your existing `data.img` when upgrading. The build creates it from
`rootfs/data` only if missing. **Running `mkdata.sh` directly reformats it.**
Use a clean seed directory for redistributable builds. Never distribute a
personal data disk or temporary launcher argument files.

The default `INITRAMFS_COMPRESSOR=auto` selects the first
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
Both initramfs filenames keep the `.cpio.gz` suffix. Linux detects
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

## Layout selection

| Launcher option | Behavior |
|---|---|
| `--layout auto` | Check for both nonempty regular files in `qemu/split/` before starting QEMU. Select split if present, legacy otherwise. |
| `--layout legacy` | Use the standalone initramfs, e1000 and a single writable VirtIO data disk. |
| `--layout split` | Require both split files, use VirtIO networking and attach two explicitly identified disks. |

The CLI overrides `LITE_QEMU_LAYOUT`. The launcher prints the selected layout.
Auto checks file presence only. Use matching boot files from the same build
and a QEMU with QCOW2 Zstd support. If startup fails, the launcher keeps
the chosen layout even on accelerator fallback. To switch layouts, stop the
guest and run `./wrapper-lite-qemu --layout legacy` explicitly.

Split mode selects disks by VirtIO serial and read-only status, independent
of device order. It mounts `lite-system` read-only at `/system` with journal
replay disabled and `lite-data` read-write at `/data`. Invalid mounts stop
the guest before Lite starts. Check for a successful `/status` response for
service readiness. A guest power-off can return a zero QEMU exit status
even if init reported `[init] boot failed`.

The launcher passes one argument per line through a temporary host file
and removes it on normal exit. Protect the host directory and avoid putting
secrets on command lines. Split init reads `opt/lite_args` directly from
`fw_cfg` and removes the old guest file `/data/.lite-qemu-args`. The legacy
layout retains its kernel command-line fallback for older images.

## Memory

TCG's translation cache is limited to 64 MiB by default, independently of the
512 MB guest RAM setting. This prevents QEMU's automatic code cache (which can
reach 1 GiB) from growing as more tracks are processed. Use `--tb-size 128`
if a larger cache improves throughput on your host. This option has no effect
on KVM, HVF or WHPX.

## Acceleration

- Linux: auto-detect KVM.
- macOS: use TCG by default for this x86_64 guest.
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
| `LITE_QEMU_LAYOUT` | auto | guest layout (`auto`, `legacy`, `split`) |
| `QEMU_BIN` | auto | QEMU binary path |

## QEMU lookup order

1. `--qemu-bin` / `QEMU_BIN`
2. `qemu/bin/`
3. `PATH`
