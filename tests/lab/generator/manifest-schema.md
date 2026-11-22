# Lab manifest schema, version 1

A manifest describes exactly what a lab image contains. It is written by
`New-RefsDataset.ps1` inside the Windows VM after all data is written, and
read by the verifier on Linux. Encoding: UTF-8 JSON, all non-ASCII characters
escaped as `\uXXXX` (UTF-16 code units, so supplementary characters appear as
surrogate pairs).

## Top level

| Field | Type | Meaning |
|---|---|---|
| `schema` | int | Always 1 for this version |
| `generator` | string | Producing script |
| `content` | string | Content stream version (`linux-refs-lab-v1`, see `verify/labcontent.py`) |
| `dataset`, `seed` | string | Dataset name and seed from the definition |
| `windows` | object | `product`, `edition`, `display_version`, `build` (`<major>.<minor>.<build>.<revision>`: `10.0.<build>.<UBR>` on Windows 10, Server 2016 and later; `6.3.9600.<BuildLabEx revision>` on Server 2012 R2) |
| `volume` | object | See below |
| `excluded` | string[] | Root entries not described (`System Volume Information`, `$RECYCLE.BIN`) |
| `steps` | object[] | Per dataset class: `class`, `dir`, `status` (`ok`, `unsupported`, `failed`), `detail` |
| `entries` | object[] | One per file, directory or link, sorted by `path` (ordinal) |

`volume`: `filesystem`, `label`, `refs_version` (from `fsutil fsinfo
refsinfo`), `cluster_size`, `requested_cluster`, `size_bytes`,
`partition_offset` (bytes from the start of the disk), `integrity_streams`,
`fsutil_refsinfo` (raw lines).

## Entries

| Field | Type | Meaning |
|---|---|---|
| `path` | string | Relative to the volume root, `/`-separated, exact name as stored (no Unicode normalisation) |
| `type` | string | `file`, `dir`, `symlink`, `junction`, `reparse` (other reparse tags) |
| `size` | int | Logical size of the default data stream; 0 for non-files |
| `sha256` | string/null | SHA256 of the default data stream (files only) |
| `streams` | object[] | Named streams: `name`, `type`, `size`, `sha256`; sorted by name. `type` is `$DATA` for alternate data streams and `$SNAPSHOT` for stream snapshots; manifests from before 2026-11-19 have no `type` (read as `$DATA`) |
| `attributes_raw` | int | Windows file attributes |
| `attributes` | string[] | Decoded names (`readonly`, `hidden`, `system`, `directory`, `archive`, `sparse`, `reparse_point`, `integrity_stream`, ...) |
| `times` | object | `creation`, `last_access`, `last_write`, `change` as FILETIME (100 ns ticks since 1601-01-01 UTC) |
| `link_count` | int | Number of hard links |
| `hardlink_group` | string/null | Same value for all paths of one file with more than one link (`g1`, `g2`, ...) |
| `file_id` | string | 128-bit file ID with volume serial, hex |
| `ea_size` | int | EA size Windows reports for the entry (FileEaInformation); 0 when it has no extended attributes |
| `eas` | object[] | Every extended attribute (NtQueryEaFile): `name` (as stored, ASCII), `flags` (0x80 = FILE_NEED_EA), `value` (lowercase hex); empty when none |
| `reparse_tag` | string/null | `0x........` for reparse points |
| `reparse_buffer` | string/null | The raw reparse buffer as FSCTL_GET_REPARSE_POINT returns it (tag, length, reserved, data; for non-Microsoft tags with the GUID), lowercase hex; null when not a reparse point |
| `reparse_buffer_sha256` | string/null | SHA-256 of `reparse_buffer` (of the bytes), lowercase hex |
| `reparse_kind` | string/null | For type `reparse` (tags other than symlink and junction): `file` or `dir`; such files also carry `size` and `sha256` of their own data, read through the reparse point (FILE_FLAG_OPEN_REPARSE_POINT); null otherwise |
| `link_target` | string/null | Print name of a symlink or junction target |
| `link_substitute` | string/null | Substitute name (what Windows resolves) |
| `link_relative` | bool | Symlink target is relative |
| `features` | string[] | Generator notes: `sparse`, `fragmented`, `blockclone`, `blockclone-source`, `integrity`, `integrity-inherited`, `snapshots`, `dedup` |

## Stream snapshots

Snapshot streams (`$SNAPSHOT`) cannot be opened by name on Windows, so their
`sha256` is the hash of the live default data stream taken by the generator
right after `refsutil streamsnapshot /c` created the snapshot. `size` is the
stream size Windows reports for the snapshot.

## Stable and volatile fields

**Stable** (identical when the same dataset and seed are generated again on
the same Windows build and cluster size): `path`, `type`, `size`, `sha256`,
`streams`, `attributes`, `times.creation`, `times.last_access`,
`times.last_write`, `link_count`, `hardlink_group` membership, `link_target`,
`link_relative`, `features`, and in `volume`: `refs_version`, `cluster_size`.

All timestamps are set explicitly by the generator: either from the dataset
(`timestamps` class) or derived from seed and path. Data is hashed before the
timestamps are set and never read afterwards, so access times are stable too.

**Volatile** (may differ between runs, never compared for reproducibility):
`times.change`, `file_id`, `link_substitute` (contains the drive letter for
absolute targets), `volume.size_bytes`, `volume.partition_offset`,
`volume.fsutil_refsinfo`, `windows`.

## Example entry

```json
{"path":"ads/with-streams.txt","type":"file","size":100,
 "sha256":"...","streams":[{"name":"big","size":300000,"sha256":"..."}],
 "attributes_raw":32,"attributes":["archive"],
 "times":{"creation":132460000000000000,"last_access":132460000000000001,
          "last_write":132460000000000002,"change":134000000000000000},
 "link_count":1,"hardlink_group":null,"file_id":"...","reparse_tag":null,
 "link_target":null,"link_substitute":null,"link_relative":false,"features":[]}
```
