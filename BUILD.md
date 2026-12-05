# Building the ARM kernel

The [Build ARM kernel workflow](.github/workflows/kernel.yml) cross-compiles
the 32-bit ARM kernel and its in-tree modules from the tracked [.config](.config).
It runs on pushes to GitHub when Actions is enabled. No device or secrets are
needed. Once the workflow is on the default branch, it can also be started
from **Actions > Build ARM kernel > Run workflow**.

## Download a build

Successful pushes to `5.15.97-rt61` automatically publish a **GitHub Release**.
No manual tag is needed. Under **Releases**, choose
`kernel-5.15.97-rt61-<12-character commit SHA>` and download the five assets
listed below into one directory. A failed or cancelled build does not publish
a release. Retrying publication for the same commit does not replace an
already published release.

Other branches and manual runs produce Actions artifacts only. Open the
successful run, download **arm-kernel-<commit SHA>** under **Artifacts** and
unzip it. For either download method, run `sha256sum -c SHA256SUMS` in the
directory containing the files.

| File | Contents |
| --- | --- |
| `zImage` | Compressed ARM boot image |
| `modules.tar.gz` | Matching in-tree modules under `lib/modules/5.15.97-inmusic-2023-03-06-rt61/`, including dependency indexes |
| `kernel.config` | Configuration extracted from the built image and checked against the build config |
| `build-info.txt` | Kernel release and source commit |
| `SHA256SUMS` | Checksums for the four files above |

Use the image and modules from the same run. Modules maintained outside this
tree are not included. Mali Midgard is built into the image in this config.

## Onboard audio

The module archive includes both inMusic ASoC card families from Linux
6.18.44: `snd-soc-rockchip-inmusic-jp07` and `snd-soc-rockchip-inmusic-nh08`.
It also includes both companion codecs (`snd-soc-inmusic-jp07` and
`snd-soc-inmusic-nh08`) and the `snd-soc-tas5805m-inmusic` speaker amplifier.
All retain their original module names. The board's device tree selects the
card and codec; install the matching Rockchip I2S and PCM modules with them.
Do not overlay vendor copies or leave stale duplicates in `updates/`.

For example, the original Gigboard DTB selects the HG02 profile of the JP07
drivers. After installing the matching kernel and modules, run
`depmod -a 5.15.97-inmusic-2023-03-06-rt61` on the board and reboot. Check `aplay -l`
and `arecord -l` for `HG02 PCM`. Use `hw:HG02,0` rather than a numeric card
index. HG02 advertises 48 kHz, stereo capture and up to four playback
channels. Other boards retain their own profiles and clock settings.

## USB wireless adapters

USB Wi-Fi and Bluetooth drivers are built as modules. Install the matching
`modules.tar.gz` on the device as well as the kernel. Some adapters need
chip-specific firmware in `/lib/firmware/`; the release does not include it.
If an adapter appears in `lsusb` but not in `iw dev` or `bluetoothctl list`,
check `lsusb -t` for the bound driver and `dmesg` for the requested firmware
filename. Support depends on the USB ID and chipset revision, not just the
product name. Some IDs enabled in this 5.15 tree are marked experimental.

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
