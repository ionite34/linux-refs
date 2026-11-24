# What linux-refs 1.2 supports

This is the exact list of what release 1.2.0 reads, what it refuses and
what it does not do. "Tested" means: on volumes made by Windows, every
file compared byte for byte with what Windows recorded
([TESTING.md](TESTING.md)).

How a refusal shows: a whole volume that is refused does not open or mount
(one message, or one kernel log line, with the reason). A file that is
refused fails with `EOPNOTSUPP` (not supported) or `EIO` (damaged) for that
file only; the rest of the volume stays readable. linux-refs never returns
data it is not sure of.

## ReFS versions

| ReFS version | Written by | 1.2.0 | Tested on |
|---|---|---|---|
| 1.1, 1.2 | Windows Server 2012, 2012 R2 | **Yes** (new in 1.2) | 64 KiB clusters (the only size Windows formats), base and feature volumes of both versions; 1.2 volumes used by Server 2016, 2019, 2022 and 2025 (they stay 1.2); a 1.1 volume Server 2025 wrote to (1.1 with 1.2 checkpoints and named streams); volumes not shut down cleanly (reported; renames of the last seconds can be missing) |
| 3.1 | Windows Server 2016 | **Yes** (new in 1.1) | 4 KiB and 64 KiB clusters, base and feature volumes, and volumes captured before an upgrade, on 512- and 4096-byte sectors |
| 3.1 upgraded by newer Windows | a Server 2016 volume attached to Server 2019, 2022, 2025 or Windows 10 22H2 (raised to 3.4, 3.7 or 3.14) | **Yes** | volumes captured before, during and after each upgrade |
| 3.2, 3.3 | Windows 10 1703, 1709 | **No**, volume refused (`force_version` lets you try, logged) | no volume of these versions could be made |
| 3.4 | Windows Server 2019 | **Yes** | 4 KiB and 64 KiB clusters, base and feature volumes |
| 3.4 | Windows 10 22H2 | **Yes**, read as 3.4 | not in the release tests (the format was checked on two such volumes) |
| 3.5, 3.6, 3.8 to 3.13 | intermediate Windows builds | **Yes** | one volume per version, made by a capped in-place upgrade |
| 3.7 | Windows Server 2022 | **Yes** | 4 KiB and 64 KiB clusters, base and feature volumes |
| 3.14 | Windows Server 2025 | **Yes** | 4 KiB and 64 KiB clusters, base, feature and 10 GiB volumes |
| 3.14 | Windows 11 24H2 (Dev Drive) | **Yes** | four Dev Drive volumes |
| 3.15 and later | future Windows | **No**, volume refused (`force_version` lets you try, logged) | |

Insider (preview) builds of Windows are not followed.

## Volume layout

| Item | 1.2.0 |
|---|---|
| Cluster size 4 KiB | Yes |
| Cluster size 64 KiB | Yes |
| Other cluster sizes | No, volume refused |
| 512-byte sectors | Yes, every supported version |
| 4096-byte sectors | Yes on 3.14 with 4 KiB clusters and on 3.1 with 4 KiB and 64 KiB clusters; refused otherwise |
| Volume size | any; the largest tested is 10 GiB |
| Containers with one range | Yes |
| Containers with more than one range | No, refused per file |
| Compressed and compacted containers (ReFS compression, LZ4 and ZSTD) | Yes on 3.8 to 3.14, 4 KiB and 64 KiB clusters, unit checksums CRC-32C, CRC-64 or none (below 3.13), one or two compacted ranges, several compressed containers per volume. Refused per file: three or four ranges (until tested), format 3 (LZ4 with Intel QAT hardware; cannot be made for testing) |

## Volume state

| State | 1.2.0 |
|---|---|
| Shut down cleanly | Yes |
| Not shut down cleanly | Yes, read as of the last checkpoint: changes of about the last 30 seconds before the crash are not visible |
| Upgraded in place by Windows, also with an upgrade still pending | Yes |
| Damaged metadata with a good second copy | Yes, the second copy is used |
| Damaged metadata without a good copy | Refused (the volume, or the part of the tree it holds) |
| Damaged file data with a checksum (integrity streams) | That file fails with `EIO`; `nocsum` reads it as stored (drivers only, for recovery, logged) |
| Damaged file data without a checksum | Read as stored (Windows itself has no checksum to check it against) |

## Disks and images

| Item | 1.2.0 |
|---|---|
| A partition or whole disk (block device) | Yes |
| Raw disk images | Yes |
| Fixed VHD files | Yes |
| GPT and MBR partition tables | Yes; the ReFS partition is found by its boot record |
| VHDX, qcow2, dynamic VHD | Through `qemu-nbd --read-only` |
| Storage Spaces (pools, mirror, parity) | No (planned for 1.4, through the separate project linux-storage-spaces) |
| BitLocker | No; unlock first, for example with dislocker |

## Files and their properties

| Feature | Tools | `refs-fuse` | Kernel driver |
|---|---|---|---|
| Directories, file names (Unicode, up to 255 characters) | Yes | Yes | Yes |
| Windows' case rules (case-insensitive lookup with the volume's own upcase table; exact names in case-sensitive directories) | Yes | Yes | Yes |
| File data: resident, extents, sparse | Yes | Yes | Yes |
| Holes in sparse files | kept by `refs-extract` | read as zeros | read as zeros, `SEEK_DATA`/`SEEK_HOLE` |
| Block-cloned and deduplicated files | Yes | Yes | Yes |
| Data checksums (integrity streams) | verified | verified | verified |
| Size, link count | Yes | Yes | Yes |
| Last write, last access and change time | Yes | Yes | Yes |
| Creation time | Yes | as birth time with libfuse 3.18 or later | as birth time (`statx`) |
| Times before 1970 | Yes | Yes | Yes |
| Hard links | Yes (`refs-extract` recreates them) | one inode | one inode |
| Symbolic links and junctions | target shown; `refs-extract` makes symlinks | symlinks | symlinks |
| Absolute link targets | rewritten for the drive given with `--driveletter` | rewritten for `driveletter=` | rewritten for `driveletter=` |
| Other reparse points (sockets, cloud placeholders, other tags) | listed as plain files, with their tag in `refs-ls --json` | plain file or directory, raw data in `system.refs_reparse` | the same |
| Named streams (alternate data streams) | listed, read (`refs-cat --stream`), extracted (`refs-extract --streams`) | files in `.refs-streams`; up to 64 KiB also `user.*` xattrs | the same |
| Stream snapshots | read (`refs-cat --snapshot`), extracted (`refs-extract --snapshots`) | files in `.refs-streams/<path>/:snapshots/` | the same |
| Windows attributes (read-only, hidden, system, ...) | letters in `refs-ls -l` | `system.dos_attrib`, `system.ntfs_attrib`, `system.ntfs_attrib_be` | the same |
| EFS-encrypted files | refused per file | refused per file | refused per file |
| Compressed files (LZ4, ZSTD) | Yes (liblz4, libzstd; each optional) | Yes (the same) | Yes (the kernel's decompressors) |
| Extended attributes (ReFS 3.8 and later) | counted by `refs-ls -l`, listed by `refs-ls --json`; written as `user.refs_ea.<NAME>` by `refs-extract --xattrs` | `system.refs_ea.<NAME>` (read-only) | the same |
| Owners, ACLs, security descriptors | No; `refs-extract --wsl` takes owner, group and mode from WSL's EAs | No; owner and modes from `uid=`, `gid=`, `umask=`, `fmask=`, `dmask=`, or with `-o wsl` from WSL's EAs | the same (`wsl`) |
| File names Linux cannot show (`/` or NUL in the name; Windows does not create them, so only on damaged or crafted volumes) | not tested | hidden, logged | hidden, logged |

## Access

| Item | 1.2.0 |
|---|---|
| Reading | Yes |
| Writing, deleting, renaming, changing anything | No: every mount is read-only, every change fails with `EROFS` |
| `fsck`, repair, formatting, labelling | No |
| NFS export of a kernel mount | No |

## Platforms

| Item | 1.2.0 |
|---|---|
| Kernel driver | Linux 6.18 and later; tested on 6.18.64, 7.0.14 and 7.3.5 (built in and as a module, and under KASAN and UBSAN), built and partly tested on 6.18.0 |
| FUSE driver | libfuse 3.10 or later; tested with 3.10.5 and 3.18.3 |
| Tools | any Linux with a C compiler (gcc or clang) |
| Architecture | tested on x86-64 only; other architectures are untested |
