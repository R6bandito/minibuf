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

int main(void) {
    printf("MiniBuf M3 Step 1 (mb_ext + mb_svc) Test Suite\n");
    printf("=== Running Step 7: mb_ext ===\n");
    test_ext_pool_basic();
    test_ext_attach_and_free();
    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
