// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_user.c - userspace back end of the shim: memory, logging and
 * read-only file devices (image files, partition views or block devices).
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <linux/fs.h>

#include "refs_le.h"
#include "refs_user.h"
#include "refs_crc.h"
#include "refs_vbr.h"

static int fail_alloc_after = -1;
static bool log_quiet;
static refs_user_log_fn log_fn;

void refs_user_fail_alloc_after(int n)
{
	fail_alloc_after = n;
}

#ifdef REFS_TEST_HOOKS
/*
 * The tool tests read synthetic volumes with small containers
 * (refs_vbr_any_container_size, refs_vbr.c): only in the test build of
 * the tools (make test: userspace/build/test, -DREFS_TEST_HOOKS), never in
 * the tools that are installed or packaged (review N5)
 */
__attribute__((constructor)) static void refs_user_test_env(void)
{
	if (getenv("REFS_TEST_ANY_CONTAINER_SIZE"))
		refs_vbr_any_container_size = true;
}
#endif

void refs_user_set_log_quiet(bool quiet)
{
	log_quiet = quiet;
}

/**
 * refs_user_set_log_fn() - send the core's log lines elsewhere
 * @fn: called with the level and the formatted line (no prefix, no
 *	newline); NULL restores standard error
 *
 * The FUSE driver sends them to syslog once it runs in the background
 * (spec 007 T004). Called with the daemon's core lock held.
 */
void refs_user_set_log_fn(refs_user_log_fn fn)
{
	log_fn = fn;
}

/**
 * refs_zalloc() - allocate zeroed memory
 * @size: number of bytes
 *
 * Return: the memory, or NULL if it cannot be allocated.
 */
void *refs_zalloc(size_t size)
{
	if (fail_alloc_after == 0)
		return NULL;
	if (fail_alloc_after > 0)
		fail_alloc_after--;
	return calloc(1, size ? size : 1);
}

/**
 * refs_alloc() - allocate memory that is not zeroed
 * @size: number of bytes
 *
 * Only for buffers the caller fills completely before reading them (the
 * page data of refs_page_read(), spec 012 T008); counts for
 * refs_user_fail_alloc_after() as refs_zalloc() does.
 *
 * Return: the memory, or NULL if it cannot be allocated.
 */
void *refs_alloc(size_t size)
{
	if (fail_alloc_after == 0)
		return NULL;
	if (fail_alloc_after > 0)
		fail_alloc_after--;
	return malloc(size ? size : 1);
}

/**
 * refs_free() - free memory from refs_zalloc() or refs_alloc()
 * @ptr: the memory; NULL is allowed
 */
void refs_free(void *ptr)
{
	free(ptr);
}

/**
 * refs_crc32c_update() - CRC-32C register update (table code)
 * @crc: register value
 * @p: data
 * @len: length in bytes
 *
 * Return: the new register value.
 */
u32 refs_crc32c_update(u32 crc, const void *p, size_t len)
{
	return refs_crc32c_generic(crc, p, len);
}

/*
 * CRC-64/NVME eight bytes at a time ("slicing by 8"): crc64_slice[0] is
 * the generic byte table, crc64_slice[k] advances a byte by k more bytes
 * of zeros. Built once from refs_crc64_generic() before main(); the kernel
 * uses its own crc64_nvme() instead (refs_kshim.c).
 */
static u64 crc64_slice[8][256];

__attribute__((constructor)) static void crc64_slice_init(void)
{
	unsigned int i, k;

	for (i = 0; i < 256; i++) {
		u8 b = i;

		crc64_slice[0][i] = refs_crc64_generic(0, &b, 1);
	}
	for (k = 1; k < 8; k++)
		for (i = 0; i < 256; i++) {
			u64 c = crc64_slice[k - 1][i];

			crc64_slice[k][i] = (c >> 8) ^ crc64_slice[0][c & 0xff];
		}
}

/**
 * refs_crc64_update() - CRC-64/NVME register update (slicing by 8)
 * @crc: register value
 * @p: data
 * @len: length in bytes
 *
 * Return: the new register value, the same as refs_crc64_generic().
 */
u64 refs_crc64_update(u64 crc, const void *p, size_t len)
{
	const u8 *b = p;

	while (len >= 8) {
		crc ^= refs_le64(b);
		crc = crc64_slice[7][crc & 0xff] ^
		      crc64_slice[6][(crc >> 8) & 0xff] ^
		      crc64_slice[5][(crc >> 16) & 0xff] ^
		      crc64_slice[4][(crc >> 24) & 0xff] ^
		      crc64_slice[3][(crc >> 32) & 0xff] ^
		      crc64_slice[2][(crc >> 40) & 0xff] ^
		      crc64_slice[1][(crc >> 48) & 0xff] ^
		      crc64_slice[0][crc >> 56];
		b += 8;
		len -= 8;
	}
	return refs_crc64_generic(crc, b, len);
}

static const char *const level_names[] = {
	[REFS_LOG_ERR] = "error",
	[REFS_LOG_WARN] = "warning",
	[REFS_LOG_INFO] = "info",
	[REFS_LOG_DBG] = "debug",
};

static void vlog(enum refs_log_level level, const char *fmt, va_list ap)
{
	if (log_quiet || (level == REFS_LOG_DBG && !getenv("REFS_DEBUG")))
		return;
	if (log_fn) {
		char line[512];

		vsnprintf(line, sizeof(line), fmt, ap);
		log_fn(level, line);
		return;
	}
	fprintf(stderr, "refs: %s: ", level_names[level]);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
}

/**
 * refs_log() - log a message to standard error
 * @level: severity; debug messages only appear with REFS_DEBUG set
 * @fmt: printf-style format
 */
void refs_log(enum refs_log_level level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vlog(level, fmt, ap);
	va_end(ap);
}

/**
 * refs_log_ratelimited() - log at most 10 messages per 5 seconds
 * @level: severity
 * @fmt: printf-style format
 *
 * Same limits as the kernel's default ratelimit.
 */
void refs_log_ratelimited(enum refs_log_level level, const char *fmt, ...)
{
	static time_t window;
	static int count;
	time_t now = time(NULL);
	va_list ap;

	if (now - window >= 5) {
		window = now;
		count = 0;
	}
	if (++count > 10)
		return;
	va_start(ap, fmt);
	vlog(level, fmt, ap);
	va_end(ap);
}

struct filedev {
	struct refs_dev dev;
	int fd;
};

static int filedev_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	struct filedev *f = (struct filedev *)dev;
	u8 *p = buf;

	while (len) {
		ssize_t n = pread(f->fd, p, len, (off_t)off);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		if (n == 0)
			return -EIO;	/* short read: never return partial data */
		p += n;
		off += (u64)n;
		len -= (size_t)n;
	}
	return 0;
}

static void filedev_release(struct refs_dev *dev)
{
	struct filedev *f = (struct filedev *)dev;

	close(f->fd);
	refs_free(f);
}

static const struct refs_dev_ops filedev_ops = {
	.read = filedev_read,
	.release = filedev_release,
};

/**
 * refs_filedev_open() - open a file or block device read-only as a device
 * @path: image file, partition view or block device
 * @out: receives the device; release it with refs_dev_put()
 *
 * Return: 0 on success or a negative errno.
 */
int refs_filedev_open(const char *path, struct refs_dev **out)
{
	int fd;

	if (!path || !out)
		return -EINVAL;
	*out = NULL;
	/* O_NONBLOCK: a FIFO given as the image must not block the open */
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0)
		return -errno;
	return refs_filedev_from_fd(fd, out);
}

/**
 * refs_filedev_from_fd() - a device over a file already open (the image
 *	layer opens a parent once and checks that file, review N10)
 * @fd: open for reading; owned from now on, also on failure
 * @out: the device
 *
 * Return: 0, -EINVAL for anything but a regular file or block device, or
 * a negative errno.
 */
int refs_filedev_from_fd(int fd, struct refs_dev **out)
{
	struct filedev *f;
	struct stat st;
	u64 size;
	int err;

	*out = NULL;
	if (fstat(fd, &st) < 0)
		goto fail_errno;
	if ((S_ISREG(st.st_mode) || S_ISBLK(st.st_mode)) &&
	    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK) < 0)
		goto fail_errno;
	if (S_ISBLK(st.st_mode)) {
		if (ioctl(fd, BLKGETSIZE64, &size) < 0)
			goto fail_errno;
	} else if (S_ISREG(st.st_mode)) {
		size = (u64)st.st_size;
	} else {
		close(fd);
		return -EINVAL;
	}
	f = refs_zalloc(sizeof(*f));
	if (!f) {
		close(fd);
		return -ENOMEM;
	}
	f->dev.ops = &filedev_ops;
	f->dev.priv = NULL;
	f->dev.size = size;
	f->fd = fd;
	*out = &f->dev;
	return 0;

fail_errno:
	err = -errno;
	close(fd);
	return err;
}

struct slice {
	struct refs_dev *base;
	u64 off;
};

static int slicedev_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	struct slice *sl = dev->priv;

	return refs_dev_read(sl->base, sl->off + off, buf, len);
}

static void slicedev_release(struct refs_dev *dev)
{
	struct slice *sl = dev->priv;

	refs_dev_put(sl->base);
	refs_free(sl);
	refs_free(dev);
}

static const struct refs_dev_ops slicedev_ops = {
	.read = slicedev_read,
	.release = slicedev_release,
};

/**
 * refs_slicedev_create() - a device for the bytes of @base from @off on,
 *	for example a partition inside a whole-disk image
 * @base: the device; owned by the slice from now on, also on failure
 * @off: byte offset of the slice
 * @out: the slice device
 *
 * Return: 0, -ERANGE when @off is not inside @base, or -ENOMEM.
 */
int refs_slicedev_create(struct refs_dev *base, u64 off, struct refs_dev **out)
{
	return refs_slicedev_range(base, off, off < base->size ?
				   base->size - off : 0, out);
}

/*
 * refs_slicedev_range() - like refs_slicedev_create(), limited to @len
 * bytes (a partition); the range must lie inside @base.
 */
int refs_slicedev_range(struct refs_dev *base, u64 off, u64 len,
			struct refs_dev **out)
{
	struct refs_dev *dev;
	struct slice *sl;

	if (off >= base->size || !len || len > base->size - off) {
		refs_dev_put(base);
		return -ERANGE;
	}
	dev = refs_zalloc(sizeof(*dev));
	sl = refs_zalloc(sizeof(*sl));
	if (!dev || !sl) {
		refs_free(dev);
		refs_free(sl);
		refs_dev_put(base);
		return -ENOMEM;
	}
	sl->base = base;
	sl->off = off;
	dev->ops = &slicedev_ops;
	dev->priv = sl;
	dev->size = len;
	*out = dev;
	return 0;
}

