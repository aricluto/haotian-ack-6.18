#ifndef _FAKE_ASM_PGTABLE_H
#define _FAKE_ASM_PGTABLE_H
#include <linux/types.h>
typedef unsigned long pgprot_t;
#define pgprot_val(p) (p)
#define PTE_ATTRINDX_MASK 0x1CUL
#define PTE_ATTRINDX(t) ((unsigned long)(t) << 2)
#endif
