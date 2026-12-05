# Building the ARM kernel

The [Build ARM kernel workflow](.github/workflows/kernel.yml) cross-compiles
the 32-bit ARM kernel and its in-tree modules from the tracked [.config](.config).
It runs on pushes to GitHub when Actions is enabled. No device or secrets are
needed. Once the workflow is on the default branch, it can also be started
from **Actions > Build ARM kernel > Run workflow**.

## Download a build

Open the successful run and download **arm-kernel-<commit SHA>** under
**Artifacts**. Unzip it and run `sha256sum -c SHA256SUMS` from that directory.

| File | Contents |
| --- | --- |
| `zImage` | Compressed ARM boot image |
| `modules.tar.gz` | Matching in-tree modules under `lib/modules/5.15.97-inmusic-2023-03-06-rt61/`, including dependency indexes |
| `kernel.config` | Configuration extracted from the built image and checked against the build config |
| `build-info.txt` | Kernel release and source commit |
| `SHA256SUMS` | Checksums for the four files above |

Use the image and modules from the same run. Modules maintained outside this
tree are not included. Mali Midgard is built into the image in this config.

## Build locally

From the root of a fresh checkout on Ubuntu 22.04:

```sh
sudo apt-get update
sudo apt-get install -y build-essential gcc-arm-linux-gnueabihf bc bison flex libelf-dev libssl-dev kmod cpio
export ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf-
make olddefconfig
make -j"$(nproc)" zImage modules
stage=$(mktemp -d)
make modules_install INSTALL_MOD_PATH="$stage" INSTALL_MOD_STRIP=1
printf 'Image: %s\nModules: %s\n' "$PWD/arch/arm/boot/zImage" "$stage/lib/modules/$(make -s kernelrelease)"
```

Keep the tracked `.config`; do not replace it with a generic defconfig.
With this config and no version overrides, Kbuild sets the kernel release to
`5.15.97-inmusic-2023-03-06-rt61` even in an untagged Git checkout.
