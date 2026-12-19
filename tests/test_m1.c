#include <stdio.h>
#include <string.h>

#include "mb_buf.h"
#include "mb_desc.h"
#include "mb_pool.h"

/*
 * MiniBuf Milestone 1 Test Suite
 * All printf output is strictly ASCII to avoid Windows PowerShell 5.1 mojibake.
 * Every pointer returned by TODO functions is NULL-guarded so unfinished stubs
 * fail cleanly without crashing.
 */

static int g_pass = 0;
static int g_fail = 0;

static void record_check(int cond, const char *expr, const char *file, int line)
{
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        printf("  [FAIL] %s:%d: %s\n", file, line, expr);
    }
}

#define CHECK(cond) record_check((cond) ? 1 : 0, #cond, __FILE__, __LINE__)

/* --- Error hook spy --- */
static uint32_t g_hook_calls = 0u;
static mb_err_t g_hook_last_err = MB_OK;

static void test_error_hook(mb_err_t code, const void *obj, const char *site)
{
    (void)obj;
    (void)site;
    g_hook_calls++;
    g_hook_last_err = code;
}

static void reset_error_hook(void)
{
    g_hook_calls = 0u;
    g_hook_last_err = MB_OK;
}

/* --- Shared fixture for Step 3 --- */
static uint8_t      g_p0_mem[4u * 64u];
static mb_blk_hdr_t g_p0_ctrl[4u];
static uint8_t      g_p1_mem[2u * 256u];
static mb_blk_hdr_t g_p1_ctrl[2u];
static mb_pool_rt_t g_rts[2u];
static mb_desc_t    g_descs[8u];

static const mb_pool_cfg_t g_pools[2u] = {
    { g_p0_mem, g_p0_ctrl,  64u, 4u, MB_POOL_ATTR_NORMAL, 0u },
    { g_p1_mem, g_p1_ctrl, 256u, 2u, MB_POOL_ATTR_DMA | MB_POOL_ATTR_CACHED, 1u }
};

static const uint16_t g_reserves[2u] = { 1u, 0u };

static mb_err_t init_fixture(void)
{
    mb_init_cfg_t cfg;
    reset_error_hook();
    memset(&cfg, 0, sizeof(cfg));
    cfg.pools         = g_pools;
    cfg.pool_rts      = g_rts;
    cfg.pool_reserves = g_reserves;
    cfg.npools        = 2u;
    cfg.desc_storage  = g_descs;
    cfg.desc_count    = 8u;
    cfg.on_error      = test_error_hook;
    return mb_init(&cfg);
}

/* ==========================================================================
 * Step 1: mb_pool tests
 * ========================================================================== */

static void test_pool_init_and_alloc_all(void)
{
    uint8_t mem[4u * 32u];
    mb_blk_hdr_t ctrl[4u];
    mb_pool_cfg_t cfg = { mem, ctrl, 32u, 4u, MB_POOL_ATTR_DMA | MB_POOL_ATTR_CACHED, 0u };
    mb_pool_rt_t rt;
    mb_blk_hdr_t *blks[4u] = { NULL, NULL, NULL, NULL };
    mb_blk_hdr_t *extra = NULL;
    uint16_t i;

    printf(" [Step 1] test_pool_init_and_alloc_all\n");
    CHECK(mb_pool_init(NULL, &rt, 0u) == MB_E_INVAL);
    CHECK(mb_pool_init(&cfg, &rt, 5u) == MB_E_INVAL);
    CHECK(mb_pool_init(&cfg, &rt, 0u) == MB_OK);
    CHECK(rt.free_cnt == 4u);
    CHECK(rt.min_free == 4u);
    CHECK(rt.free_head == 0u);
    CHECK((ctrl[0].bflags & MB_BF_FREE) != 0u);
    CHECK((ctrl[0].bflags & MB_BF_DMA) != 0u);
    CHECK((ctrl[0].bflags & MB_BF_CACHED) != 0u);

    for (i = 0u; i < 4u; i++) {
        CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &blks[i]) == MB_OK);
        if (blks[i] != NULL) {
            CHECK(blks[i]->ref_or_next == 1u);
            CHECK((blks[i]->bflags & MB_BF_FREE) == 0u);
            CHECK((blks[i]->bflags & MB_BF_DMA) != 0u);
            CHECK((blks[i]->bflags & MB_BF_CACHED) != 0u);
            CHECK(blks[i]->src_id == 0u);
        }
    }
    CHECK(rt.free_cnt == 0u);
    CHECK(rt.min_free == 0u);
    CHECK(rt.alloc_cnt == 4u);
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &extra) == MB_E_NOMEM);
    CHECK(extra == NULL);
    CHECK(rt.fail_cnt == 1u);
}

static void test_pool_free_and_reuse(void)
{
    uint8_t mem[3u * 32u];
    mb_blk_hdr_t ctrl[3u];
    mb_pool_cfg_t cfg = { mem, ctrl, 32u, 3u, MB_POOL_ATTR_DMA, 2u };
    mb_pool_rt_t rt;
    mb_blk_hdr_t *b0 = NULL;
    mb_blk_hdr_t *b1 = NULL;
    mb_blk_hdr_t *again = NULL;

    printf(" [Step 1] test_pool_free_and_reuse\n");
    CHECK(mb_pool_init(&cfg, &rt, 0u) == MB_OK);
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &b0) == MB_OK);
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &b1) == MB_OK);
    CHECK(rt.free_cnt == 1u);

    if (b0 != NULL) {
        b0->bflags |= MB_BF_DEV_OWNED;
        CHECK(mb_pool_free_blk(&cfg, &rt, b0) == MB_OK);
        CHECK((b0->bflags & MB_BF_FREE) != 0u);
        CHECK((b0->bflags & MB_BF_DEV_OWNED) == 0u);
        CHECK((b0->bflags & MB_BF_DMA) != 0u);
    }
    CHECK(rt.free_cnt == 2u);

    /* LIFO: freed b0 should be re-allocated first */
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &again) == MB_OK);
    CHECK(b0 != NULL && again == b0);
    CHECK(rt.free_cnt == 1u);
}

static void test_pool_double_free_and_invalid_ptr(void)
{
    uint8_t mem[2u * 16u];
    mb_blk_hdr_t ctrl[2u];
    mb_blk_hdr_t foreign;
    mb_pool_cfg_t cfg = { mem, ctrl, 16u, 2u, MB_POOL_ATTR_NORMAL, 0u };
    mb_pool_rt_t rt;
    mb_blk_hdr_t *b = NULL;
    mb_blk_hdr_t *unaligned = NULL;

    printf(" [Step 1] test_pool_double_free_and_invalid_ptr\n");
    memset(&foreign, 0, sizeof(foreign));
    CHECK(mb_pool_init(&cfg, &rt, 0u) == MB_OK);
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &b) == MB_OK);
    if (b != NULL) {
        CHECK(mb_pool_free_blk(&cfg, &rt, b) == MB_OK);
        CHECK(mb_pool_free_blk(&cfg, &rt, b) == MB_E_STATE);
    }
    CHECK(mb_pool_free_blk(&cfg, &rt, &foreign) == MB_E_INVAL);
    unaligned = (mb_blk_hdr_t *)(void *)((uint8_t *)&ctrl[0] + 1u);
    CHECK(mb_pool_free_blk(&cfg, &rt, unaligned) == MB_E_INVAL);
    CHECK(rt.free_cnt == 2u);
}

static void test_pool_reserve_watermark(void)
{
    uint8_t mem[3u * 32u];
    mb_blk_hdr_t ctrl[3u];
    mb_pool_cfg_t cfg = { mem, ctrl, 32u, 3u, MB_POOL_ATTR_NORMAL, 0u };
    mb_pool_rt_t rt;
    mb_blk_hdr_t *b0 = NULL;
    mb_blk_hdr_t *b1 = NULL;
    mb_blk_hdr_t *b2 = NULL;

    printf(" [Step 1] test_pool_reserve_watermark\n");
    CHECK(mb_pool_init(&cfg, &rt, 1u) == MB_OK);
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &b0) == MB_OK);
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &b1) == MB_OK);
    CHECK(rt.free_cnt == 1u);

    /* Normal alloc must respect reserve=1 */
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_NONE, &b2) == MB_E_NOMEM);
    CHECK(b2 == NULL);

    /* Critical alloc can dip into reserved block */
    CHECK(mb_pool_alloc_blk(&cfg, &rt, MB_ALLOC_PRIO_CRITICAL, &b2) == MB_OK);
    CHECK(b2 != NULL);
    CHECK(rt.free_cnt == 0u);
}

static void test_pool_addr_lookup(void)
{
    uint8_t mem[4u * 64u];
    mb_blk_hdr_t ctrl[4u];
    mb_pool_cfg_t cfg = { mem, ctrl, 64u, 4u, MB_POOL_ATTR_NORMAL, 0u };
    mb_pool_rt_t rt;
    uint8_t *base2 = NULL;

    printf(" [Step 1] test_pool_addr_lookup\n");
    CHECK(mb_pool_init(&cfg, &rt, 0u) == MB_OK);
    CHECK(mb_pool_blk_index(&cfg, &ctrl[2]) == 2u);
    CHECK(mb_pool_blk_index(&cfg, &ctrl[4]) == MB_FREE_END);

    base2 = mb_pool_blk_base(&cfg, &ctrl[2]);
    CHECK(base2 == mem + 2u * 64u);
    CHECK(mb_pool_hdr_from_addr(&cfg, mem + 2u * 64u + 17u) == &ctrl[2]);
    CHECK(mb_pool_hdr_from_addr(&cfg, mem + 4u * 64u) == NULL);
    CHECK(mb_pool_hdr_from_addr(&cfg, NULL) == NULL);
}

static void run_step1(void)
{
    printf("=== Running Step 1: mb_pool ===\n");
    test_pool_init_and_alloc_all();
    test_pool_free_and_reuse();
    test_pool_double_free_and_invalid_ptr();
    test_pool_reserve_watermark();
    test_pool_addr_lookup();
}

/* ==========================================================================
 * Step 2: mb_desc tests
 * ========================================================================== */

static void test_desc_init_pop_push(void)
{
    mb_desc_t storage[4u];
    mb_desc_pool_t dp;
    mb_desc_t *d[4u] = { NULL, NULL, NULL, NULL };
    uint16_t i;

    printf(" [Step 2] test_desc_init_pop_push\n");
    CHECK(mb_desc_pool_init(NULL, storage, 4u) == MB_E_INVAL);
    CHECK(mb_desc_pool_init(&dp, storage, 0u) == MB_E_INVAL);
    CHECK(mb_desc_pool_init(&dp, storage, 4u) == MB_OK);
    CHECK(dp.total == 4u);
    CHECK(dp.free_cnt == 4u);
    CHECK(dp.min_free == 4u);

    for (i = 0u; i < 4u; i++) {
        d[i] = mb_desc_pool_pop(&dp);
        CHECK(d[i] != NULL);
        if (d[i] != NULL) {
            CHECK(d[i]->state == MB_STATE_OWNED);
            CHECK(d[i]->next == NULL);
            CHECK(mb_desc_is_valid_ptr(&dp, d[i]));
        }
    }
    CHECK(dp.free_cnt == 0u);
    CHECK(dp.min_free == 0u);
    CHECK(mb_desc_pool_pop(&dp) == NULL);

    for (i = 0u; i < 4u; i++) {
        if (d[i] != NULL) {
            CHECK(mb_desc_pool_push(&dp, d[i]) == MB_OK);
            CHECK(d[i]->state == MB_STATE_FREE);
        }
    }
    CHECK(dp.free_cnt == 4u);
}

static void test_desc_double_free_and_wild_ptr(void)
{
    mb_desc_t storage[2u];
    mb_desc_t foreign;
    mb_desc_pool_t dp;
    mb_desc_t *d = NULL;
    mb_desc_t *unaligned = NULL;

    printf(" [Step 2] test_desc_double_free_and_wild_ptr\n");
    memset(&foreign, 0, sizeof(foreign));
    CHECK(mb_desc_pool_init(&dp, storage, 2u) == MB_OK);

    d = mb_desc_pool_pop(&dp);
    CHECK(d != NULL);
    if (d != NULL) {
        CHECK(mb_desc_pool_push(&dp, d) == MB_OK);
        CHECK(mb_desc_pool_push(&dp, d) == MB_E_STATE);
    }

    CHECK(!mb_desc_is_valid_ptr(&dp, &foreign));
    CHECK(mb_desc_pool_push(&dp, &foreign) == MB_E_INVAL);

    unaligned = (mb_desc_t *)(void *)((uint8_t *)&storage[0] + 1u);
    CHECK(!mb_desc_is_valid_ptr(&dp, unaligned));
    CHECK(mb_desc_pool_push(&dp, unaligned) == MB_E_INVAL);
    CHECK(dp.free_cnt == 2u);
}

static void run_step2(void)
{
    printf("=== Running Step 2: mb_desc ===\n");
    test_desc_init_pop_push();
    test_desc_double_free_and_wild_ptr();
}

/* ==========================================================================
 * Step 3: mb_buf tests
 * ========================================================================== */

static void test_buf_class_selection_and_fallback(void)
{
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    mb_desc_t *c = NULL;
    mb_desc_t *d = NULL;
    mb_desc_t *dma_buf = NULL;
    mb_desc_t *big = NULL;

    printf(" [Step 3] test_buf_class_selection_and_fallback\n");
    CHECK(init_fixture() == MB_OK);

    /* Normal pool0 has count=4, reserve=1 => 3 normal allocs allowed */
    CHECK(mb_alloc(32u, 16u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(32u, 16u, MB_ALLOC_NONE, &b) == MB_OK);
    CHECK(mb_alloc(32u, 16u, MB_ALLOC_NONE, &c) == MB_OK);
    if (a != NULL && a->blk != NULL) {
        CHECK(a->blk->src_id == 0u);
    }

    /* 4th normal alloc blocked by reserve=1 without FALLBACK_UP */
    CHECK(mb_alloc(32u, 16u, MB_ALLOC_NONE, &d) == MB_E_NOMEM);

    /* With FALLBACK_UP, escalates to pool1 */
    CHECK(mb_alloc(32u, 16u, MB_ALLOC_FALLBACK_UP, &d) == MB_OK);
    if (d != NULL && d->blk != NULL) {
        CHECK(d->blk->src_id == 1u);
    }

    /* DMA alloc skips pool0 (NORMAL) and picks pool1 (DMA) */
    CHECK(mb_alloc(16u, 8u, MB_ALLOC_DMA, &dma_buf) == MB_OK);
    if (dma_buf != NULL && dma_buf->blk != NULL) {
        CHECK(dma_buf->blk->src_id == 1u);
    }

    /* Too big for any pool */
    CHECK(mb_alloc(500u, 0u, MB_ALLOC_NONE, &big) == MB_E_NOMEM);
    /* u16 overflow check */
    CHECK(mb_alloc(60000u, 10000u, MB_ALLOC_NONE, &big) == MB_E_OVERFLOW);

    mb_free(a);
    mb_free(b);
    mb_free(c);
    mb_free(d);
    mb_free(dma_buf);
    if (mb_core_get()->pool_rts != NULL) {
        CHECK(mb_core_get()->pool_rts[0].free_cnt == 4u);
        CHECK(mb_core_get()->pool_rts[1].free_cnt == 2u);
    }
    CHECK(mb_core_get()->desc_pool.free_cnt == 8u);
}

static void test_buf_view_ops_and_bounds(void)
{
    mb_desc_t *buf = NULL;
    uint8_t *p = NULL;
    uint8_t *tail = NULL;

    printf(" [Step 3] test_buf_view_ops_and_bounds\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(0u, 10u, MB_ALLOC_NONE, &buf) == MB_OK);
    if (buf != NULL) {
        CHECK(mb_reserve(buf, 10u) == MB_OK);
        CHECK(mb_headroom(buf) == 20u);
        CHECK(mb_tailroom(buf) == 44u);

        CHECK(mb_put(buf, 5u, &tail) == MB_OK);
        if (tail != NULL) {
            memcpy(tail, "WORLD", 5u);
        }
        CHECK(mb_len(buf) == 5u);
        CHECK(mb_tot_len(buf) == 5u);
        CHECK(mb_reserve(buf, 2u) == MB_E_STATE);

        CHECK(mb_push(buf, 6u, &p) == MB_OK);
        if (p != NULL) {
            memcpy(p, "HELLO ", 6u);
        }
        CHECK(mb_len(buf) == 11u);
        CHECK(mb_tot_len(buf) == 11u);
        CHECK(mb_headroom(buf) == 14u);
        if (mb_data(buf) != NULL) {
            CHECK(memcmp(mb_data(buf), "HELLO WORLD", 11u) == 0);
        }

        CHECK(mb_push(buf, 15u, &p) == MB_E_NOROOM);
        CHECK(mb_put(buf, 40u, &tail) == MB_E_NOROOM);

        CHECK(mb_pull(buf, 6u) == MB_OK);
        CHECK(mb_len(buf) == 5u);
        if (mb_data(buf) != NULL) {
            CHECK(memcmp(mb_data(buf), "WORLD", 5u) == 0);
        }
        CHECK(mb_pull(buf, 6u) == MB_E_RANGE);

        CHECK(mb_trim(buf, 3u) == MB_OK);
        CHECK(mb_len(buf) == 3u);
        CHECK(mb_tot_len(buf) == 3u);
        CHECK(mb_trim(buf, 4u) == MB_E_RANGE);
        mb_free(buf);
    }
}

static void test_buf_writable_and_shared_protection(void)
{
    mb_desc_t *buf = NULL;
    uint8_t *p = NULL;

    printf(" [Step 3] test_buf_writable_and_shared_protection\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(16u, 16u, MB_ALLOC_NONE, &buf) == MB_OK);
    if (buf != NULL && buf->blk != NULL) {
        CHECK(mb_is_writable(buf));
        CHECK(mb_headroom(buf) == 16u);
        CHECK(mb_tailroom(buf) == 32u);

        /* Simulate shared block: ref=2 */
        buf->blk->ref_or_next = 2u;
        CHECK(!mb_is_writable(buf));
        CHECK(mb_headroom(buf) == 0u);
        CHECK(mb_tailroom(buf) == 0u);
        CHECK(mb_push(buf, 4u, &p) == MB_E_SHARED);
        CHECK(mb_put(buf, 4u, &p) == MB_E_SHARED);
        /* Shrinking view is still allowed on shared block */
        CHECK(mb_pull(buf, 4u) == MB_OK);
        CHECK(mb_trim(buf, 8u) == MB_OK);
        buf->blk->ref_or_next = 1u;

        /* VIEW_RO */
        buf->flags |= MB_DF_VIEW_RO;
        CHECK(mb_push(buf, 4u, &p) == MB_E_RO);
        buf->flags &= (uint8_t)~MB_DF_VIEW_RO;

        /* Block RO */
        buf->blk->bflags |= MB_BF_RO;
        CHECK(mb_push(buf, 4u, &p) == MB_E_RO);
        buf->blk->bflags &= (uint8_t)~MB_BF_RO;

        /* DEV_OWNED */
        buf->blk->bflags |= MB_BF_DEV_OWNED;
        CHECK(mb_push(buf, 4u, &p) == MB_E_BUSY);
        buf->blk->bflags &= (uint8_t)~MB_BF_DEV_OWNED;

        CHECK(mb_is_writable(buf));
        mb_free(buf);
    }
}

static void test_buf_free_safety(void)
{
    mb_desc_t *buf = NULL;

    printf(" [Step 3] test_buf_free_safety\n");
    CHECK(init_fixture() == MB_OK);

    /* NULL free is a no-op */
    mb_free(NULL);
    CHECK(g_hook_calls == 0u);

    CHECK(mb_alloc(16u, 0u, MB_ALLOC_NONE, &buf) == MB_OK);
    if (buf != NULL) {
        /* Reject non-HEAD free */
        buf->flags &= (uint8_t)~MB_DF_HEAD;
        mb_free(buf);
        CHECK(g_hook_calls == 1u);
        CHECK(g_hook_last_err == MB_E_STATE);

        /* Restore HEAD and free properly */
        buf->flags |= MB_DF_HEAD;
        mb_free(buf);
        CHECK(g_hook_calls == 1u);

        /* Double-free must trigger error hook */
        mb_free(buf);
        CHECK(g_hook_calls == 2u);
        CHECK(g_hook_last_err == MB_E_STATE);
    }
    if (mb_core_get()->pool_rts != NULL) {
        CHECK(mb_core_get()->pool_rts[0].free_cnt == 4u);
    }
    CHECK(mb_core_get()->desc_pool.free_cnt == 8u);
}

static void test_buf_packet_pipeline_demo(void)
{
    const char *msg = "Hello MiniBuf!";
    const uint16_t msg_len = 14u;
    const uint16_t hdr_udp = 8u;
    const uint16_t hdr_ip  = 20u;
    const uint16_t hdr_eth = 14u;
    const uint16_t total_hdr = (uint16_t)(hdr_udp + hdr_ip + hdr_eth); /* 42 B */
    mb_desc_t *pkt = NULL;
    uint8_t *payload_ptr = NULL;
    uint8_t *hptr = NULL;

    printf(" [Step 3] test_buf_packet_pipeline_demo\n");
    CHECK(init_fixture() == MB_OK);

    /* App allocates buffer with 42B headroom (fits in pool0: 14+42=56 <= 64) */
    CHECK(mb_alloc(msg_len, total_hdr, MB_ALLOC_NONE, &pkt) == MB_OK);
    if (pkt != NULL) {
        payload_ptr = mb_data(pkt);
        CHECK(payload_ptr != NULL);
        if (payload_ptr != NULL) {
            memcpy(payload_ptr, msg, msg_len);
        }

        /* TX: push UDP, IP, Ethernet headers without moving payload */
        CHECK(mb_push(pkt, hdr_udp, &hptr) == MB_OK);
        if (hptr != NULL) { memset(hptr, 0x11, hdr_udp); }
        CHECK(mb_push(pkt, hdr_ip, &hptr) == MB_OK);
        if (hptr != NULL) { memset(hptr, 0x22, hdr_ip); }
        CHECK(mb_push(pkt, hdr_eth, &hptr) == MB_OK);
        if (hptr != NULL) { memset(hptr, 0x33, hdr_eth); }

        CHECK(mb_tot_len(pkt) == (uint16_t)(msg_len + total_hdr));
        CHECK(mb_headroom(pkt) == 0u);
        printf("    TX frame: off=%u len=%u tot=%u\n",
               (unsigned)pkt->off, (unsigned)pkt->len, (unsigned)pkt->tot_len);

        /* RX: pull Ethernet, IP, UDP headers */
        CHECK(mb_pull(pkt, hdr_eth) == MB_OK);
        CHECK(mb_pull(pkt, hdr_ip) == MB_OK);
        CHECK(mb_pull(pkt, hdr_udp) == MB_OK);

        /* Payload pointer and content must be identical (0 copies!) */
        CHECK(mb_data(pkt) == payload_ptr);
        CHECK(mb_len(pkt) == msg_len);
        if (mb_data(pkt) != NULL) {
            CHECK(memcmp(mb_data(pkt), msg, msg_len) == 0);
        }
        printf("    RX payload: off=%u len=%u ptr_same=%s\n",
               (unsigned)pkt->off, (unsigned)pkt->len,
               (mb_data(pkt) == payload_ptr) ? "YES" : "NO");

        mb_free(pkt);
    }

    if (mb_core_get()->pool_rts != NULL) {
        CHECK(mb_core_get()->pool_rts[0].free_cnt == 4u);
        CHECK(mb_core_get()->pool_rts[1].free_cnt == 2u);
    }
    CHECK(mb_core_get()->desc_pool.free_cnt == 8u);
}

static void run_step3(void)
{
    printf("=== Running Step 3: mb_buf ===\n");
    test_buf_class_selection_and_fallback();
    test_buf_view_ops_and_bounds();
    test_buf_writable_and_shared_protection();
    test_buf_free_safety();
    test_buf_packet_pipeline_demo();
}

int main(int argc, char **argv)
{
    const char *step = (argc > 1) ? argv[1] : "";

    printf("MiniBuf M1 Test Suite (sizeof(blk_hdr)=%u, sizeof(desc)=%u)\n",
           (unsigned)sizeof(mb_blk_hdr_t), (unsigned)sizeof(mb_desc_t));

    if (step[0] == '\0') {
        run_step1();
        run_step2();
        run_step3();
    } else if (strcmp(step, "1") == 0) {
        run_step1();
    } else if (strcmp(step, "2") == 0) {
        run_step2();
    } else if (strcmp(step, "3") == 0) {
        run_step3();
    } else {
        printf("Usage: test_m1 [1|2|3]\n");
        return 2;
    }

    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
