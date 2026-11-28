// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs-cat - write a file's data, a named stream or a snapshot of a ReFS
 * volume to stdout (spec 005 FR-080, T013). Read-only.
 *
 * Usage: refs-cat [--offset BYTES | --partition N] [--stream NAME |
 *                 --snapshot NAME] [--streams] [--sha256] IMAGE PATH
 *        refs-cat ... --sha256 IMAGE PATH PATH...  (one "HASH  PATH" each)
 * Exit status: 0 success, 1 PATH or the stream was not found or a read
 * failed (output stops before the failing range), 2 the volume cannot be
 * opened or the arguments are wrong.
 */
#include <getopt.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#include "refs_sha256.h"
#include "refs_stream.h"
#include "refs_tool.h"
#include "refs_user.h"
#include "refs_util.h"
#include "refs_utf.h"

#define PATH_MAX_BYTES	8192
#define CHUNK		0x100000	/* 1 MiB per read */

static struct refs_tool tool = {
	.name = "refs-cat",
	.usage = "refs-cat [--offset BYTES | --partition N] [--stream NAME |\n"
		 "                --snapshot NAME] [--streams] [--sha256] IMAGE PATH\n"
		 "       refs-cat [--offset BYTES | --partition N] [--stream NAME |\n"
		 "                --snapshot NAME] --sha256 IMAGE PATH PATH...\n"
		 "       refs-cat --partitions IMAGE",
	.help = "Write a file's data, a named stream or a snapshot of a ReFS\n"
		"volume to stdout. Read-only.\n\n"
		"  --stream NAME      the named stream NAME instead of the data\n"
		"  --snapshot NAME    the stream snapshot NAME\n"
		"  --streams          list the named streams and snapshots\n"
		"  --sha256           print the SHA-256 instead of the data; with\n"
		"                     several PATHs one \"HASH  PATH\" line each\n"
		REFS_TOOL_EFS_HELP,
};

/* --streams: one line per named stream or snapshot */
static int list_one(void *ctx, const struct refs_stream_ent *se)
{
	char name[3 * 2 * REFS_NS_NAME_MAX + 8];

	refs_utf16_to_display(se->name, se->name_len, name, sizeof(name));
	printf("%-8s %12" PRIu64 " %s\n", se->snapshot ? "snapshot" : "stream",
	       se->size, refs_tool_text(name));
	return 0;
}

/*
 * Copy (or hash) the whole stream; on a failing read stop there. With
 * @batch the hash line also names @path (sha256sum style).
 */
static int copy_stream(struct refs_stream *s, const char *path, bool sha,
		       bool batch)
{
	struct refs_stream_info si;
	struct refs_sha256 c;
	u8 *buf = malloc(CHUNK), dig[32];
	char hex[65];
	u64 off = 0;
	int ret = 0;

	if (!buf)
		return -ENOMEM;
	refs_stream_stat(s, &si);
	refs_sha256_init(&c);
	while (off < si.size) {
		u32 done = 0;

		ret = refs_stream_read(s, off, buf, CHUNK, &done);
		/* bytes before a failing range are valid: write them */
		if (sha)
			refs_sha256_update(&c, buf, done);
		else if (done && fwrite(buf, 1, done, stdout) != done)
			ret = -EIO;
		off += done;
		if (ret) {
			fprintf(stderr, "refs-cat: %s: read failed at offset %" PRIu64
				": %s (%d)\n", path, off, refs_tool_errtext(ret), ret);
			break;
		}
		if (!done)
			break;
	}
	if (!ret && sha) {
		refs_sha256_final(&c, dig);
		refs_sha256_hex(dig, hex);
		if (batch)
			printf("%s  %s\n", hex, path);
		else
			printf("%s\n", hex);
	}
	free(buf);
	return ret;
}

/* What the command line asks for, per path */
struct job {
	struct refs_ns *ns;
	enum refs_stream_kind kind;
	const char *name;
	u8 name16[2 * REFS_NS_NAME_MAX + 2];
	size_t nunits;
	bool list;
	bool sha;
	bool batch;
};

/* One PATH: 0, 1 (not found, refused or a failed read) or 2 (bad text) */
static int do_path(struct job *j, const char *path)
{
	static u8 path16[2 * PATH_MAX_BYTES], stored[2 * REFS_NS_NAME_MAX];
	struct refs_stream *s = NULL;
	struct refs_entry e;
	size_t units = 0;
	int ret;

	while (*path == '/')
		path++;
	if (refs_utf8_to_utf16(path, strlen(path), path16, PATH_MAX_BYTES,
			       &units)) {
		fprintf(stderr, "refs-cat: %s: not valid UTF-8 or too long\n",
			path);
		return 2;
	}
	ret = refs_ns_resolve(j->ns, path16, units, &e, stored);
	if (!ret && j->list)
		ret = refs_stream_list(j->ns, &e, list_one, NULL);
	else if (!ret)
		ret = refs_stream_open(j->ns, &e, j->kind, j->name16, j->nunits,
				       &s);
	if (ret) {
		fprintf(stderr, "refs-cat: %s%s%s: %s (%d)\n", *path ? path : "/",
			j->name ? ":" : "", j->name ? j->name : "", refs_tool_errtext(ret),
			ret);
		return 1;
	}
	if (!j->list) {
		ret = copy_stream(s, *path ? path : "/", j->sha, j->batch);
		refs_stream_close(s);
	}
	return ret ? 1 : 0;
}

int main(int argc, char **argv)
{
	static const struct option lopts[] = {
		{ "stream", required_argument, NULL, 's' },
		{ "snapshot", required_argument, NULL, 'p' },
		{ "streams", no_argument, NULL, 'l' },
		{ "sha256", no_argument, NULL, 'h' },
#ifdef REFS_HAVE_EFS
		{ "pfx", required_argument, NULL, REFS_TOOL_OPT_PFX },
		{ "pfx-pass-file", required_argument, NULL, REFS_TOOL_OPT_PFX_FILE },
		{ "pfx-pass-fd", required_argument, NULL, REFS_TOOL_OPT_PFX_FD },
#endif
		{}
	};
	static struct job j = { .kind = REFS_S_DATA };
	struct refs_tool_efs efs = { .pass_fd = -1 };
	struct refs_dev *dev = NULL;
	struct refs_volume *vol = NULL;
	int opt, ret, i, status = 0;

	while ((opt = refs_tool_getopt(&tool, argc, argv, "", lopts)) != -1) {
		ret = refs_tool_efs_opt(&efs, opt, optarg);
		if (ret < 0)
			refs_tool_usage(&tool);
		if (ret)
			continue;
		switch (opt) {
		case 's':
		case 'p':
			if (j.name)
				refs_tool_usage(&tool);
			j.name = optarg;
			j.kind = opt == 's' ? REFS_S_NAMED : REFS_S_SNAPSHOT;
			break;
		case 'l':
			j.list = true;
			break;
		case 'h':
			j.sha = true;
			break;
		default:
			refs_tool_usage(&tool);
		}
	}
	/* several paths only with --sha256 */
	refs_tool_args(&tool, argc, argv, 2, j.sha ? INT_MAX : 2);
	if (j.list && (j.name || j.sha))
		refs_tool_usage(&tool);
	j.batch = argc - optind > 2;
	if (j.name && (refs_utf8_to_utf16(j.name, strlen(j.name), j.name16,
					  REFS_NS_NAME_MAX, &j.nunits) ||
		       !j.nunits)) {
		fprintf(stderr, "refs-cat: %s: not valid UTF-8 or too long\n",
			j.name);
		return REFS_EXIT_START;
	}

	if (refs_tool_open(&tool, argv[optind], &dev))
		return REFS_EXIT_START;
	ret = refs_volume_open(dev, &(struct refs_open_opts){
			       .older_ckpt = tool.older_ckpt }, &vol);
	if (!ret && refs_tool_efs_load(&efs, "refs-cat", vol)) {
		refs_volume_close(vol);
		refs_dev_put(dev);
		return REFS_EXIT_START;
	}
	if (!ret)
		ret = refs_ns_open(vol, &j.ns);
	if (ret) {
		fprintf(stderr, "refs-cat: %s: volume cannot be opened: %s (%d)\n",
			argv[optind], refs_tool_errtext(ret), ret);
		refs_volume_close(vol);
		refs_dev_put(dev);
		return REFS_EXIT_START;
	}

	for (i = optind + 1; i < argc; i++) {
		ret = do_path(&j, argv[i]);
		if (ret > status)
			status = ret;
	}
	if (fflush(stdout))
		status = 1;

	refs_ns_close(j.ns);
	refs_volume_close(vol);
	refs_dev_put(dev);
	refs_tool_efs_free(&efs);
	return status;
}
