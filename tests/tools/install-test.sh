#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# install-test.sh: make install and make uninstall into a staging
# directory (spec 006 T012, FR-042): with PREFIX and DESTDIR exactly the
# tools (refs-fuse with libfuse 3.10+) and their manual pages are installed, the installed tools
# run, and uninstall removes exactly those files. Run by "make test".
# Exit status: 0 all passed, 1 a test failed.

set -u
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0

fail() {
	echo "install-test: FAIL: $*"
	fails=$((fails + 1))
}

tools="refs-cat refs-extract refs-info refs-log refs-ls refs-recover refs-usn"
# refs-fuse where libfuse 3.10 or later is found (spec 007)
pkg-config --atleast-version=3.10 fuse3 2>/dev/null && tools="$tools refs-fuse"
want=$( { for t in $tools; do
		echo "opt/refs/bin/$t"
		echo "opt/refs/share/man/man1/$t.1"
	done; } | sort)

make -s install PREFIX=/opt/refs DESTDIR="$tmp" >"$tmp.log" 2>&1 ||
	fail "make install: $(tail -3 "$tmp.log")"
got=$(cd "$tmp" && find . -type f -printf '%P\n' | sort)
[[ "$got" == "$want" ]] || fail "installed files: $got"
for t in $tools; do
	"$tmp/opt/refs/bin/$t" --version | grep -q "^$t (linux-refs) " ||
		fail "$t does not run"
	[[ $(stat -c %a "$tmp/opt/refs/bin/$t") == 755 ]] || fail "$t mode"
	MANWIDTH=80 man -l "$tmp/opt/refs/share/man/man1/$t.1" 2>/dev/null |
		grep -q "^NAME" || fail "$t.1 does not render"
done
# an existing file next to them is left alone
echo keep >"$tmp/opt/refs/bin/other-tool"
make -s uninstall PREFIX=/opt/refs DESTDIR="$tmp" >"$tmp.log" 2>&1 ||
	fail "make uninstall"
got=$(cd "$tmp" && find . -type f -printf '%P\n')
[[ "$got" == "opt/refs/bin/other-tool" ]] || fail "after uninstall: $got"
rm -f "$tmp.log"

if ((fails)); then
	echo "install-test: $fails failed"
	exit 1
fi
echo "install-test: all passed"
