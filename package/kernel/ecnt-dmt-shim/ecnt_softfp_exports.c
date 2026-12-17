// SPDX-License-Identifier: GPL-2.0
/*
 * ecnt_softfp_exports.c - Export GCC libgcc soft-fp helpers (compiled into
 * ecnt_dmt_shim.ko with -mno-abicalls -fno-pic -msoft-float) so runtime-loaded
 * EcoNet DMT PHY modules can resolve IEEE-754 soft-float arithmetic without
 * static relinking.
 */

#include <linux/export.h>

extern void __adddf3(void);
extern void __addsf3(void);
extern void __divdf3(void);
extern void __divsf3(void);
extern void __eqdf2(void);
extern void __eqsf2(void);
extern void __extendsfdf2(void);
extern void __fixdfsi(void);
extern void __fixsfsi(void);
extern void __fixunsdfsi(void);
extern void __fixunssfsi(void);
extern void __floatsidf(void);
extern void __floatsisf(void);
extern void __floatunsidf(void);
extern void __floatunsisf(void);
extern void __gedf2(void);
extern void __gesf2(void);
extern void __gtdf2(void);
extern void __gtsf2(void);
extern void __ledf2(void);
extern void __lesf2(void);
extern void __ltdf2(void);
extern void __ltsf2(void);
extern void __muldf3(void);
extern void __mulsf3(void);
extern void __nedf2(void);
extern void __nesf2(void);
extern void __subdf3(void);
extern void __subsf3(void);
extern void __truncdfsf2(void);

EXPORT_SYMBOL(__adddf3);
EXPORT_SYMBOL(__addsf3);
EXPORT_SYMBOL(__divdf3);
EXPORT_SYMBOL(__divsf3);
EXPORT_SYMBOL(__eqdf2);
EXPORT_SYMBOL(__eqsf2);
EXPORT_SYMBOL(__extendsfdf2);
EXPORT_SYMBOL(__fixdfsi);
EXPORT_SYMBOL(__fixsfsi);
EXPORT_SYMBOL(__fixunsdfsi);
EXPORT_SYMBOL(__fixunssfsi);
EXPORT_SYMBOL(__floatsidf);
EXPORT_SYMBOL(__floatsisf);
EXPORT_SYMBOL(__floatunsidf);
EXPORT_SYMBOL(__floatunsisf);
EXPORT_SYMBOL(__gedf2);
EXPORT_SYMBOL(__gesf2);
EXPORT_SYMBOL(__gtdf2);
EXPORT_SYMBOL(__gtsf2);
EXPORT_SYMBOL(__ledf2);
EXPORT_SYMBOL(__lesf2);
EXPORT_SYMBOL(__ltdf2);
EXPORT_SYMBOL(__ltsf2);
EXPORT_SYMBOL(__muldf3);
EXPORT_SYMBOL(__mulsf3);
EXPORT_SYMBOL(__nedf2);
EXPORT_SYMBOL(__nesf2);
EXPORT_SYMBOL(__subdf3);
EXPORT_SYMBOL(__subsf3);
EXPORT_SYMBOL(__truncdfsf2);
