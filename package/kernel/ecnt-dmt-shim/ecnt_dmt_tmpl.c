// SPDX-License-Identifier: GPL-2.0
/*
 * ecnt_dmt_tmpl.c - Minimal kernel-matched metadata template for tc3162_dmt.ko.
 *
 * Installed to /usr/lib/ecnt-dmt/tmpl.ko (never loaded directly). At first boot,
 * ecnt-dmt-repatch harvests its exact Linux-version-matched .modinfo,
 * .gnu.linkonce.this_module, and .rel.gnu.linkonce.this_module (init/exit
 * offsets) to repatch the device's own factory tc3162_dmt.ko in place.
 *
 * The resulting runtime module is explicitly tagged Proprietary so the kernel
 * reflects its actual license status (TAINT_PROPRIETARY_MODULE).
 */

#include <linux/module.h>
#include <linux/init.h>

static int __init ecnt_dmt_tmpl_init(void)
{
	return -ENOSYS;
}

static void __exit ecnt_dmt_tmpl_exit(void)
{
}

module_init(ecnt_dmt_tmpl_init);
module_exit(ecnt_dmt_tmpl_exit);

MODULE_LICENSE("Proprietary");
MODULE_DESCRIPTION("EcoNet VDSL2/ADSL2+ DMT PHY (Factory Runtime Module)");
