# Installing linux-refs

linux-refs has three parts. Install only what you need:

| Part | What it gives you | Needs |
|---|---|---|
| The tools | `refs-info`, `refs-ls`, `refs-cat`, `refs-extract` | a C compiler and make |
| The FUSE driver | `refs-fuse`: mount a volume as a normal user | the above, plus libfuse 3.10 or later |
| The kernel driver | `mount -t refs` | Linux 6.18 or later and the headers of your kernel |

**Packages:**

- **Arch Linux:** each release on the releases page carries three
  packages: `linux-refs-tools` (the four tools), `linux-refs-fuse`
  (`refs-fuse`) and `linux-refs-dkms` (the kernel driver, built by DKMS for
  every installed kernel; needs `linux-headers` or `linux-lts-headers`).
  Install them with `# pacman -U` and check them with `sha256sum -c
  SHA256SUMS`.
- **Gentoo:** the overlay
  [linux-refs-overlay](https://github.com/nvaert1986/linux-refs-overlay)
  has `sys-fs/linux-refs-tools`, `sys-fs/linux-refs-fuse` and
  `sys-fs/linux-refs-kmod` (the kernel driver, rebuilt with
  `emerge @module-rebuild` after a kernel update).
- **Debian and Ubuntu:** no packages, because their kernels are older than
  6.18. The tools and `refs-fuse` build from source as below; the kernel
  driver needs Linux 6.18 or later.
- **Everything else:** from source, as below.

Commands starting with `$` run as your normal user, commands starting with
`#` as root.

## Step 1: get the source

Download the release archive `linux-refs-1.4.0.tar.gz` from the releases
page and unpack it, or clone the repository at the release tag:

```
$ git clone --branch v1.4.0 https://github.com/nvaert1986/linux-refs.git
$ cd linux-refs
```

## Step 2: install the build dependencies

For the tools and the FUSE driver:

| Distribution | Command |
|---|---|
| Debian, Ubuntu | `# apt install build-essential pkg-config libfuse3-dev fuse3 liblz4-dev libzstd-dev zlib1g-dev` |
| Fedora | `# dnf install gcc make pkgconf-pkg-config fuse3-devel fuse3 lz4-devel libzstd-devel zlib-devel` |
| openSUSE | `# zypper install gcc make pkg-config fuse3-devel fuse3 liblz4-devel libzstd-devel zlib-devel` |
| Arch Linux | `# pacman -S --needed base-devel fuse3 lz4 zstd zlib` |
| Gentoo | `# emerge --ask --noreplace sys-fs/fuse:3 virtual/pkgconfig app-arch/lz4 app-arch/zstd sys-libs/zlib` |

For EFS decryption (release 1.3) the tools and `refs-fuse` also use
OpenSSL 3 or 4 (libcrypto), found with `pkg-config`. It is optional: without it
they build without the `--pfx` options and nothing else changes (also
`make -C userspace REFS_NO_EFS=1`). The packages are `libssl-dev` (build)
and `libssl3` (run) on Debian and Ubuntu, `openssl-devel` on Fedora,
`openssl` on Arch Linux and `dev-libs/openssl` on Gentoo. The kernel
driver contains no cryptography and needs none of this.

zlib (release 1.5) is for qcow2 images with deflate-compressed clusters,
which the tools and `refs-fuse` open directly. It is optional: without it
such clusters fail with a message naming zlib, and every other image reads
(also `make -C userspace REFS_NO_ZLIB=1`); qcow2 images compressed with
zstd use the ZSTD library below.

Leave out the FUSE packages if you do not want `refs-fuse`: the tools build
without them. The LZ4 and ZSTD libraries are for compressed files (ReFS
compression on Windows Server 2025); each is optional: without one, files
compressed in its format are refused with a message naming the library.
The kernel driver uses the kernel's own decompressors (`LZ4_DECOMPRESS`,
`ZSTD_DECOMPRESS`, built into the kernels of the common distributions).

For the kernel driver, also the headers (build files) of the kernel you
run:

| Distribution | Command |
|---|---|
| Debian, Ubuntu | `# apt install linux-headers-$(uname -r)` |
| Fedora | `# dnf install kernel-devel-$(uname -r)` |
| openSUSE | `# zypper install kernel-default-devel` |
| Arch Linux | `# pacman -S --needed linux-headers` (or the headers of your kernel package) |
| Gentoo | the configured sources of the running kernel (`/usr/src/linux`) |

Check that your kernel is 6.18 or later with `uname -r`.

## Step 3: build and install the tools and the FUSE driver

```
$ make tools
# make install
```

This installs the tools (and `refs-fuse`, if libfuse 3.10 or later was
found) to `/usr/local/bin` and their manual pages to
`/usr/local/share/man/man1`. Use `make install PREFIX=/usr` for another
place. Check it:

```
$ refs-info --version
$ man refs-ls
```

If `make tools` prints that `refs-fuse` was not built, the libfuse 3
development files are missing (step 2).

## Step 4: build and install the kernel driver

Skip this step if the tools and the FUSE driver are enough for you.

**Build the module** for the running kernel:

```
$ make kmod
```

This writes `fs/refs/refs.ko`. Against another kernel, give its build
directory: `make kmod KDIR=/lib/modules/VERSION/build`.

**Secure Boot only:** a system with Secure Boot loads only signed modules.
Sign the module with a Machine Owner Key (MOK). If you have none yet, make
one and enroll it once (you are asked for a password now and again at the
next boot, in the MOK manager):

```
# openssl req -new -x509 -newkey rsa:2048 -nodes -days 36500 \
    -subj "/CN=Local module signing key/" \
    -keyout /root/mok.key -outform DER -out /root/mok.der
# mokutil --import /root/mok.der
# reboot
```

Then sign the module (again after every rebuild):

```
# /lib/modules/$(uname -r)/build/scripts/sign-file sha256 \
    /root/mok.key /root/mok.der fs/refs/refs.ko
```

**Install and load it:**

```
# install -D -m 0644 fs/refs/refs.ko /lib/modules/$(uname -r)/extra/refs.ko
# depmod -a
# modprobe refs
```

Check it:

```
$ grep refs /proc/filesystems
$ modinfo refs
```

To load it at every boot, `# echo refs > /etc/modules-load.d/refs.conf`;
otherwise `mount -t refs` loads it when needed.

**After a kernel update** the module has to be built, signed and installed
again for the new kernel (repeat step 4 after booting it). The packages
do this automatically (`linux-refs-dkms` on Arch through DKMS,
`sys-fs/linux-refs-kmod` on Gentoo with `emerge @module-rebuild`).

**Built into the kernel** instead, for those who build their own kernel:

```
$ scripts/kernel-integrate.sh /path/to/linux
```

This adds `fs/refs` to the kernel tree. Then enable `CONFIG_REFS_FS`
("Microsoft ReFS file system support (read-only)" under File systems) and
build the kernel as usual.

## Step 5: try it

```
$ refs-ls -l /path/to/disk.vhd

$ mkdir ~/refs
$ refs-fuse /path/to/disk.vhd ~/refs
$ ls ~/refs
$ fusermount3 -u ~/refs

# mount -t refs -o ro /dev/sdb2 /mnt
# umount /mnt
```

Reading a block device such as `/dev/sdb2` with the tools or `refs-fuse`
needs read access to it, usually root or the `disk` group. Disk images
need only read access to the file. More examples and all options:
[docs/USAGE.md](docs/USAGE.md).

## Uninstalling

```
# make uninstall
# rm /lib/modules/$(uname -r)/extra/refs.ko /etc/modules-load.d/refs.conf
# depmod -a
```

`make uninstall` removes exactly the files `make install` installed (use
the same `PREFIX`).
