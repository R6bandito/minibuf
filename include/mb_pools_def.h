#ifndef MB_POOLS_DEF_H
#define MB_POOLS_DEF_H

#include "mb_types.h"

/*
 * Single-source-of-truth X-Macro configuration table for MiniBuf default instance.
 *
 * Usage:
 *   Edit MB_POOL_LIST(X) below (plus MB_CFG_DESC_COUNT / MB_CFG_EXT_COUNT), then call
 *   mb_init_default(on_error, svc_notify) or MB_INIT_DEFAULT() once at startup.
 *
 * IMPORTANT rules:
 *   1. Entries MUST be sorted in ascending order of blk_size (validated by mb_init()).
 *   2. Pool names must be valid unique C identifiers (used to generate static arrays & enum IDs).
 *   3. Total blocks per pool must be < MB_FREE_END (65535).
 *
 * Optional MCU memory placement hooks (override via compiler flags or before including):
 *   - MB_MEM_ATTR_POOL_MEM: e.g. __attribute__((section(".dma_ram"), aligned(32)))
 *   - MB_MEM_ATTR_CTRL:     e.g. __attribute__((section(".dtcm")))
 */

#ifndef MB_MEM_ATTR_POOL_MEM
#if defined(__GNUC__) || defined(__clang__)
#define MB_MEM_ATTR_POOL_MEM __attribute__((aligned(32)))
#else
#define MB_MEM_ATTR_POOL_MEM
#endif
#endif

#ifndef MB_MEM_ATTR_CTRL
#define MB_MEM_ATTR_CTRL
#endif

#ifndef MB_CFG_DESC_COUNT
#define MB_CFG_DESC_COUNT 64u
#endif

#ifndef MB_CFG_EXT_COUNT
/* Set to 0 to disable external memory control objects completely (0 RAM overhead) */
#define MB_CFG_EXT_COUNT 16u
#endif

#ifndef MB_POOL_LIST
/*
 * Per-pool memory placement (6th column: mem_attr):
 *   MB_POOL_ATTR_DMA is ONLY a logical runtime capability tag; it does NOT move
 *   a pool into a specific RAM region by itself. Physical placement is decided
 *   by your linker script (.ld / .sct) plus the section attribute passed here.
 *
 *   - Single-SRAM MCUs: keep MB_MEM_ATTR_POOL_MEM on every row (default .bss).
 *   - Multi-RAM MCUs (e.g. STM32F407 CCMRAM+SRAM, STM32H7 DTCM+D2 SRAM):
 *     Wrap attributes in single-token helper macros (avoids commas inside
 *     __attribute__((...)) splitting X-Macro arguments) and match your linker
 *     script section names:
 *
 *       #define MB_SEC_CCMRAM  __attribute__((section(".ccmram"),  aligned(4)))
 *       #define MB_SEC_DMA_RAM __attribute__((section(".dma_ram"), aligned(32)))
 *       // X(small,   64u, 32u, 2u, MB_POOL_ATTR_NORMAL, MB_SEC_CCMRAM)
 *       // X(mid,    256u, 16u, 2u, MB_POOL_ATTR_DMA,    MB_SEC_DMA_RAM)
 *       // X(large, 1536u,  8u, 1u, MB_POOL_ATTR_DMA,    MB_SEC_DMA_RAM)
 */
/*       X(name,   blk_size, count, reserve, attr,                mem_attr) */
#define MB_POOL_LIST(X)                                                            \
    X(small,   64u,    32u,   2u,   MB_POOL_ATTR_NORMAL, MB_MEM_ATTR_POOL_MEM)     \
    X(mid,    256u,    16u,   2u,   MB_POOL_ATTR_DMA,    MB_MEM_ATTR_POOL_MEM)     \
    X(large, 1536u,     8u,   1u,   MB_POOL_ATTR_DMA,    MB_MEM_ATTR_POOL_MEM)
#endif

#endif /* MB_POOLS_DEF_H */
