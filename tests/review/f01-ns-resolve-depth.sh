#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Review finding 1 (1.5.1): refs_ns_resolve() wrote one slot past its
# directory stack when every component of a path at the component limit
# was a directory. This builds the real function body from fs/refs/refs_ns.c
# with the limit lowered to 3 and the directory lookup stubbed (a new
# directory each time), and runs it under AddressSanitizer.
# Exit: 0 clean, 1 an ASan report or a wrong result, 77 no clang.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
command -v clang >/dev/null || exit 77
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

python3 -I - "${REFS_NS_SRC:-$root/fs/refs/refs_ns.c}" "$tmp/body.inc" <<'EOF'
import sys
src = open(sys.argv[1]).read()
a = src.index("int refs_ns_resolve(")
b = src.index("\n}\n", a) + 3
call = "ret = refs_ns_lookup(ns, stack[depth - 1], c, len, out, namebuf);"
body = src[a:b]
if body.count(call) != 1:
    sys.exit("refs_ns_resolve() changed: update this test")
open(sys.argv[2], "w").write(body.replace(call, call.replace("refs_ns_lookup", "stub_lookup")))
EOF
[[ -s $tmp/body.inc ]] || exit 1

cat >"$tmp/t.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "refs_ns.h"
#include "refs_le.h"
#include "refs_util.h"
#undef REFS_NS_MAX_COMPONENTS
#define REFS_NS_MAX_COMPONENTS 3
void *refs_zalloc(size_t n) { return calloc(1, n); }
void refs_free(void *p) { free(p); }
int refs_ns_stat_dir(struct refs_ns *ns, u64 dir_id, struct refs_record *r)
{ return 0; }
static bool is_dot(const u8 *c, u16 len, int n)
{
	int i;

	if (len != n)
		return false;
	for (i = 0; i < n; i++)
		if (refs_le16(c + 2 * i) != '.')
			return false;
	return true;
}
static u64 next_id = 0x701;
static int stub_lookup(struct refs_ns *ns, u64 dir, const u8 *c, u16 len,
		       struct refs_entry *out, u8 *namebuf)
{
	memset(out, 0, sizeof(*out));
	out->is_dir = true;
	out->dir_id = next_id++;
	return 0;
}
#define refs_ns_resolve probe_resolve
#include "body.inc"
static int run(const char *s)
{
	struct refs_entry e;
	u8 p[64];
	size_t i, n = strlen(s);

	for (i = 0; i < n; i++) {
		p[2 * i] = s[i];
		p[2 * i + 1] = 0;
	}
	return probe_resolve(NULL, p, n, &e, NULL);
}
int main(void)
{
	/* at the limit: three directories pushed; over it: refused */
	if (run("a/b/c") != 0 || run("a/b/c/d") != -ENAMETOOLONG)
		return 1;
	return 0;
}
EOF
clang -g -O0 -fsanitize=address,undefined -fno-sanitize-recover=all \
	-DREFS_USERSPACE -I "$root/fs/refs" -I "$root/userspace" -I "$tmp" \
	-o "$tmp/t" "$tmp/t.c" || exit 1
"$tmp/t" || { echo "f01: FAIL"; exit 1; }
echo "f01: ok"
