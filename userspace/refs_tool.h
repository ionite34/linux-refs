/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_tool.h - what every tool shares (spec 006 FR-011, FR-040): the
 * options --offset, --partition, --partitions, --help and --version, the
 * choice of the ReFS partition of a disk image, messages and exit status.
 * Userspace only.
 */
#ifndef REFS_TOOL_H
#define REFS_TOOL_H

#include <getopt.h>
#include <stdio.h>

#include "refs_part.h"

#ifndef REFS_VERSION
#define REFS_VERSION "unknown"
#endif

/* exit status of every tool (FR-040) */
#define REFS_EXIT_OK	0	/* everything done */
#define REFS_EXIT_SOME	1	/* something was not found, read or copied */
#define REFS_EXIT_START	2	/* cannot start: arguments, image, volume */

/**
 * struct refs_tool - one tool run
 * @name: the tool's name, the prefix of every message
 * @usage: the usage lines without "usage: " (several lines joined by
 *	"\n       ")
 * @help: the tool's own option lines for --help
 * @offset: --offset in bytes
 * @have_offset: --offset was given (it wins over the partition choice)
 * @partition: --partition N (0: not given)
 * @list: --partitions
 */
struct refs_tool {
	const char *name;
	const char *usage;
	const char *help;
	u64 offset;
	bool have_offset;
	u32 partition;
	bool list;
};

int refs_tool_getopt(struct refs_tool *t, int argc, char **argv,
		     const char *shortopts, const struct option *lopts);
__noreturn void refs_tool_usage(const struct refs_tool *t);
void refs_tool_args(struct refs_tool *t, int argc, char **argv, int min,
		    int max);
int refs_tool_open(const struct refs_tool *t, const char *image,
		   struct refs_dev **dev);
const char *refs_tool_errtext(int err);
void refs_part_print(FILE *out, const char *image, const struct refs_disk *d);

#endif /* REFS_TOOL_H */
