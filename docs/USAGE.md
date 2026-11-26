# Using linux-refs

How to use the tools, the FUSE driver and the kernel driver once they are
installed ([INSTALL.md](../INSTALL.md)). Every tool and `refs-fuse` also
has a manual page (`man refs-ls`, or `man -l man/refs-ls.1` in the source
tree).

## The tools

The tools read volumes and disk images directly, without mounting and
without root:

| Tool | What it does |
|---|---|
| `refs-info` | Version, geometry, checkpoints and table roots; `--check` walks and verifies all metadata |
| `refs-ls` | Lists directories, with `-l` attributes, link targets and named streams, `-R`, `--json` |
| `refs-cat` | Writes a file, named stream or snapshot to stdout, or its SHA-256 |
| `refs-extract` | Copies files or whole trees out of a volume: data, holes, times, hard links, links, named streams |

```
refs-info disk.vhd
refs-ls -l disk.vhd /Users
refs-cat disk.vhd /Users/report.txt > report.txt
refs-extract disk.vhd / ./restore
```

## Mounting with refs-fuse

```
mkdir ~/refs
refs-fuse -o driveletter=D vm-disk.vhd ~/refs
ls -la ~/refs
fusermount3 -u ~/refs
```

The volume mounts read-only as a normal user (libfuse 3.10 or later; built
only where `pkg-config fuse3` finds it). `ls`, `cp`, `rsync`, `tar` and
`find` work on it: names as stored with Windows' case rules, sizes, times
(the creation time as the birth time with libfuse 3.18+), hard links as
one inode, symlinks and junctions as symlinks (absolute targets on the
`driveletter=` drive point into the mount), sparse files with their holes.
Owner and modes come from `uid=`, `gid=`, `umask=`, `fmask=`, `dmask=`;
`partition=` and `offset=` choose the volume as in the tools. Named
streams and Windows attributes: see "Streams and Windows attributes"
below. A file that cannot be
read correctly fails with `EIO` or `EOPNOTSUPP` for that file only; every
change fails with `EROFS`. `mount -t fuse.refs-fuse` and fstab entries
work too (see `man refs-fuse`).

## Mounting with the kernel driver

```
modprobe refs                  # as root, once the module is installed
mount -t refs -o ro,driveletter=D /dev/sdb2 /mnt/refs
ls -la /mnt/refs
umount /mnt/refs
```

Kernels 6.18 and later (tested: the whole lab on 6.18.64, 7.0.14 and 7.3.5
in 4-CPU test VMs, built in and as a module, and under KASAN and UBSAN; a
build check and part of the lab on 6.18.0; the KUnit suites on a 6.18.63
host; see [TESTING.md](TESTING.md)), as a module or built in (`scripts/kernel-integrate.sh
TREE` adds `fs/refs` to a kernel tree; `CONFIG_REFS_FS`). Every mount is
read-only: a `rw` mount or a remount to `rw` is refused, and nothing is
ever written to the device. Options: `uid=`, `gid=`, `umask=`, `fmask=`,
`dmask=` (owner and modes), `driveletter=X` (absolute link targets on that
drive point into the mount), `force_version` (try a 3.x version outside 3.4
to 3.14; logged), `streams=`, `streamdir=` and `nocsum` (below), and
`cache_mb=N` (the cache of verified metadata pages, 64 MiB by default, 0
for none). What `ls`, `cp`, `rsync`, `tar` and `find` see is the
same as through `refs-fuse`: names with Windows' case rules, sizes, times
with the creation time as the birth time (`statx`), hard links as one
inode, symlinks and junctions, sparse files with `SEEK_DATA`/`SEEK_HOLE`.
A file that cannot be read correctly fails with `EIO` or `EOPNOTSUPP` for
that file only, with a rate-limited kernel log line naming it. For an
image file, use a loop device (`losetup -rP`) or `qemu-nbd --read-only`.

## Streams and Windows attributes

Both drivers show the same. Every named stream (alternate data
stream) is a read-only file in the hidden folder `.refs-streams` at the
root, which mirrors the directory tree: a file's streams are in
`.refs-streams/<path>/`, a directory's own in `.refs-streams/<path>/:/`
(Windows names never hold a colon), so `cp -a`, `rsync` and `tar` copy them
too. Streams up to 64 KiB are also
xattrs `user.<stream>`. The Windows attributes are `system.dos_attrib`,
`system.ntfs_attrib` and `system.ntfs_attrib_be`, as ntfs3 offers them
(not listed by `listxattr`); a Windows AF_UNIX socket shows as a socket
(new in 1.3; opening it fails with `ENXIO`, as for any socket), and any
other reparse point (a cloud placeholder, a third-party tag) as a plain
file or directory; both keep their raw data in `system.refs_reparse`.
Both drivers always mount with `nodev`. Options:
`streams=folder|xattr|none` (default `folder`: the folder and the xattrs),
`streamdir=NAME` (another folder name; the folder is also hidden when the
volume has a real top-level entry of that name), and `nocsum` (recovery:
data checksums are not verified, damaged units read as stored; metadata
is always checked; logged). `refs-extract --streams` writes the same
layout.

A file with stream snapshots (ReFS 3.7 and later; Windows takes them with
FSCTL_STREAMS_SNAPSHOT) has a folder `:snapshots` in its stream folder,
`.refs-streams/<path>/:snapshots/<name>`, with one read-only file per
snapshot: the file's data as it was when the snapshot was taken, with the
file's times. Names are compared exactly (`Snap` and `snap` can be two
snapshots of one file). `refs-extract --snapshots` writes the same layout;
`refs-cat --snapshot NAME` reads one snapshot. With `streams=xattr` or
`streams=none` there is no stream folder, so no snapshots either.

## Extended attributes

Extended attributes (EAs, on ReFS 3.8 and later: Windows Server 2025,
Windows 11, volumes upgraded from older versions) show in both drivers as
read-only xattrs `system.refs_ea.<NAME>`, with the name as Windows stores
it (upper case; looking one up ignores case), for files and directories:

```
$ getfattr -d -m - /mnt/refs/notes.txt
system.refs_ea.USER.TAG=0x...
```

Being `system.*` xattrs, `cp -a`, `rsync -X` and `tar --xattrs` do not copy
them. `refs-extract --xattrs` writes them as `user.refs_ea.<NAME>` (a
normal user can write `user.*` xattrs on the target; values above about
4 KB need a target file system that takes them, such as XFS, btrfs up to
about 16 KB, or tmpfs: ext4 and f2fs refuse them, and refs-extract
reports each one it could not write), and `refs-ls -l`
marks entries with EAs (`eas=N`; `--json` lists them, values in base64).

WSL keeps the Linux owner, group and mode of files in EAs (`$LXUID`,
`$LXGID`, `$LXMOD`). With the mount option `wsl` (both drivers) those
take the place of `uid=`, `gid=` and the masks for the entries that have
them; set-ID and sticky bits are not taken over, and the file type stays
what ReFS stores. `refs-extract --wsl` does the same for the extracted
copy (setting another owner needs root). Without `wsl` the EAs are only
shown, never applied.

A damaged set of EAs is refused for that entry's EAs only (logged); its
data and the rest of the volume read as before.

## ReFS 1.x volumes (Windows Server 2012 and 2012 R2)

ReFS 1.1 and 1.2 volumes open, mount and copy like the others; nothing
needs to be set. Windows only formats them with 64 KiB clusters. Server
2016 and later keep a 1.2 volume at 1.2; a 1.1 volume they write to keeps
version 1.1 and can then hold named streams. `refs-info` shows 16 KiB
metadata blocks instead of containers. A 1.x volume that was not shut
down cleanly (the machine lost power or the disk was pulled) is read as
of its newest checkpoint with a warning: data that was flushed is there,
but renames of its last few seconds can be missing.

## EFS-encrypted files

Windows Server 2025 (ReFS 3.11 and later) can hold EFS-encrypted files.
Without a key they are refused per file, as before (the message says the
file "uses a form this reader does not support"), and their names, sizes,
times and attributes are still listed. With your own key, exported from
Windows as a PKCS#12 (`.pfx`) file, `refs-cat`, `refs-extract` and
`refs-fuse` decrypt them (new in 1.3). They only decrypt, never encrypt.
The kernel driver never decrypts and keeps refusing these files.

Export the key on Windows in one of two ways:

- `certmgr.msc`, then Personal > Certificates, select the EFS certificate,
  All Tasks > Export, choose "Yes, export the private key" and the PFX
  format, and set a password;
- or run `cipher /x` in a command prompt: it exports the current EFS
  certificate and key to a `.pfx` file.

Then:

```
refs-cat --pfx ~/efs-key.pfx disk.img /Users/data/report.txt > report.txt
refs-extract --pfx key.pfx --pfx-pass-file pass.txt disk.img / /mnt/restore
refs-fuse -o pfx=key.pfx disk.img /mnt/refs
```

Options of `refs-cat` and `refs-extract`:

- `--pfx FILE`: the PFX file with your key.
- `--pfx-pass-file FILE`: read the password from the first line of FILE.
- `--pfx-pass-fd N`: read the password from file descriptor N.

Without the two password options the password is asked on the terminal,
without echo. It is never taken from a command-line argument or an
environment variable. Options of `refs-fuse`: `-o pfx=FILE` and
`-o pfx_pass_file=FILE`. With `pfx=`, the options `allow_other` and
`allow_root` are refused, so the decrypted files stay private to the user
who mounted. The key is loaded once at mount and wiped at unmount.

A wrong password stops the tool at the start with "wrong password, or a
PFX this build cannot read". A key that does not match a file gives
"permission denied" for that file (the log line says "the key does not
match"). A file in a form that is not supported (see
[SUPPORT.md](SUPPORT.md)) stays refused; the rest of the volume stays
readable.

This needs OpenSSL 3 at build time (see [INSTALL.md](../INSTALL.md));
without it the tools and `refs-fuse` have no `--pfx` options.

## Images and partitions

All tools take the same `IMAGE`: a partition (block device or image), a raw
disk image, a whole disk, or a fixed VHD, with a GPT or MBR partition
table and 512- or 4096-byte sectors. The ReFS partition is found by itself
(by its boot record, never by the partition type); with none or several the
tool stops and lists them. `--partitions` lists the partitions, `--partition
N` picks one, `--offset BYTES` gives the start by hand. `--cache-mb N` (and
`-o cache_mb=N` for `refs-fuse`) sets the cache of verified metadata pages,
64 MiB by default, 0 for none; a page is reused only for the same location
and the same expected checksum. VHDX, qcow2 and
dynamic VHD images are exposed read-only first:

```
modprobe nbd
qemu-nbd --read-only --connect=/dev/nbd0 disk.vhdx
refs-ls -l /dev/nbd0
qemu-nbd --disconnect /dev/nbd0
```

All tools take `--help` and `--version` and exit with 0 (done), 1 (something
was not found, read or copied; reported on stderr) or 2 (cannot start).
Nothing is ever written to `IMAGE`.

## ReFS on Storage Spaces

A ReFS volume on a Storage Spaces virtual disk (simple, mirror or parity,
from Windows Server 2016 to 2025 or Windows 10 and 11) is read through the
separate project **linux-storage-spaces**, which assembles the virtual
disk from the pool's member disks; linux-refs then reads it like any
other disk. Both only read.

```
sspaces-info /dev/sdb /dev/sdc /dev/sdd          # the pool and its disks

# through nbd (no kernel module needed for the pool)
sspaces-export --socket /run/space.sock /dev/sdb /dev/sdc /dev/sdd &
nbd-client -unix /run/space.sock /dev/nbd0 -readonly
refs-ls -l /dev/nbd0                              # or refs-fuse, mount -t refs

# through device-mapper (the dm-sspaces module)
sspaces-setup /dev/sdb /dev/sdc /dev/sdd          # /dev/mapper/space1
refs-ls -l /dev/mapper/space1
```

The tools find the ReFS partition on the virtual disk themselves. The
kernel does not scan partitions on device-mapper devices: to mount the
volume, map its partition first, for example with `kpartx -r -a
/dev/mapper/space1` (the partitions appear as `/dev/mapper/space1p1`,
`space1p2`, ...), then `mount -t refs -o ro` the ReFS one.

Degraded pools are read from the remaining copies or parity where the
layout allows; a member that was away while the pool changed is never
read where Windows marked it out of step.

**When the copies of a mirror differ.** linux-storage-spaces compares the
copies of a mirror on every read; where they differ, that range fails
with an I/O error instead of returning one of them. `sspaces-check` names
the ranges. Each copy can then be read on its own, and linux-refs' checks
show which one is right:

```
sspaces-check /dev/sdb /dev/sdc               # lists the ranges that differ
sspaces-export --copy 0 --socket /run/c0.sock /dev/sdb /dev/sdc &
nbd-client -unix /run/c0.sock /dev/nbd1 -readonly
refs-info --check /dev/nbd1                   # checksums of the metadata
refs-cat --sha256 /dev/nbd1 PATH              # a file with integrity streams
# the same with --copy 1 on /dev/nbd2
```

ReFS checksums always cover the metadata and cover file data when the
file has integrity streams; a copy that passes `refs-info --check` and
reads the files without checksum errors is the one to use. Nothing picks
a copy automatically.

## refs-extract

```
refs-extract [--streams] [--driveletter X] [--force] [--keep-partial]
             [--json] IMAGE PATH DEST
```

Copies the file or tree at `PATH` into `DEST`, which stands for the volume
root (`PATH` is created at `DEST/PATH`; `/` copies the whole volume). Data
is read and checked as by `refs-cat`, holes stay holes, last-write and
last-access times are set, hard links are recreated, symlinks and junctions
become Linux symlinks (absolute targets on the `--driveletter` drive point
into `DEST`), and with `--streams` named streams go to
`DEST/.refs-streams/<path>/<stream>`. A file that cannot be read is removed
(or kept as `NAME.partial`) and reported; the rest is copied. Nothing is
written outside `DEST`, and no symlink inside `DEST` is followed. A whole
10 GiB lab volume extracts in about 4 s.

## refs-ls -l

```
file        5000 2022-04-03T09:20:58.5818688Z A      - links=3 id=...0003 hl-a.bin
dir            0 2020-07-28T04:38:42.7932720Z L      - links=1 id=...0000 dir-rel -> ..\deep
```

Attributes as letters (R H S A T O I X P U F L E, see the manual page), `s`
for named streams or snapshots, the link count, the file ID, and for links
the target as Windows stores it.

