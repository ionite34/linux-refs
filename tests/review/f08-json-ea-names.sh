#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Review finding 8 (1.5.1): refs-ls --json wrote EA names (raw bytes, not
# display form) without escaping backslashes, so a name could end its JSON
# string and add structure. This builds json_bytes() from
# userspace/tools/refs-ls.c and checks that hostile names give valid JSON
# holding exactly that one name.
# Exit: 0 clean, 1 a difference, 77 no cc or python3.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
command -v cc >/dev/null && command -v python3 >/dev/null || exit 77
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

python3 -I - "$root/userspace/tools/refs-ls.c" "$tmp/p.c" <<'EOF' || exit 1
import sys
src = open(sys.argv[1]).read()
a = src.index("static void json_bytes(")
b = src.index("\n}\n", a) + 3
main = r'''
int main(int argc, char **argv)
{
	printf("{\"eas\":[{\"name\":");
	json_bytes((const u8 *)argv[1], strlen(argv[1]));
	printf("}]}\n");
	return 0;
}
'''
u = src.index("static size_t utf8_len(")
open(sys.argv[2], "w").write("#include <stdio.h>\n#include <string.h>\n"
                             "typedef unsigned char u8;\ntypedef unsigned int u32;\n"
                             + src[u:b] + main)
EOF
cc -o "$tmp/p" "$tmp/p.c" || exit 1
fails=0
for name in '\"}],"x":[{"' 'a\' '\\' $'q\x01\x7f' $'\xc3\x28' 'plain.name' \
	$'caf\xc3\xa9' $'\xc2\x9b'; do
	"$tmp/p" "$name" >"$tmp/out"
	python3 -I -c '
import json, sys
d = json.load(open(sys.argv[1]))
raw = sys.argv[2].encode("utf-8", "surrogateescape")
try:
    want = raw.decode("utf-8")      # valid UTF-8 kept (review N8)
    if any(0x80 <= ord(ch) <= 0x9F for ch in want):
        want = raw.decode("latin-1")  # C1 controls: per byte
except UnicodeDecodeError:
    want = raw.decode("latin-1")
assert list(d) == ["eas"] and len(d["eas"]) == 1 and d["eas"][0]["name"] == want
' "$tmp/out" "$name" || { echo "f08: FAIL for $(printf %q "$name")"; fails=1; }
done
((fails)) || echo "f08: ok"
exit $fails
