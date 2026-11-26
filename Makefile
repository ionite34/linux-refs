# SPDX-License-Identifier: GPL-2.0-only
#
# linux-refs top-level Makefile.
#
#   make lib       userspace library (userspace/build/librefs.a)
#   make test      KUnit-style unit tests in userspace
#   make tools     userspace tools (refs-info, refs-ls, refs-cat,
#                  refs-extract)
#   make install   the tools (and refs-fuse where libfuse 3.10+ is found)
#                  and their manual pages below PREFIX
#                  (default /usr/local), with DESTDIR for staging
#   make uninstall removes exactly those files
#   make itest     integration tests on the lab images (tests/lab/itest.sh;
#                  ITEST_ARGS=--verify-images also checks their SHA256)
#   make itest-spaces  ReFS on Storage Spaces (spec 019): the lab pools of
#                 linux-storage-spaces through its sspaces-export
#   make itest-spaces-dm  the same pools through dm-sspaces in test VMs
#                 (spec 020; kernels built with SSPACES_DIR)
#   make itest-large  the 10 GiB lab images in cache/large
#                  (tests/lab/itest-large.sh)
#   make kmod      kernel module refs.ko (out of tree, KDIR=...)
#   make ktest     kernel module with the KUnit tests built in (needs a
#                  kernel with CONFIG_KUNIT); load it with scripts/kunit-host.sh
#   make quality   checkpatch --strict, kernel-doc, SPDX, sparse if installed
#   make fuzz      libFuzzer harness (clang), FUZZ_TIME seconds (default 30)
#   make clean

KDIR ?= /lib/modules/$(shell uname -r)/build
PREFIX ?= /usr/local
DESTDIR ?=
BINDIR := $(PREFIX)/bin
MANDIR := $(PREFIX)/share/man/man1
ALL_TOOLS := refs-info refs-ls refs-cat refs-extract refs-recover refs-log refs-usn refs-fuse
# refs-fuse only where libfuse 3.10 or later is found (spec 007)
FUSE_OK := $(shell pkg-config --atleast-version=3.10 fuse3 2>/dev/null && echo y)
TOOLS := refs-info refs-ls refs-cat refs-extract refs-recover refs-log refs-usn $(if $(FUSE_OK),refs-fuse)
JOBS ?= $(shell nproc)

.PHONY: all lib test tools itest itest-spaces itest-spaces-dm itest-large itest-containers kmod ktest quality fuzz clean \
	install uninstall
all: lib test tools kmod

lib tools fuzz:
	$(MAKE) -C userspace -j$(JOBS) $@

test:
	$(MAKE) -C userspace -j$(JOBS) test tools
	tests/tools/refs-info-test.sh userspace/build
	tests/tools/refs-ls-test.sh userspace/build
	tests/tools/refs-cat-test.sh userspace/build
	tests/tools/refs-part-test.sh userspace/build
	tests/tools/refs-extract-test.sh userspace/build
	tests/tools/refs-fuse-test.sh userspace/build
	tests/tools/install-test.sh

# spec 006 FR-042: tools and manual pages only, nothing else
install: tools
	install -d "$(DESTDIR)$(BINDIR)" "$(DESTDIR)$(MANDIR)"
	install -m 0755 $(addprefix userspace/build/,$(TOOLS)) "$(DESTDIR)$(BINDIR)/"
	install -m 0644 $(addprefix man/,$(addsuffix .1,$(TOOLS))) "$(DESTDIR)$(MANDIR)/"

uninstall:
	rm -f $(addprefix "$(DESTDIR)$(BINDIR)"/,$(ALL_TOOLS)) \
		$(addprefix "$(DESTDIR)$(MANDIR)"/,$(addsuffix .1,$(ALL_TOOLS)))

itest: test
	tests/lab/itest.sh $(ITEST_ARGS)

# the 10 GiB lab images (cache/large); hashes about 10 GiB per image
# spec 019: ReFS on the lab pools of linux-storage-spaces, through its
# sspaces-export (SSPACES_DIR, its tools built)
itest-spaces: tools
	tests/lab/itest-spaces.sh

# spec 020: the same pools through dm-sspaces and the kernel driver, in
# the test VMs (tests/kernel/build-kernel.sh VERSION KIND with SSPACES_DIR)
itest-spaces-dm:
	tests/lab/itest-spaces-dm.sh

# spec 021: the base lab images as VHDX, VHD and qcow2 (qemu-img), through
# the image layer and the tools
itest-containers: tools
	tests/lab/itest-containers.sh

itest-large: test
	tests/lab/itest-large.sh

kmod:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/fs/refs -j$(JOBS) modules

ktest:
	@grep -qE '^CONFIG_KUNIT=(y|m)' $(KDIR)/.config || \
		{ echo "ktest: $(KDIR) has no CONFIG_KUNIT; see specs/002 plan"; exit 1; }
	$(MAKE) -C $(KDIR) M=$(CURDIR)/fs/refs -j$(JOBS) REFS_KUNIT=y modules

quality:
	KDIR=$(KDIR) scripts/check-quality.sh

clean:
	$(MAKE) -C userspace clean
	-$(MAKE) -C $(KDIR) M=$(CURDIR)/fs/refs clean
