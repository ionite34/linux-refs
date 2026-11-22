// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_module.c - module entry points: registers the read-only filesystem
 * type "refs" (spec 008). In test builds the KUnit suites run when the
 * module loads or at boot.
 */
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>

#include "refs_fs.h"

static int __init refs_init(void)
{
	int ret = refs_inode_cache_init();

	if (ret)
		return ret;
	ret = register_filesystem(&refs_fs_type);
	if (ret)
		refs_inode_cache_destroy();
	return ret;
}

static void __exit refs_exit(void)
{
	unregister_filesystem(&refs_fs_type);
	refs_inode_cache_destroy();
}

module_init(refs_init);
module_exit(refs_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only Microsoft ReFS support");
