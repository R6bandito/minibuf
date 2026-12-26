#include "minibuf.h"

#include <stdint.h>
#include <stdio.h>

/*
 * Focused verification for:
 *   1. Single umbrella header (#include "minibuf.h")
 *   2. MB_DMA_CACHE_LINE alignment enforcement in mb_pool_init(), mb_init(), and mb_check()
 *   3. Default X-Macro startup (MB_INIT_DEFAULT()) under -DMB_DMA_CACHE_LINE=32
 */

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do {                                  \
    if (cond) {                                                \
        g_pass++;                                              \
    } else {                                                   \
        g_fail++;                                              \
        printf("[FAIL] %s (line %d)\n", (msg), __LINE__);      \
    }                                                          \
} while (0)

#if defined(__GNUC__) || defined(__clang__)
#define ALIGN32 __attribute__((aligned(32)))
#else
#define ALIGN32
#endif

int main(void) {
    ALIGN32 uint8_t dma_mem_raw[256u + 32u];
    mb_blk_hdr_t dma_ctrl[4u];
    mb_pool_rt_t rt;
    mb_pool_cfg_t cfg;
    mb_desc_t descs[8u];
    mb_init_cfg_t icfg;
    mb_check_report_t rep;
    mb_err_t err;

    /* 1. Default X-Macro instance via umbrella header minibuf.h passes with MB_DMA_CACHE_LINE=32 */
    err = MB_INIT_DEFAULT();
    CHECK(err == MB_OK, "MB_INIT_DEFAULT succeeds with MB_DMA_CACHE_LINE=32");
    err = mb_check(&rep);
    CHECK(err == MB_OK, "mb_check passes on default instance");

    /* 2. DMA pool with misaligned base (+1 byte off 32B boundary) must fail */
    cfg.base     = dma_mem_raw + 1u;
    cfg.ctrl     = dma_ctrl;
    cfg.blk_size = 64u;
    cfg.count    = 4u;
    cfg.attr     = MB_POOL_ATTR_DMA;
    cfg.src_id   = 0u;
    err = mb_pool_init(&cfg, &rt, 0u);
    CHECK(err == MB_E_INVAL, "DMA pool with misaligned base rejected");

    /* 3. DMA pool with aligned base but non-multiple-of-32 blk_size must fail */
    cfg.base     = dma_mem_raw;
    cfg.blk_size = 100u;
    cfg.count    = 2u;
    err = mb_pool_init(&cfg, &rt, 0u);
    CHECK(err == MB_E_INVAL, "DMA pool with non-32B blk_size rejected");

    /* 4. NORMAL pool with misaligned base and non-32B blk_size is allowed */
    cfg.base     = dma_mem_raw + 3u;
    cfg.blk_size = 50u;
    cfg.count    = 2u;
    cfg.attr     = MB_POOL_ATTR_NORMAL;
    err = mb_pool_init(&cfg, &rt, 0u);
    CHECK(err == MB_OK, "NORMAL pool without 32B alignment accepted");

    /* 5. Aligned DMA pool with multiple-of-32 blk_size succeeds and passes mb_check() */
    cfg.base     = dma_mem_raw;
    cfg.blk_size = 64u;
    cfg.count    = 4u;
    cfg.attr     = MB_POOL_ATTR_DMA;
    icfg.pools         = &cfg;
    icfg.pool_rts      = &rt;
    icfg.pool_reserves = NULL;
    icfg.npools        = 1u;
    icfg.desc_storage  = descs;
    icfg.desc_count    = 8u;
    icfg.ext_storage   = NULL;
    icfg.ext_count     = 0u;
    icfg.on_error      = NULL;
    icfg.svc_notify    = NULL;
    err = mb_init(&icfg);
    CHECK(err == MB_OK, "Aligned DMA pool mb_init succeeds");
    err = mb_check(&rep);
    CHECK(err == MB_OK, "Aligned DMA pool mb_check succeeds");

    /* 6. Mutating blk_size to misaligned value is caught by mb_check() */
    cfg.blk_size = 48u;
    err = mb_check(&rep);
    CHECK(err == MB_E_INVAL, "mb_check catches non-32B DMA blk_size");
    CHECK(rep.invariant_id == 1u, "mb_check reports invariant 1 for DMA alignment");

    /* 7. Mutating base to misaligned address is also caught by mb_check() */
    cfg.blk_size = 64u;
    cfg.base     = dma_mem_raw + 8u;
    err = mb_check(&rep);
    CHECK(err == MB_E_INVAL, "mb_check catches misaligned DMA base");

    printf("test_dma_align: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
