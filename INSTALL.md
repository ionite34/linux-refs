# Installing linux-refs

linux-refs has three parts. Install only what you need:

| Part | What it gives you | Needs |
|---|---|---|
| The tools | `refs-info`, `refs-ls`, `refs-cat`, `refs-extract` | a C compiler and make |
| The FUSE driver | `refs-fuse`: mount a volume as a normal user | the above, plus libfuse 3.10 or later |
| The kernel driver | `mount -t refs` | Linux 6.18 or later and the headers of your kernel |

Distribution packages will follow after the 1.0.0 release. Until then,
install from source as below. Commands starting with `$` run as your normal
user, commands starting with `#` as root.

## Step 1: get the source

Download the release archive `linux-refs-1.0.0.tar.gz` from the releases
page and unpack it, or clone the repository at the release tag:

```
$ git clone --branch v1.0.0 https://github.com/nvaert1986/linux-refs.git
$ cd linux-refs
```

## Step 2: install the build dependencies

For the tools and the FUSE driver:

| Distribution | Command |
|---|---|
| Debian, Ubuntu | `# apt install build-essential pkg-config libfuse3-dev fuse3` |
| Fedora | `# dnf install gcc make pkgconf-pkg-config fuse3-devel fuse3` |
| openSUSE | `# zypper install gcc make pkg-config fuse3-devel fuse3` |
| Arch Linux | `# pacman -S --needed base-devel fuse3` |
| Gentoo | `# emerge --ask --noreplace sys-fs/fuse:3 virtual/pkgconfig` |

Leave out the FUSE packages if you do not want `refs-fuse`: the tools build
without them.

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
planned after 1.0.0 will do this automatically.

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
