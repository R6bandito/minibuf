#include <stdio.h>
#include <string.h>

#include "mb_buf.h"
#include "mb_chain.h"
#include "mb_diag.h"
#include "mb_ext.h"
#include "mb_share.h"

/*
 * MiniBuf Phase 3 Step 3 (T10: mb_diag) Test Suite.
 * All printf output is strictly ASCII.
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

/* --- Fixture: 2 built-in pools + desc pool + ext pool + simulated ISR --- */
static uint8_t      g_p0_mem[6u * 32u];
static mb_blk_hdr_t g_p0_ctrl[6u];
static uint8_t      g_p1_mem[4u * 128u];
static mb_blk_hdr_t g_p1_ctrl[4u];
static mb_pool_rt_t g_rts[2u];
static mb_desc_t    g_descs[16u];
static mb_ext_t     g_exts[4u];

static const uint16_t g_reserves[2u] = { 1u, 1u };
static const mb_pool_cfg_t g_pools[2u] = {
    { g_p0_mem, g_p0_ctrl,  32u, 6u, MB_POOL_ATTR_NORMAL, 0u },
    { g_p1_mem, g_p1_ctrl, 128u, 4u, MB_POOL_ATTR_DMA,    1u }
};

static int g_sim_isr = 0;
int mb_host_in_isr(void) { return g_sim_isr; }

static void dummy_ext_free(void *base, uint16_t cap, void *arg) {
    (void)base; (void)cap; (void)arg;
}

static uint16_t g_leak_cb_cnt = 0u;
static void leak_counter_cb(const mb_leak_info_t *info, void *ctx) {
    (void)info; (void)ctx;
    g_leak_cb_cnt++;
}

static mb_err_t init_fixture(void) {
    mb_init_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pools         = g_pools;
    cfg.pool_rts      = g_rts;
    cfg.pool_reserves = g_reserves;
    cfg.npools        = 2u;
    cfg.desc_storage  = g_descs;
    cfg.desc_count    = 16u;
    cfg.ext_storage   = g_exts;
    cfg.ext_count     = 4u;
    g_sim_isr         = 0;
    g_leak_cb_cnt     = 0u;
    return mb_init(&cfg);
}

static void test_diag_stats_and_healthy_check(void) {
    mb_stats_t st;
    mb_check_report_t rep;
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    mb_desc_t *cl = NULL;
    mb_desc_t *ext_d = NULL;
    mb_desc_t *ext_isr = NULL;
    uint8_t ext1[16];
    uint8_t ext2[16];

    printf(" [Step 10] test_diag_stats_and_healthy_check\n");
    CHECK(init_fixture() == MB_OK);
    CHECK(mb_check(&rep) == MB_OK);
    CHECK(mb_stats(&st) == MB_OK);
    CHECK(st.npools == 2u && st.desc_free_cnt == 16u && st.ext_free_cnt == 4u);

    /* Mixed active state: pool chain + clone + active ext + deferred ISR ext */
    CHECK(mb_alloc(12u, 4u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(20u, 0u, MB_ALLOC_DMA,  &b) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    CHECK(mb_clone(a, MB_DF_VIEW_RO, &cl) == MB_OK);
    CHECK(mb_attach_ext(ext1, sizeof(ext1), 0u, sizeof(ext1), MB_BF_DMA, dummy_ext_free, NULL, &ext_d) == MB_OK);
    CHECK(mb_attach_ext(ext2, sizeof(ext2), 0u, sizeof(ext2), MB_BF_DMA, dummy_ext_free, NULL, &ext_isr) == MB_OK);
    g_sim_isr = 1;
    mb_free(ext_isr);
    g_sim_isr = 0;

    CHECK(mb_check(&rep) == MB_OK);
    CHECK(mb_stats(&st) == MB_OK);
    CHECK(st.reclaim_pending_cnt == 1u);
    CHECK(mb_dump_leaks(leak_counter_cb, NULL) == 3u); /* a, cl, ext_d */
    CHECK(g_leak_cb_cnt == 3u);

    mb_free(ext_d);
    mb_free(cl);
    mb_free(a);
    (void)mb_service(0u);
    CHECK(mb_check(&rep) == MB_OK);
    CHECK(mb_dump_leaks(leak_counter_cb, NULL) == 0u);
}

static void test_diag_fault_injection(void) {
    mb_check_report_t rep;
    mb_desc_t *a = NULL;
    uint16_t saved;

    printf(" [Step 10] test_diag_fault_injection\n");
    CHECK(init_fixture() == MB_OK);

    /* Reject mb_check() inside ISR */
    g_sim_isr = 1;
    CHECK(mb_check(&rep) == MB_E_CONTEXT);
    g_sim_isr = 0;

    /* I1: off + len exceeds capacity */
    CHECK(mb_alloc(10u, 4u, MB_ALLOC_NONE, &a) == MB_OK);
    saved = a->len;
    a->len = 64u;
    CHECK(mb_check(&rep) != MB_OK && rep.invariant_id == 1u);
    a->len = saved;

    /* I2: tot_len mismatch */
    saved = a->tot_len;
    a->tot_len = 25u;
    CHECK(mb_check(&rep) != MB_OK && rep.invariant_id == 2u);
    a->tot_len = saved;

    /* I4: refcount corruption */
    saved = a->blk->ref_or_next;
    a->blk->ref_or_next = 3u;
    CHECK(mb_check(&rep) != MB_OK && rep.invariant_id == 4u);
    a->blk->ref_or_next = saved;

    /* I7: free_cnt mismatch */
    saved = g_rts[0].free_cnt;
    g_rts[0].free_cnt = (uint16_t)(saved + 1u);
    CHECK(mb_check(&rep) != MB_OK && rep.invariant_id == 7u);
    g_rts[0].free_cnt = saved;

    mb_free(a);
    CHECK(mb_check(&rep) == MB_OK);
}

int main(void) {
    printf("MiniBuf M3 Step 3 (T10: mb_diag) Test Suite\n");
    printf("=== Running Step 10: mb_diag ===\n");
    test_diag_stats_and_healthy_check();
    test_diag_fault_injection();
    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
