#include <stdio.h>
#include <string.h>

#include "mb_access.h"
#include "mb_buf.h"
#include "mb_chain.h"
#include "mb_share.h"
#include "mb_diag.h"

/*
 * MiniBuf Phase 2 Step 1 (mb_chain) Test Suite
 * All printf output is strictly ASCII to avoid Windows PowerShell 5.1 mojibake.
 * Every pointer returned by TODO functions is NULL-guarded so unfinished stubs
 * fail cleanly without crashing.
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

/* --- Fixture: small multi-tier pools so chaining & rollback are easy to test --- */
static uint8_t      g_p0_mem[4u * 32u];
static mb_blk_hdr_t g_p0_ctrl[4u];
static uint8_t      g_p1_mem[3u * 64u];
static mb_blk_hdr_t g_p1_ctrl[3u];
static mb_pool_rt_t g_rts[2u];
static mb_desc_t    g_descs[12u];

static const mb_pool_cfg_t g_pools[2u] = {
    { g_p0_mem, g_p0_ctrl, 32u, 4u, MB_POOL_ATTR_NORMAL, 0u },
    { g_p1_mem, g_p1_ctrl, 64u, 3u, MB_POOL_ATTR_NORMAL, 1u }
};

static mb_err_t init_fixture(void) {
    mb_init_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pools        = g_pools;
    cfg.pool_rts     = g_rts;
    cfg.pool_reserves = NULL;
    cfg.npools       = 2u;
    cfg.desc_storage = g_descs;
    cfg.desc_count   = 12u;
    cfg.on_error     = NULL;
    return mb_init(&cfg);
}

static void check_all_freed(void) {
    const mb_core_t *c = mb_core_get();
    CHECK(c->pool_rts[0].free_cnt == 4u);
    CHECK(c->pool_rts[1].free_cnt == 3u);
    CHECK(c->desc_pool.free_cnt == 12u);
}

static void check_chain_invariants(const mb_desc_t *head) {
    const mb_desc_t *seg;
    uint32_t sum = 0u;
    if (head == NULL)
        return;
    CHECK((head->flags & MB_DF_HEAD) != 0u);
    for (seg = head; seg != NULL; seg = seg->next) {
        if (seg != head)
            CHECK((seg->flags & MB_DF_HEAD) == 0u);
        sum += seg->len;
    }
    CHECK(sum == (uint32_t)head->tot_len);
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

static uint16_t read_chain_all(const mb_desc_t *head, uint8_t *dst, uint16_t dst_cap) {
    const mb_desc_t *seg;
    uint16_t pos = 0u;
    for (seg = head; seg != NULL; seg = seg->next) {
        const uint8_t *p = mb_data(seg);
        if ((p == NULL) || ((uint32_t)pos + seg->len > dst_cap))
            return pos;
        memcpy(dst + pos, p, seg->len);
        pos = (uint16_t)(pos + seg->len);
    }
    return pos;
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
 * Step 4 tests: mb_chain
 * ========================================================================== */

static void test_chain_alloc_and_rollback(void) {
    mb_desc_t *pkt = NULL;
    mb_desc_t *fail_pkt = NULL;

    printf(" [Step 4] test_chain_alloc_and_rollback\n");
    CHECK(init_fixture() == MB_OK);

    /* 150B + 10B headroom = 160B > max single blk 64B => needs multi-seg chain */
    CHECK(mb_alloc_chain(150u, 10u, MB_ALLOC_NONE, &pkt) == MB_OK);
    if (pkt != NULL) {
        CHECK(pkt->tot_len == 150u);
        CHECK(pkt->off == 10u);
        CHECK(mb_seg_count(pkt) >= 3u);
        check_chain_invariants(pkt);
        if (pkt->next != NULL)
            CHECK(pkt->next->off == 0u);
        mb_free(pkt);
    }
    check_all_freed();

    /* Total capacity is 4*32 + 3*64 = 320B; asking 400B must fail & rollback cleanly */
    CHECK(mb_alloc_chain(400u, 0u, MB_ALLOC_NONE, &fail_pkt) == MB_E_NOMEM);
    CHECK(fail_pkt == NULL);
    check_all_freed();
}

static void test_chain_traverse(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    mb_desc_t *c = NULL;

    printf(" [Step 4] test_chain_traverse\n");
    CHECK(init_fixture() == MB_OK);
    CHECK(mb_seg_first(NULL) == NULL);
    CHECK(mb_seg_next(NULL) == NULL);
    CHECK(mb_seg_count(NULL) == 0u);

    CHECK(mb_alloc(20u, 0u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(20u, 0u, MB_ALLOC_NONE, &b) == MB_OK);
    CHECK(mb_alloc(20u, 0u, MB_ALLOC_NONE, &c) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    CHECK(mb_cat(a, c) == MB_OK);

    CHECK(mb_seg_first(a) == a);
    CHECK(mb_seg_next(a) == b);
    CHECK(mb_seg_next(b) == c);
    CHECK(mb_seg_next(c) == NULL);
    CHECK(mb_seg_count(a) == 3u);

    mb_free(a);
    check_all_freed();
}

static void test_chain_cat(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    uint8_t flat[64];

    printf(" [Step 4] test_chain_cat\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(16u, 0u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(24u, 0u, MB_ALLOC_NONE, &b) == MB_OK);
    if (a != NULL && b != NULL) {
        fill_chain_seq(a, 0x10u);
        fill_chain_seq(b, 0x20u);

        /* Reject self-concatenation */
        CHECK(mb_cat(a, a) == MB_E_INVAL);

        CHECK(mb_cat(a, b) == MB_OK);
        CHECK((b->flags & MB_DF_HEAD) == 0u);
        CHECK(a->tot_len == 40u);
        check_chain_invariants(a);
        CHECK(read_chain_all(a, flat, sizeof(flat)) == 40u);
        CHECK(check_seq(flat, 16u, 0x10u));
        CHECK(check_seq(flat + 16u, 24u, 0x20u));
        mb_free(a);
    }
    check_all_freed();
}

static void test_chain_split_boundary(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    mb_desc_t *tail = NULL;

    printf(" [Step 4] test_chain_split_boundary\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(20u, 0u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(25u, 0u, MB_ALLOC_NONE, &b) == MB_OK);
    if (a != NULL && b != NULL) {
        CHECK(mb_cat(a, b) == MB_OK);
        CHECK(mb_split(a, 0u, &tail) == MB_E_RANGE);
        CHECK(mb_split(a, 45u, &tail) == MB_E_RANGE);

        CHECK(mb_split(a, 20u, &tail) == MB_OK);
        CHECK(tail == b);
        CHECK(a->tot_len == 20u);
        if (tail != NULL) {
            CHECK(tail->tot_len == 25u);
            check_chain_invariants(a);
            check_chain_invariants(tail);
            CHECK(mb_is_writable(a));
            CHECK(mb_is_writable(tail));
            mb_free(tail);
        }
        mb_free(a);
    }
    check_all_freed();
}

static void test_chain_split_midblock(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *tail = NULL;
    uint8_t flat[64];
    uint8_t *p = NULL;

    printf(" [Step 4] test_chain_split_midblock\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(30u, 0u, MB_ALLOC_NONE, &a) == MB_OK);
    if (a != NULL) {
        fill_chain_seq(a, 0x30u);
        CHECK(mb_split(a, 12u, &tail) == MB_OK);
        if (tail != NULL && a->blk != NULL) {
            CHECK(a->tot_len == 12u);
            CHECK(tail->tot_len == 18u);
            CHECK(tail->blk == a->blk);
            CHECK(a->blk->ref_or_next == 2u);
            /* Both views must be read-only while sharing the block */
            CHECK(!mb_is_writable(a));
            CHECK(!mb_is_writable(tail));
            CHECK(mb_put(a, 2u, &p) == MB_E_SHARED);
            CHECK(mb_push(tail, 2u, &p) == MB_E_SHARED);

            CHECK(read_chain_all(a, flat, sizeof(flat)) == 12u);
            CHECK(check_seq(flat, 12u, 0x30u));
            CHECK(read_chain_all(tail, flat, sizeof(flat)) == 18u);
            CHECK(check_seq(flat, 18u, (uint8_t)(0x30u + 12u)));

            /* Freeing head restores exclusivity on tail */
            mb_free(a);
            a = NULL;
            CHECK(tail->blk->ref_or_next == 1u);
            CHECK(mb_is_writable(tail));
            mb_free(tail);
        }
        if (a != NULL)
            mb_free(a);
    }
    check_all_freed();
}

static void test_chain_prepend(void) {
    mb_desc_t *pkt = NULL;
    uint8_t *orig_payload = NULL;
    uint8_t *hdr = NULL;
    uint8_t flat[64];

    printf(" [Step 4] test_chain_prepend\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(16u, 0u, MB_ALLOC_NONE, &pkt) == MB_OK);
    if (pkt != NULL) {
        mb_desc_t *old_head = pkt;
        orig_payload = mb_data(pkt);
        fill_chain_seq(pkt, 0x50u);

        CHECK(mb_prepend(&pkt, 14u, MB_ALLOC_NONE, &hdr) == MB_OK);
        if (pkt != old_head && hdr != NULL) {
            memset(hdr, 0xAA, 14u);
            CHECK((old_head->flags & MB_DF_HEAD) == 0u);
            CHECK(pkt->tot_len == 30u);
            CHECK(mb_seg_count(pkt) == 2u);
            /* Original payload must NOT have moved */
            CHECK(mb_data(old_head) == orig_payload);
            /* New header placed near end of block so future push still works */
            CHECK(mb_headroom(pkt) == (uint16_t)(mb_blk_cap(pkt->blk) - 14u));
            check_chain_invariants(pkt);
            CHECK(read_chain_all(pkt, flat, sizeof(flat)) == 30u);
            CHECK(check_seq(flat + 14u, 16u, 0x50u));
        }

        /* Exhaust remaining 32B pool blocks: MB_ALLOC_NONE fails, FALLBACK_UP escalates to 64B */
        {
            mb_desc_t *h0 = NULL, *h1 = NULL;
            CHECK(mb_alloc(16u, 0u, MB_ALLOC_NONE, &h0) == MB_OK);
            CHECK(mb_alloc(16u, 0u, MB_ALLOC_NONE, &h1) == MB_OK);
            CHECK(g_rts[0].free_cnt == 0u);
            CHECK(mb_prepend(&pkt, 8u, MB_ALLOC_NONE, &hdr) == MB_E_NOMEM);
            CHECK(hdr == NULL && mb_seg_count(pkt) == 2u);
            CHECK(mb_prepend(&pkt, 8u, MB_ALLOC_FALLBACK_UP, &hdr) == MB_OK);
            CHECK(hdr != NULL && mb_seg_count(pkt) == 3u && pkt->blk->src_id == 1u);
            mb_free(h0);
            mb_free(h1);
        }
        mb_free(pkt);
    }
    check_all_freed();
}

static void test_trim_single_segment_only(void) {
    static const uint16_t lengths[] = { 12u, 6u, 0u, 8u, 16u, 17u };
    mb_desc_t *head = NULL, *tail = NULL, *ro = NULL;
    uint8_t *first, *second;
    size_t i;

    printf(" [Step 4] test_trim_single_segment_only\n");
    CHECK(init_fixture() == MB_OK);
    /* The first 8 bytes end exactly at the block boundary (24 + 8 = 32). */
    CHECK(mb_alloc(8u, 24u, MB_ALLOC_NONE, &head) == MB_OK);
    CHECK(mb_alloc(8u, 2u, MB_ALLOC_NONE, &tail) == MB_OK);
    CHECK(mb_cat(head, tail) == MB_OK);
    if (head == NULL || tail == NULL)
        return;
    fill_chain_seq(head, 0x40u);
    first = mb_data(head);
    second = mb_data(tail);
    CHECK(mb_trim(NULL, 0u) == MB_E_INVAL);
    CHECK(mb_trim(tail, 0u) == MB_E_INVAL);
    for (i = 0u; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        CHECK(mb_trim(head, lengths[i]) == MB_E_INVAL);
        CHECK(head->next == tail && tail->next == NULL);
        CHECK(head->off == 24u && head->len == 8u && head->tot_len == 16u);
        CHECK(tail->off == 2u && tail->len == 8u && tail->tot_len == 0u);
        CHECK(mb_data(head) == first && mb_data(tail) == second);
        CHECK(mb_ref_count(head) == 1u && mb_ref_count(tail) == 1u);
        CHECK(check_seq(first, 8u, 0x40u) && check_seq(second, 8u, 0x48u));
        CHECK(mb_check(NULL) == MB_OK);
    }
    mb_free(head);
    check_all_freed();

    /* A shared, read-only single-segment view may still shrink independently. */
    CHECK(mb_alloc(8u, 4u, MB_ALLOC_NONE, &head) == MB_OK);
    fill_chain_seq(head, 0x20u);
    CHECK(mb_clone(head, MB_DF_VIEW_RO, &ro) == MB_OK);
    if (ro != NULL) {
        CHECK(mb_trim(ro, 8u) == MB_OK);
        CHECK(mb_trim(ro, 9u) == MB_E_RANGE);
        CHECK(ro->len == 8u && ro->tot_len == 8u);
        CHECK(mb_trim(ro, 0u) == MB_OK);
        CHECK(ro->len == 0u && ro->tot_len == 0u && ro->off == 4u);
        CHECK(ro->blk == head->blk && mb_ref_count(head) == 2u);
        CHECK(head->len == 8u && head->tot_len == 8u && check_seq(mb_data(head), 8u, 0x20u));
        CHECK(mb_check(NULL) == MB_OK);
        mb_free(ro);
    }
    mb_free(head);
    check_all_freed();
}

static void test_chain_append(void) {
    mb_desc_t *head = NULL;
    mb_desc_t *seg1 = NULL;
    mb_desc_t *seg2 = NULL;
    uint8_t *tail_ptr = NULL;
    uint8_t out[18];
    uint8_t sentinel = 0xEEu;
    mb_desc_t *held[6];
    int i;

    printf(" [Step 4] test_chain_append\n");
    CHECK(init_fixture() == MB_OK);

    /* Error & no-op checks */
    tail_ptr = &sentinel;
    CHECK(mb_append(NULL, 4u, MB_ALLOC_NONE, &tail_ptr) == MB_E_INVAL);
    CHECK(tail_ptr == NULL);

    CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &head) == MB_OK);
    CHECK(head != NULL);
    if (head == NULL)
        return;
    CHECK(mb_tailroom(head) == 24u); /* Plenty of tailroom, yet mb_append must link a new block */
    memset(mb_data(head), 0x11, 8u);

    tail_ptr = &sentinel;
    CHECK(mb_append(head, 0u, MB_ALLOC_NONE, &tail_ptr) == MB_OK);
    CHECK(tail_ptr == NULL && mb_seg_count(head) == 1u && mb_tot_len(head) == 8u);

    CHECK(mb_append(head, 65530u, MB_ALLOC_NONE, &tail_ptr) == MB_E_OVERFLOW);
    CHECK(mb_seg_count(head) == 1u && mb_tot_len(head) == 8u);

    /* First append: must allocate a new block instead of consuming tailroom */
    CHECK(mb_append(head, 4u, MB_ALLOC_NONE, &tail_ptr) == MB_OK);
    seg1 = mb_seg_next(head);
    CHECK(seg1 != NULL && tail_ptr == mb_data(seg1));
    CHECK(mb_seg_count(head) == 2u && mb_tot_len(head) == 12u);
    CHECK((seg1->flags & MB_DF_HEAD) == 0u && seg1->tot_len == 0u && seg1->off == 0u && seg1->len == 4u);
    if (tail_ptr != NULL) {
        tail_ptr[0] = 0x70u; tail_ptr[1] = 0xB5u; tail_ptr[2] = 0x8Fu; tail_ptr[3] = 0x8Fu;
    }
    CHECK(mb_append(seg1, 4u, MB_ALLOC_NONE, &tail_ptr) == MB_E_INVAL); /* Non-HEAD rejected */
    CHECK(tail_ptr == NULL);

    /* Second append on multi-segment chain */
    CHECK(mb_append(head, 6u, MB_ALLOC_NONE, &tail_ptr) == MB_OK);
    seg2 = mb_seg_next(seg1);
    CHECK(seg2 != NULL && tail_ptr == mb_data(seg2));
    CHECK(mb_seg_count(head) == 3u && mb_tot_len(head) == 18u);
    if (tail_ptr != NULL)
        memset(tail_ptr, 0x22, 6u);

    CHECK(mb_copy_out(head, 0u, sizeof(out), out) == sizeof(out));
    CHECK(out[0] == 0x11 && out[7] == 0x11 && out[8] == 0x70u && out[11] == 0x8Fu && out[12] == 0x22 && out[17] == 0x22);
    CHECK(mb_check(NULL) == MB_OK);

    /* Exhaust 32B pool: MB_ALLOC_NONE fails, MB_ALLOC_FALLBACK_UP escalates to 64B */
    {
        mb_desc_t *h0 = NULL;
        CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &h0) == MB_OK);
        CHECK(g_rts[0].free_cnt == 0u);
        CHECK(mb_append(head, 4u, MB_ALLOC_NONE, &tail_ptr) == MB_E_NOMEM);
        CHECK(tail_ptr == NULL && mb_seg_count(head) == 3u && mb_tot_len(head) == 18u);
        CHECK(mb_append(head, 4u, MB_ALLOC_FALLBACK_UP, &tail_ptr) == MB_OK);
        CHECK(tail_ptr != NULL && mb_seg_count(head) == 4u && mb_tot_len(head) == 22u);
        CHECK(mb_seg_next(seg2) != NULL && mb_seg_next(seg2)->blk->src_id == 1u);
        mb_free(h0);
    }

    /* Exhaust remaining blocks -> OOM leaves original chain untouched */
    memset(held, 0, sizeof(held));
    for (i = 0; i < 6; i++)
        (void)mb_alloc(32u, 0u, MB_ALLOC_FALLBACK_UP, &held[i]);
    CHECK(mb_append(head, 4u, MB_ALLOC_FALLBACK_UP, &tail_ptr) == MB_E_NOMEM);
    CHECK(tail_ptr == NULL && mb_seg_count(head) == 4u && mb_tot_len(head) == 22u);
    for (i = 0; i < 6; i++)
        mb_free(held[i]);

    mb_free(head);
    check_all_freed();

    /* DMA inheritance check with a small mixed-attribute pool fixture */
    {
        static uint8_t      d_p0_mem[2u * 32u];
        static mb_blk_hdr_t d_p0_ctrl[2u];
        static uint8_t      d_p1_mem[2u * 64u];
        static mb_blk_hdr_t d_p1_ctrl[2u];
        static mb_pool_rt_t d_rts[2u];
        static mb_desc_t    d_descs[6u];
        static const mb_pool_cfg_t d_pools[2u] = {
            { d_p0_mem, d_p0_ctrl, 32u, 2u, MB_POOL_ATTR_NORMAL, 0u },
            { d_p1_mem, d_p1_ctrl, 64u, 2u, MB_POOL_ATTR_DMA,    1u }
        };
        mb_init_cfg_t dcfg;
        mb_desc_t *dpkt = NULL;
        memset(&dcfg, 0, sizeof(dcfg));
        dcfg.pools        = d_pools;
        dcfg.pool_rts     = d_rts;
        dcfg.npools       = 2u;
        dcfg.desc_storage = d_descs;
        dcfg.desc_count   = 6u;
        CHECK(mb_init(&dcfg) == MB_OK);
        CHECK(mb_alloc(8u, 0u, MB_ALLOC_DMA, &dpkt) == MB_OK);
        CHECK(dpkt != NULL && (dpkt->blk->bflags & MB_BF_DMA) != 0u);
        CHECK(mb_append(dpkt, 4u, MB_ALLOC_NONE, &tail_ptr) == MB_OK);
        CHECK(mb_seg_next(dpkt) != NULL && (mb_seg_next(dpkt)->blk->bflags & MB_BF_DMA) != 0u);
        CHECK(mb_check(NULL) == MB_OK);
        mb_free(dpkt);
        CHECK(d_rts[0].free_cnt == 2u && d_rts[1].free_cnt == 2u);
    }
}

static void test_put_multichain_and_reserve(void) {
    mb_desc_t *head = NULL;
    mb_desc_t *tail = NULL;
    mb_desc_t *ro_head = NULL;
    mb_desc_t *shared_tail = NULL;
    uint8_t *p = NULL;
    uint8_t flat[32];

    printf(" [Step 4] test_put_multichain_and_reserve\n");
    CHECK(init_fixture() == MB_OK);

    /* Multi-segment mb_put expands the LAST segment's tailroom even if head is read-only */
    CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &head) == MB_OK);
    CHECK(mb_alloc(6u, 2u, MB_ALLOC_NONE, &tail) == MB_OK);
    fill_chain_seq(head, 0x10u);
    fill_chain_seq(tail, 0x20u);
    CHECK(mb_clone(head, MB_DF_VIEW_RO, &ro_head) == MB_OK);
    CHECK(mb_cat(ro_head, tail) == MB_OK); /* ro_head (VIEW_RO, ref=2) -> tail (writable, tailroom=24) */
    if (ro_head == NULL || tail == NULL)
        return;

    CHECK(mb_put(ro_head, 4u, &p) == MB_OK);
    CHECK(p != NULL && ro_head->len == 8u && tail->len == 10u && ro_head->tot_len == 18u);
    if (p != NULL) {
        p[0] = 0xA1u; p[1] = 0xA2u; p[2] = 0xA3u; p[3] = 0xA4u;
    }
    CHECK(mb_copy_out(ro_head, 0u, 18u, flat) == 18u);
    CHECK(check_seq(flat, 8u, 0x10u) && check_seq(flat + 8u, 6u, 0x20u));
    CHECK(flat[14] == 0xA1u && flat[17] == 0xA4u);

    /* Tailroom exhausted on last segment -> MB_E_NOROOM */
    CHECK(mb_put(ro_head, 21u, &p) == MB_E_NOROOM);
    CHECK(p == NULL && tail->len == 10u && ro_head->tot_len == 18u);

    /* Shared last segment -> MB_E_SHARED */
    CHECK(mb_slice(ro_head, 10u, 4u, 0u, &shared_tail) == MB_OK);
    CHECK(mb_put(ro_head, 1u, &p) == MB_E_SHARED);
    CHECK(p == NULL && tail->len == 10u && ro_head->tot_len == 18u);
    CHECK(mb_check(NULL) == MB_OK);

    mb_free(shared_tail);
    mb_free(ro_head);
    mb_free(head);
    check_all_freed();

    /* mb_reserve rejects multi-segment empty chains */
    CHECK(mb_alloc(0u, 0u, MB_ALLOC_NONE, &head) == MB_OK);
    CHECK(mb_alloc(0u, 0u, MB_ALLOC_NONE, &tail) == MB_OK);
    CHECK(mb_cat(head, tail) == MB_OK);
    CHECK(mb_reserve(head, 4u) == MB_E_INVAL);
    mb_free(head);
    check_all_freed();
}

int main(void) {
    printf("MiniBuf M2 Step 1 (mb_chain) Test Suite\n");
    printf("=== Running Step 4: mb_chain ===\n");
    test_chain_alloc_and_rollback();
    test_chain_traverse();
    test_chain_cat();
    test_chain_split_boundary();
    test_chain_split_midblock();
    test_chain_prepend();
    test_chain_append();
    test_put_multichain_and_reserve();
    test_trim_single_segment_only();
    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
