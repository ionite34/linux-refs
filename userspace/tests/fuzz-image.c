// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz-image - one input of the fuzz_open harness as a disk image (spec
 * 010 T002), for the kernel campaign: the builder volume the input's
 * first byte selects (as fuzz_open builds it: selector % 18, the first
 * eight plain layouts, the next eight namespace volumes with directories,
 * then the ReFS 1.1 and 1.2 builder volumes of spec 016), with
 * the input's patches applied by the harness's rules (4-byte offset taken
 * modulo the volume size, 1-byte length cut at the input's end, a patch
 * past the end ignored). Checksums of patched pages are left as patched.
 * Test tooling; content is invented.
 *
 * Usage: fuzz-image INPUT OUTPUT
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "refs_le.h"
#include "refs_user.h"
#include "tests/refs_build.h"

#define INPUT_MAX	(1024 * 1024)

static int write_all(int fd, const u8 *p, size_t len)
{
	while (len) {
		ssize_t n = write(fd, p, len);

		if (n <= 0)
			return -1;
		p += n;
		len -= n;
	}
	return 0;
}

int main(int argc, char **argv)
{
	static u8 in[INPUT_MAX];
	struct rb_vol_opts o = { .nobj = 3, .per_leaf = 8, .ns = true,
				 .ns_dirs = true };
	struct refs_bparams bp;
	struct refs_dev *dev;
	size_t size, i;
	unsigned int sel;
	ssize_t n;
	u8 *vol;
	int fd;

	if (argc != 3) {
		fprintf(stderr, "usage: fuzz-image INPUT OUTPUT\n");
		return 2;
	}
	fd = open(argv[1], O_RDONLY);
	n = fd < 0 ? -1 : read(fd, in, sizeof(in));
	if (n < 1) {
		fprintf(stderr, "fuzz-image: %s: cannot read\n", argv[1]);
		return 1;
	}
	close(fd);
	size = n;
	/* as fuzz_open: the layouts, the namespace volumes, ReFS 1.1, 1.2 */
	sel = in[0] % (2 * RB_NLAYOUTS + 2);
	bp = rb_layouts[sel % RB_NLAYOUTS];
	refs_user_set_log_quiet(true);
	if (sel >= 2 * RB_NLAYOUTS) {		/* spec 016 T010 */
		u64 bytes;
		u8 *img = rb_v1x_volume(sel - 2 * RB_NLAYOUTS + 1, RB_V1X_OK,
					&bytes);

		if (!img || refs_memdev_create(img, bytes, &dev))
			return 1;
		refs_free(img);
	} else if (sel < RB_NLAYOUTS) {
		if (rb_volume_dev(&bp, &dev))
			return 1;
	} else {
		if (bp.cluster_size == 4096)
			bp.clusters = RB_BIG_CLUSTERS;
		if (rb_volume_ex_dev(&bp, &o, &dev))
			return 1;
	}
	vol = malloc(dev->size);
	if (!vol || refs_dev_read(dev, 0, vol, dev->size))
		return 1;
	/* the patches, exactly as fuzz_open applies them */
	for (i = 1; i + 5 <= size;) {
		size_t len = in[i + 4];
		u64 off = refs_le32(in + i) % dev->size;

		i += 5;
		if (len > size - i)
			len = size - i;
		if (len && off + len <= dev->size)
			memcpy(vol + off, in + i, len);
		i += len;
	}
	fd = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || write_all(fd, vol, dev->size) || close(fd)) {
		fprintf(stderr, "fuzz-image: %s: %s\n", argv[2], strerror(errno));
		return 1;
	}
	refs_dev_put(dev);
	free(vol);
	return 0;
}
