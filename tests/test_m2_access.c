#include <stdio.h>
#include <string.h>

#include "mb_access.h"
#include "mb_buf.h"
#include "mb_chain.h"
#include "mb_share.h"

/*
 * MiniBuf Phase 2 Step 3 (mb_access) Test Suite.
 * All printf output is ASCII-only; returned pointers are NULL-guarded so
 * unimplemented TODO stubs fail cleanly without crashing.
 */

static int g_pass = 0;
static int g_fail = 0;

static void record_check(int cond, const char *expr, const char *file, int line) {
    if (cond)
        g_pass++;
    else {
        g_fail++;
        printf("  [FAIL] %s:%d: %s\n", file, line, expr);
    }
}

#define CHECK(cond) record_check((cond) ? 1 : 0, #cond, __FILE__, __LINE__)

/* --- Fixture: pool0 (NORMAL, 32B) and pool1 (DMA, 128B) --- */
static uint8_t      g_p0_mem[6u * 32u];
static mb_blk_hdr_t g_p0_ctrl[6u];
static uint8_t      g_p1_mem[3u * 128u];
static mb_blk_hdr_t g_p1_ctrl[3u];
static mb_pool_rt_t g_rts[2u];
static mb_desc_t    g_descs[16u];

static const mb_pool_cfg_t g_pools[2u] = {
    { g_p0_mem, g_p0_ctrl,  32u, 6u, MB_POOL_ATTR_NORMAL, 0u },
    { g_p1_mem, g_p1_ctrl, 128u, 3u, MB_POOL_ATTR_DMA,    1u }
};

static mb_err_t init_fixture(void) {
    mb_init_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pools         = g_pools;
    cfg.pool_rts      = g_rts;
    cfg.pool_reserves = NULL;
    cfg.npools        = 2u;
    cfg.desc_storage  = g_descs;
    cfg.desc_count    = 16u;
    cfg.on_error      = NULL;
    return mb_init(&cfg);
}

static void check_all_freed(void) {
    const mb_core_t *c = mb_core_get();
    CHECK(c->pool_rts[0].free_cnt == 6u);
    CHECK(c->pool_rts[1].free_cnt == 3u);
    CHECK(c->desc_pool.free_cnt == 16u);
}

static void fill_chain_seq(mb_desc_t *head, uint8_t start) {
    mb_desc_t *seg;
    uint8_t v = start;
    for (seg = head; seg != NULL; seg = seg->next) {
        uint8_t *p = mb_data(seg);
        uint16_t i;
        if (p == NULL)
            return;
        for (i = 0u; i < seg->len; i++)
            p[i] = v++;
    }
}

static int check_seq(const uint8_t *buf, uint16_t len, uint8_t start) {
    uint16_t i;
    for (i = 0u; i < len; i++) {
        if (buf[i] != (uint8_t)(start + i))
            return 0;
    }
    return 1;
}

/* ==========================================================================
 * Step 6 tests: mb_access
 * ========================================================================== */

static void test_access_header_ptr(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    mb_desc_t *c = NULL;
    uint8_t scratch[32];
    const uint8_t *hp;

    printf(" [Step 6] test_access_header_ptr\n");
    CHECK(init_fixture() == MB_OK);

    /* Build 3-segment chain: 12B + 6B + 14B = 32B */
    CHECK(mb_alloc(12u, 4u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(6u,  0u, MB_ALLOC_NONE, &b) == MB_OK);
    CHECK(mb_alloc(14u, 0u, MB_ALLOC_NONE, &c) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    CHECK(mb_cat(a, c) == MB_OK);
    fill_chain_seq(a, 0x10u);

    /* Invalid / out-of-range cases */
    CHECK(mb_header_ptr(NULL, 0u, 4u, scratch) == NULL);
    CHECK(mb_header_ptr(a, 0u, 0u, scratch) == NULL);
    CHECK(mb_header_ptr(a, 28u, 8u, scratch) == NULL);

    /* Contiguous inside segment 0: MUST return direct internal pointer (0 copy) */
    hp = mb_header_ptr(a, 2u, 8u, scratch);
    CHECK(hp != NULL);
    CHECK(hp == mb_data(a) + 2u);
    CHECK(hp != scratch);
    if (hp != NULL)
        CHECK(check_seq(hp, 8u, 0x12u));

    /* Contiguous inside segment 2 even when scratch == NULL */
    hp = mb_header_ptr(a, 20u, 10u, NULL);
    CHECK(hp == mb_data(c) + 2u);
    if (hp != NULL)
        CHECK(check_seq(hp, 10u, (uint8_t)(0x10u + 20u)));

    /* Spanning 2 segments [8, 16) = 4B from a + 4B from b */
    CHECK(mb_header_ptr(a, 8u, 8u, NULL) == NULL);
    hp = mb_header_ptr(a, 8u, 8u, scratch);
    CHECK(hp == scratch);
    if (hp != NULL)
        CHECK(check_seq(hp, 8u, (uint8_t)(0x10u + 8u)));

    /* Spanning 3 segments [10, 24) = 2B from a + 6B from b + 6B from c */
    hp = mb_header_ptr(a, 10u, 14u, scratch);
    CHECK(hp == scratch);
    if (hp != NULL)
        CHECK(check_seq(hp, 14u, (uint8_t)(0x10u + 10u)));

    mb_free(a);
    check_all_freed();
}

static void test_access_copy_out_in(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    mb_desc_t *ro = NULL;
    uint8_t tmp[32];
    uint8_t src[12];
    uint16_t i;

    printf(" [Step 6] test_access_copy_out_in\n");
    CHECK(init_fixture() == MB_OK);
    CHECK(mb_alloc(10u, 0u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(12u, 0u, MB_ALLOC_NONE, &b) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    fill_chain_seq(a, 0x20u);

    CHECK(mb_copy_out(a, 6u, 12u, tmp) == 12u);
    CHECK(check_seq(tmp, 12u, 0x26u));
    CHECK(mb_copy_out(a, 18u, 10u, tmp) == 4u);
    CHECK(check_seq(tmp, 4u, (uint8_t)(0x20u + 18u)));

    for (i = 0u; i < 12u; i++)
        src[i] = (uint8_t)(0xA0u + i);
    CHECK(mb_copy_in(a, 5u, 12u, src) == MB_OK);
    CHECK(mb_copy_out(a, 5u, 12u, tmp) == 12u);
    CHECK(memcmp(tmp, src, 12u) == 0);

    /* Reject write when any touched segment is shared */
    CHECK(mb_clone(a, 0u, &ro) == MB_OK);
    CHECK(mb_copy_in(a, 5u, 12u, src) == MB_E_SHARED);
    mb_free(ro);
    mb_free(a);
    check_all_freed();
}

static void test_access_pullup_linearize_compact(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    uint8_t *dp = NULL;
    uint8_t tmp[64];

    printf(" [Step 6] test_access_pullup_linearize_compact\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(8u, 4u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(20u, 0u, MB_ALLOC_NONE, &b) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    fill_chain_seq(a, 0x50u);

    CHECK(mb_pullup(&a, 20u, &dp) == MB_OK);
    CHECK(a != NULL && a->len >= 20u);
    if (dp != NULL)
        CHECK(check_seq(dp, 20u, 0x50u));

    CHECK(mb_linearize(&a, 8u) == MB_OK);
    CHECK(a != NULL && a->next == NULL && a->off == 8u && a->tot_len == 28u);
    CHECK(mb_copy_out(a, 0u, 28u, tmp) == 28u);
    CHECK(check_seq(tmp, 28u, 0x50u));
    mb_free(a);

    /* COPYBREAK: 20B DMA block stays in pool1 (128B) because no smaller DMA pool exists */
    CHECK(mb_alloc(20u, 0u, MB_ALLOC_DMA, &a) == MB_OK);
    fill_chain_seq(a, 0x80u);
    CHECK(mb_compact_small(&a, 64u) == MB_OK);
    CHECK(a != NULL && mb_blk_cap(a->blk) == 128u && ((a->blk->bflags & MB_BF_DMA) != 0u));
    CHECK(mb_copy_out(a, 0u, 20u, tmp) == 20u && check_seq(tmp, 20u, 0x80u));
    mb_free(a);

    /* COPYBREAK: 2-segment NORMAL packet (10B + 10B in 2x32B=64B) compacts into 1x32B */
    CHECK(mb_alloc(10u, 0u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(10u, 0u, MB_ALLOC_NONE, &b) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    fill_chain_seq(a, 0x30u);
    CHECK(mb_compact_small(&a, 16u) == MB_OK); /* tot_len(20) >= threshold(16): no-op */
    CHECK(a != NULL && a->next != NULL);
    CHECK(mb_compact_small(&a, 64u) == MB_OK); /* tot_len(20) < threshold(64): compact! */
    CHECK(a != NULL && a->next == NULL && a->tot_len == 20u && mb_blk_cap(a->blk) == 32u);
    CHECK(mb_copy_out(a, 0u, 20u, tmp) == 20u && check_seq(tmp, 20u, 0x30u));
    mb_free(a);
    check_all_freed();
}

int main(void) {
    printf("MiniBuf M2 Step 3 (mb_access) Test Suite\n");
    printf("=== Running Step 6: mb_access ===\n");
    test_access_header_ptr();
    test_access_copy_out_in();
    test_access_pullup_linearize_compact();
    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
