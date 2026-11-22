# Image tests

The scripts here compare what linux-refs reads from ReFS volume images with
a manifest of what Windows recorded when it made each volume: every path,
type, size, timestamp, attribute, link count and the SHA-256 of every
stream. The format of a manifest is described in
[generator/manifest-schema.md](generator/manifest-schema.md).

The images and the Windows lab that made them are not published (see
[docs/CLEAN-ROOM.md](../../docs/CLEAN-ROOM.md)). The scripts work on any
images that come with such a manifest.

| Script | What it checks |
|---|---|
| `itest.sh` | `make itest`: the tools and `refs-fuse` on every image of the cache, against the manifests |
| `itest-large.sh` | `make itest-large`: the same for the four large images |
| `manifest-check.py` | A `refs-ls -R --json` listing against a manifest |
| `refs-cat-check.py` | Every file and stream read with `refs-cat`, sizes and SHA-256 against a manifest |
| `extract-check.py` | A tree written by `refs-extract` or seen through a mount against a manifest |
| `extract-damage.py` | Damaged copies of an image, for the checksum tests |
| `mapping-check.py` | Streams folder, xattrs and Windows attributes through a mount |
| `unclean-check.py` | Volumes that were not shut down cleanly |
| `compression-check.py` | Compressed volumes: every file read correctly or refused, never wrong data |

The kernel driver uses the same manifests in `tests/kernel/lab-pass.sh`.
How everything was tested: [docs/TESTING.md](../../docs/TESTING.md).
