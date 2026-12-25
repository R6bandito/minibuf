#include <stdio.h>
#include <string.h>

#include "mb_buf.h"
#include "mb_chain.h"
#include "mb_ext.h"

/*
 * MiniBuf Phase 3 Step 1 (mb_ext + mb_svc) Test Suite.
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

/* --- Fixture: 1 normal pool + descriptor pool + 4 ext control objects --- */
static uint8_t      g_p0_mem[4u * 32u];
static mb_blk_hdr_t g_p0_ctrl[4u];
static mb_pool_rt_t g_rts[1u];
static mb_desc_t    g_descs[8u];
static mb_ext_t     g_exts[4u];

static const mb_pool_cfg_t g_pools[1u] = {
    { g_p0_mem, g_p0_ctrl, 32u, 4u, MB_POOL_ATTR_NORMAL, 0u }
};

static int g_sim_isr = 0;
static uint32_t g_notify_calls = 0u;
static uint32_t g_notify_last_flags = 0u;

int mb_host_in_isr(void) {
    return g_sim_isr;
}

static void test_svc_notify(uint32_t svc_flags) {
    g_notify_calls++;
    g_notify_last_flags = svc_flags;
}

static uint32_t g_cb_calls = 0u;
static void    *g_cb_last_base = NULL;
static uint16_t g_cb_last_cap  = 0u;
static void    *g_cb_last_arg  = NULL;

static void test_free_cb(void *base, uint16_t cap, void *arg) {
    g_cb_calls++;
    g_cb_last_base = base;
    g_cb_last_cap  = cap;
    g_cb_last_arg  = arg;
}

static mb_err_t init_fixture(void) {
    mb_init_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pools        = g_pools;
    cfg.pool_rts     = g_rts;
    cfg.npools       = 1u;
    cfg.desc_storage = g_descs;
    cfg.desc_count   = 8u;
    cfg.ext_storage  = g_exts;
    cfg.ext_count    = 4u;
    cfg.svc_notify   = test_svc_notify;
    g_sim_isr        = 0;
    g_notify_calls   = 0u;
    g_notify_last_flags = 0u;
    g_cb_calls       = 0u;
    g_cb_last_base   = NULL;
    g_cb_last_cap    = 0u;
    g_cb_last_arg    = NULL;
    return mb_init(&cfg);
}

static void test_ext_pool_basic(void) {
    mb_ext_pool_t p;
    mb_ext_t *a;
    mb_ext_t *b;

    printf(" [Step 7] test_ext_pool_basic\n");
    CHECK(mb_ext_pool_init(&p, g_exts, 4u) == MB_OK);
    a = mb_ext_pool_pop(&p);
    b = mb_ext_pool_pop(&p);
    CHECK(a != NULL && b != NULL && a != b);
    CHECK(mb_ext_is_valid_ptr(&p, a) == true);
    CHECK(mb_ext_pool_push(&p, a) == MB_OK);
    CHECK(mb_ext_pool_push(&p, a) == MB_E_STATE); /* Double-free rejected */
    CHECK(mb_ext_pool_push(&p, b) == MB_OK);
}

static void test_ext_attach_and_free(void) {
    static const uint8_t rom_data[] = "HTTP/1.1 200 OK\r\n";
    uint8_t ram_ext[24];
    mb_desc_t *d = NULL;
    mb_desc_t *hdr = NULL;
    int cookie = 42;

    printf(" [Step 7] test_ext_attach_and_free\n");
    CHECK(init_fixture() == MB_OK);

    /* Flash-style ROM constant: free_fn == NULL, MB_BF_RO */
    CHECK(mb_attach_ext((void *)rom_data, (uint16_t)(sizeof(rom_data) - 1u), 0u,
                        (uint16_t)(sizeof(rom_data) - 1u), MB_BF_RO, NULL, NULL, &d) == MB_OK);
    if (d != NULL) {
        CHECK(mb_is_writable(d) == false);
        CHECK(mb_data(d) == rom_data);
        mb_free(d);
    }

    /* External writable region chained after a normal pool header */
    memset(ram_ext, 0x5Au, sizeof(ram_ext));
    CHECK(mb_alloc(14u, 0u, MB_ALLOC_NONE, &hdr) == MB_OK);
    CHECK(mb_attach_ext(ram_ext, sizeof(ram_ext), 0u, sizeof(ram_ext),
                        MB_BF_DMA, test_free_cb, &cookie, &d) == MB_OK);
    if ((hdr != NULL) && (d != NULL)) {
        CHECK(mb_cat(hdr, d) == MB_OK);
        CHECK(mb_tot_len(hdr) == 38u);
        mb_free(hdr);
        CHECK(g_cb_calls == 1u && g_cb_last_base == ram_ext && g_cb_last_arg == &cookie);
    } else {
        mb_free(hdr);
        mb_free(d);
    }
}

static void test_ext_isr_deferred_reclaim(void) {
    uint8_t buf1[16];
    uint8_t buf2[16];
    uint8_t buf3[16];
    mb_desc_t *d1 = NULL;
    mb_desc_t *d2 = NULL;
    mb_desc_t *d3 = NULL;
    const mb_core_t *c;
    int k1 = 1, k2 = 2, k3 = 3;

    printf(" [Step 7] test_ext_isr_deferred_reclaim\n");
    CHECK(init_fixture() == MB_OK);
    c = mb_core_get();

    /* Non-ISR-safe external blocks freed in ISR MUST be deferred to reclaim_head */
    CHECK(mb_attach_ext(buf1, sizeof(buf1), 0u, sizeof(buf1), MB_BF_DMA, test_free_cb, &k1, &d1) == MB_OK);
    CHECK(mb_attach_ext(buf2, sizeof(buf2), 0u, sizeof(buf2), MB_BF_DMA, test_free_cb, &k2, &d2) == MB_OK);
    /* ISR-safe external block freed in ISR MUST execute immediately */
    CHECK(mb_attach_ext(buf3, sizeof(buf3), 0u, sizeof(buf3),
                        (uint8_t)(MB_BF_DMA | MB_BF_FREE_ISR_SAFE), test_free_cb, &k3, &d3) == MB_OK);

    g_sim_isr = 1;
    mb_free(d1);
    mb_free(d2);
    CHECK(g_cb_calls == 0u);
    CHECK(g_notify_calls == 2u);
    CHECK((c->svc_flags & MB_SVC_RECLAIM_PENDING) != 0u);
    CHECK(mb_service(0u) == 0u); /* Must refuse to run in ISR */

    mb_free(d3);
    CHECK(g_cb_calls == 1u && g_cb_last_base == buf3 && g_cb_last_arg == &k3);
    g_sim_isr = 0;

    /* Drain 1 item at a time in task context */
    CHECK(mb_service(1u) == 1u);
    CHECK(g_cb_calls == 2u);
    CHECK((c->svc_flags & MB_SVC_RECLAIM_PENDING) != 0u);
    CHECK(mb_service(0u) == 1u);
    CHECK(g_cb_calls == 3u);
    CHECK((c->svc_flags & MB_SVC_RECLAIM_PENDING) == 0u);
    CHECK(c->reclaim_head == NULL);
    CHECK(c->ext_pool.free_cnt == 4u);
    CHECK(c->desc_pool.free_cnt == 8u);
}

int main(void) {
    printf("MiniBuf M3 Step 1 (mb_ext + mb_svc) Test Suite\n");
    printf("=== Running Step 7: mb_ext ===\n");
    test_ext_pool_basic();
    test_ext_attach_and_free();
    test_ext_isr_deferred_reclaim();
    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
