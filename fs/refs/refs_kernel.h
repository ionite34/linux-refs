/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_kernel.h - kernel-only parts of the shim.
 */
#ifndef REFS_KERNEL_H
#define REFS_KERNEL_H

#include "refs_shim.h"

struct block_device;

int refs_bdev_create(struct block_device *bdev, struct refs_dev **out);

#endif /* REFS_KERNEL_H */
