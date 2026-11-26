// SPDX-License-Identifier: GPL-2.0-only
/*
 * rb-imgcat.c - test helper for spec 021: the virtual disk of an image as
 * the image layer reads it. Prints its size and SHA-256, or with -o writes
 * its bytes to a file (for comparing with `qemu-img convert -O raw`).
 *
 * Usage: rb-imgcat [--raw] [--parent FILE]... [--chunk BYTES] [-o OUT] IMAGE
 * --chunk reads in pieces of that size (default 1 MiB) at offsets that
 * are deliberately not aligned after the first, to cross block and
 * cluster boundaries.
 */
#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "refs_img.h"
#include "refs_sha256.h"

int main(int argc, char **argv)
{
	static const struct option lo[] = {
		{ "raw", no_argument, NULL, 'r' },
		{ "parent", required_argument, NULL, 'p' },
		{ "chunk", required_argument, NULL, 'c' },
		{ NULL, 0, NULL, 0 },
	};
	struct refs_img_opts o = { 0 };
	struct refs_img_info info;
	struct refs_sha256 sh;
	struct refs_dev *dev;
	u64 off = 0, chunk = 1 << 20, n;
	const char *outp = NULL;
	FILE *out = NULL;
	char hex[65];
	u8 dig[32], *buf;
	int c, ret;

	while ((c = getopt_long(argc, argv, "o:", lo, NULL)) != -1) {
		switch (c) {
		case 'r':
			o.raw = true;
			break;
		case 'p':
			if (o.nparents >= REFS_IMG_MAX_PARENTS)
				return 2;
			o.parents[o.nparents++] = optarg;
			break;
		case 'c':
			chunk = strtoull(optarg, NULL, 0);
			if (!chunk || chunk > (64 << 20))
				return 2;
			break;
		case 'o':
			outp = optarg;
			break;
		default:
			return 2;
		}
	}
	if (optind + 1 != argc) {
		fputs("usage: rb-imgcat [--raw] [--parent FILE]...", stderr);
		fputs(" [--chunk N] [-o OUT] IMAGE\n", stderr);
		return 2;
	}
	ret = refs_img_open(argv[optind], &o, &dev, &info);
	if (ret) {
		fprintf(stderr, "rb-imgcat: %s: %s (%d)\n", argv[optind],
			info.msg[0] ? info.msg : strerror(-ret), ret);
		return 1;
	}
	buf = malloc(chunk + 4096);
	if (!buf)
		return 1;
	if (outp) {
		out = fopen(outp, "wb");
		if (!out) {
			perror(outp);
			return 1;
		}
	}
	refs_sha256_init(&sh);
	while (off < dev->size) {
		/* after the first piece, offsets fall off block boundaries */
		n = off ? chunk + 4096 - 512 : chunk;
		if (n > dev->size - off)
			n = dev->size - off;
		ret = refs_dev_read(dev, off, buf, (size_t)n);
		if (ret) {
			fprintf(stderr, "rb-imgcat: read at %llu (%llu bytes) failed: %d\n",
				(unsigned long long)off, (unsigned long long)n,
				ret);
			return 1;
		}
		refs_sha256_update(&sh, buf, (size_t)n);
		if (out && fwrite(buf, 1, (size_t)n, out) != n) {
			perror(outp);
			return 1;
		}
		off += n;
	}
	refs_sha256_final(&sh, dig);
	refs_sha256_hex(dig, hex);
	if (out && fclose(out)) {
		perror(outp);
		return 1;
	}
	printf("%s %llu %s depth=%u\n", hex, (unsigned long long)dev->size,
	       refs_img_format_name(info.format), info.depth);
	refs_dev_put(dev);
	free(buf);
	return 0;
}
