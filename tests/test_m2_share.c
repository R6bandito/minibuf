#include <stdio.h>
#include <string.h>

#include "mb_buf.h"
#include "mb_chain.h"
#include "mb_share.h"
#include "mb_diag.h"

/*
 * MiniBuf Phase 2 Step 2 (mb_share) Test Suite.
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

/* --- Fixture: pool0 (NORMAL, 32B) and pool1 (DMA, 64B) --- */
static uint8_t      g_p0_mem[4u * 32u];
static mb_blk_hdr_t g_p0_ctrl[4u];
static uint8_t      g_p1_mem[4u * 64u];
static mb_blk_hdr_t g_p1_ctrl[4u];
static mb_pool_rt_t g_rts[2u];
static mb_desc_t    g_descs[12u];
static mb_ext_t     g_ext[1u];

static const mb_pool_cfg_t g_pools[2u] = {
    { g_p0_mem, g_p0_ctrl, 32u, 4u, MB_POOL_ATTR_NORMAL, 0u },
    { g_p1_mem, g_p1_ctrl, 64u, 4u, MB_POOL_ATTR_DMA,    1u }
};

static mb_err_t init_fixture(void) {
    mb_init_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pools         = g_pools;
    cfg.pool_rts      = g_rts;
    cfg.pool_reserves = NULL;
    cfg.npools        = 2u;
    cfg.desc_storage  = g_descs;
    cfg.desc_count    = 12u;
    cfg.ext_storage   = g_ext;
    cfg.ext_count     = 1u;
    cfg.on_error      = NULL;
    return mb_init(&cfg);
}

static void check_all_freed(void) {
    const mb_core_t *c = mb_core_get();
    CHECK(c->pool_rts[0].free_cnt == 4u);
    CHECK(c->pool_rts[1].free_cnt == 4u);
    CHECK(c->desc_pool.free_cnt == 12u);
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
 * Step 5 tests: mb_share
 * ========================================================================== */

static void test_share_ref_count(void) {
    mb_desc_t *a = NULL;

    printf(" [Step 5] test_share_ref_count\n");
    CHECK(init_fixture() == MB_OK);
    CHECK(mb_ref_count(NULL) == 0u);
    CHECK(mb_alloc(20u, 4u, MB_ALLOC_NONE, &a) == MB_OK);
    if (a != NULL) {
        CHECK(mb_ref_count(a) == 1u);
        mb_free(a);
    }
    check_all_freed();
}

static void test_share_clone_and_retransmit_flow(void) {
    mb_desc_t *h = NULL;
    mb_desc_t *y = NULL;
    mb_desc_t *rtx = NULL;
    uint8_t *p = NULL;
    uint8_t flat[64];

    printf(" [Step 5] test_share_clone_and_retransmit_flow\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(12u, 8u, MB_ALLOC_NONE, &h) == MB_OK);
    CHECK(mb_alloc(20u, 0u, MB_ALLOC_NONE, &y) == MB_OK);
    CHECK(mb_cat(h, y) == MB_OK);
    fill_chain_seq(h, 0x10u);

    CHECK(mb_clone(h, 0u, &rtx) == MB_OK);
    if (rtx != NULL && rtx->next != NULL) {
        /* Zero-copy clone: same backing blocks, ref=2 on both segments */
        CHECK(rtx->blk == h->blk);
        CHECK(rtx->next->blk == h->next->blk);
        CHECK(mb_ref_count(h) == 2u);
        CHECK(mb_ref_count(h->next) == 2u);
        CHECK(rtx->tot_len == 32u);
        CHECK((rtx->flags & MB_DF_HEAD) != 0u);
        CHECK((rtx->next->flags & MB_DF_HEAD) == 0u);

        /* Both sides are read-only while shared */
        CHECK(!mb_is_writable(h));
        CHECK(!mb_is_writable(rtx));
        CHECK(mb_push(h, 2u, &p) == MB_E_SHARED);
        CHECK(mb_push(rtx, 2u, &p) == MB_E_SHARED);

        /* Simulated TX completes and frees h -> rtx regains exclusive ownership */
        mb_free(h);
        h = NULL;
        CHECK(mb_ref_count(rtx) == 1u);
        CHECK(mb_ref_count(rtx->next) == 1u);
        CHECK(mb_is_writable(rtx));
        CHECK(read_chain_all(rtx, flat, sizeof(flat)) == 32u);
        CHECK(check_seq(flat, 32u, 0x10u));

        /* ACK arrives: free rtx -> all blocks reclaimed */
        mb_free(rtx);
    }
    if (h != NULL)
        mb_free(h);
    check_all_freed();
}

static void test_share_clone_view_ro_and_rollback(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *ro = NULL;
    mb_desc_t *dummy[10];
    mb_desc_t *fail = NULL;
    uint16_t i;

    printf(" [Step 5] test_share_clone_view_ro_and_rollback\n");
    CHECK(init_fixture() == MB_OK);
    memset(dummy, 0, sizeof(dummy));

    CHECK(mb_alloc(16u, 4u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_clone(a, MB_DF_VIEW_RO, &ro) == MB_OK);
    if (ro != NULL) {
        CHECK((ro->flags & MB_DF_VIEW_RO) != 0u);
        CHECK((a->flags & MB_DF_VIEW_RO) == 0u);
        mb_free(a);
        a = NULL;
        /* Even after ref drops to 1, VIEW_RO keeps ro read-only */
        CHECK(mb_ref_count(ro) == 1u);
        CHECK(!mb_is_writable(ro));
        mb_free(ro);
    }
    if (a != NULL)
        mb_free(a);
    check_all_freed();

    /* Exhaust descriptor pool so cloning a 2-seg chain fails mid-way and rolls back */
    {
        mb_desc_t *c1 = NULL;
        mb_desc_t *c2 = NULL;
        CHECK(mb_alloc(16u, 0u, MB_ALLOC_NONE, &c1) == MB_OK);
        CHECK(mb_alloc(16u, 0u, MB_ALLOC_NONE, &c2) == MB_OK);
        CHECK(mb_cat(c1, c2) == MB_OK);
        /* 10 descriptors left; clone 5 times -> leaves 0, next clone must fail cleanly */
        for (i = 0u; i < 5u; i++) {
            CHECK(mb_clone(c1, 0u, &dummy[i]) == MB_OK);
        }
        CHECK(mb_core_get()->desc_pool.free_cnt == 0u);
        CHECK(mb_clone(c1, 0u, &fail) == MB_E_NODESC);
        CHECK(fail == NULL);
        CHECK(mb_ref_count(c1) == 6u);
        for (i = 0u; i < 5u; i++)
            mb_free(dummy[i]);
        mb_free(c1);
    }
    check_all_freed();
}

static void test_share_slice(void) {
    mb_desc_t *a = NULL;
    mb_desc_t *b = NULL;
    mb_desc_t *s = NULL;
    uint8_t flat[64];

    printf(" [Step 5] test_share_slice\n");
    CHECK(init_fixture() == MB_OK);

    CHECK(mb_alloc(20u, 0u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(20u, 0u, MB_ALLOC_NONE, &b) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    fill_chain_seq(a, 0x40u);

    /* Invalid slices */
    CHECK(mb_slice(a, 0u, 0u, 0u, &s) == MB_E_RANGE);
    CHECK(mb_slice(a, 30u, 15u, 0u, &s) == MB_E_RANGE);

    /* Cross-segment slice: [12, 30) => 8 bytes from a + 10 bytes from b */
    CHECK(mb_slice(a, 12u, 18u, 0u, &s) == MB_OK);
    if (s != NULL && s->next != NULL) {
        CHECK(s->tot_len == 18u);
        CHECK(mb_seg_count(s) == 2u);
        CHECK(s->blk == a->blk);
        CHECK(s->next->blk == b->blk);
        CHECK(mb_ref_count(a) == 2u);
        CHECK(mb_ref_count(b) == 2u);
        CHECK(read_chain_all(s, flat, sizeof(flat)) == 18u);
        CHECK(check_seq(flat, 18u, (uint8_t)(0x40u + 12u)));
        mb_free(s);
    }
    CHECK(mb_ref_count(a) == 1u);
    CHECK(mb_ref_count(b) == 1u);
    mb_free(a);
    check_all_freed();
}

static void test_share_cow_make_writable(void) {
    mb_desc_t *h = NULL;
    mb_desc_t *y = NULL;
    mb_desc_t *other = NULL;
    mb_blk_hdr_t *orig_h_blk = NULL;
    mb_blk_hdr_t *orig_y_blk = NULL;
    uint8_t flat[128];

    printf(" [Step 5] test_share_cow_make_writable\n");
    CHECK(init_fixture() == MB_OK);

    /* h is NORMAL (exclusive); y is DMA (will be shared via slice) */
    CHECK(mb_alloc(12u, 8u, MB_ALLOC_NONE, &h) == MB_OK);
    CHECK(mb_alloc(40u, 12u, MB_ALLOC_DMA, &y) == MB_OK);
    orig_h_blk = (h != NULL) ? h->blk : NULL;
    orig_y_blk = (y != NULL) ? y->blk : NULL;
    CHECK(mb_cat(h, y) == MB_OK);
    fill_chain_seq(h, 0x70u);

    /* Share only the DMA tail segment y */
    CHECK(mb_slice(h, 12u, 40u, 0u, &other) == MB_OK);
    CHECK(mb_ref_count(h) == 1u);
    CHECK(mb_ref_count(h->next) == 2u);

    /* COW must copy ONLY y (and preserve DMA flag + headroom), leaving h untouched */
    CHECK(mb_make_writable(h) == MB_OK);
    if (h != NULL && h->next != NULL && other != NULL) {
        CHECK(h->blk == orig_h_blk);
        CHECK(h->next->blk != orig_y_blk);
        CHECK((h->next->blk->bflags & MB_BF_DMA) != 0u);
        CHECK(h->next->off == 12u);
        CHECK(mb_is_writable(h));
        CHECK(mb_is_writable(h->next));
        CHECK(mb_ref_count(other) == 1u);

        /* Mutate h's copy; other's view must remain unchanged */
        memset(mb_data(h->next), 0xEE, 40u);
        CHECK(read_chain_all(other, flat, sizeof(flat)) == 40u);
        CHECK(check_seq(flat, 40u, (uint8_t)(0x70u + 12u)));

        /* DEV_OWNED must fail with MB_E_BUSY */
        other->blk->bflags |= MB_BF_DEV_OWNED;
        CHECK(mb_make_writable(other) == MB_E_BUSY);
        other->blk->bflags &= (uint8_t)~MB_BF_DEV_OWNED;

        mb_free(other);
    }
    mb_free(h);
    check_all_freed();
}

/* Two RO segments need two copies. Leave room for only the first one. */
static void test_cow_rollback(mb_err_t expected) {
    mb_desc_t *a = NULL, *b = NULL, *view = NULL, *tail, *held = NULL;
    mb_desc_t *extra[3] = { NULL, NULL, NULL };
    const mb_core_t *core = mb_core_get();
    uint16_t blocks, descs, refs;
    uint8_t flat[16];
    unsigned i;

    printf(" [Step 5] test_cow_rollback (%d)\n", (int)expected);
    CHECK(init_fixture() == MB_OK);
    CHECK(mb_alloc(8u, 4u, MB_ALLOC_NONE, &a) == MB_OK);
    CHECK(mb_alloc(8u, 2u, MB_ALLOC_NONE, &b) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    fill_chain_seq(a, 0x20u);
    CHECK(mb_clone(a, MB_DF_VIEW_RO, &view) == MB_OK);
    if (view == NULL || view->next == NULL)
        return;
    tail = view->next;
    if (expected == MB_E_NODESC) {
        for (i = 0u; i < 3u; i++)
            CHECK(mb_clone(a, 0u, &extra[i]) == MB_OK);
        CHECK(mb_alloc(8u, 0u, MB_ALLOC_DMA, &held) == MB_OK);
        CHECK(core->desc_pool.free_cnt == 1u);
    } else if (expected == MB_E_NOMEM) {
        CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &held) == MB_OK);
        CHECK(g_rts[0].free_cnt == 1u);
    } else {
        b->blk->bflags |= MB_BF_DEV_OWNED;
    }
    blocks = g_rts[0].free_cnt;
    descs = core->desc_pool.free_cnt;
    refs = mb_ref_count(a);
    CHECK(mb_make_writable(view) == expected);
    CHECK(g_rts[0].free_cnt == blocks && core->desc_pool.free_cnt == descs);
    if (expected != MB_E_BUSY)
        CHECK(g_rts[0].min_free < blocks);  /* First copy really was allocated. */
    CHECK(view->blk == a->blk && tail->blk == b->blk);
    CHECK(mb_ref_count(a) == refs && mb_ref_count(b) == refs);
    CHECK(view->flags == (MB_DF_HEAD | MB_DF_VIEW_RO) && tail->flags == MB_DF_VIEW_RO);
    CHECK(view->off == 4u && view->len == 8u && view->tot_len == 16u);
    CHECK(tail->off == 2u && tail->len == 8u && tail->tot_len == 0u);
    CHECK(view->next == tail && tail->next == NULL);
    if (expected == MB_E_BUSY)
        b->blk->bflags &= (uint8_t)~MB_BF_DEV_OWNED;
    CHECK(read_chain_all(view, flat, sizeof(flat)) == sizeof(flat));
    CHECK(check_seq(flat, sizeof(flat), 0x20u));
    CHECK(mb_check(NULL) == MB_OK);

    mb_free(held);
    CHECK(mb_make_writable(view) == MB_OK);
    CHECK(mb_is_writable(view) && mb_is_writable(tail));
    CHECK(view->blk != a->blk && tail->blk != b->blk);
    CHECK(view->off == 4u && tail->off == 2u && view->next == tail);
    CHECK(mb_ref_count(a) == refs - 1u && mb_ref_count(b) == refs - 1u);
    CHECK(read_chain_all(view, flat, sizeof(flat)) == sizeof(flat));
    CHECK(check_seq(flat, sizeof(flat), 0x20u));
    CHECK(mb_make_writable(view) == MB_OK);  /* Already writable, no free blocks. */
    mb_data(view)[0] = 0xffu;
    CHECK(read_chain_all(a, flat, sizeof(flat)) == sizeof(flat));
    CHECK(check_seq(flat, sizeof(flat), 0x20u));
    for (i = 0u; i < 3u; i++)
        mb_free(extra[i]);
    mb_free(view);
    mb_free(a);
    check_all_freed();
}

typedef struct {
    mb_desc_t *head;
    unsigned calls;
} cow_observer_t;

static void observe_cow_release(void *base, uint16_t cap, void *arg) {
    cow_observer_t *obs = (cow_observer_t *)arg;
    const mb_desc_t *seg;
    obs->calls++;
    for (seg = obs->head; seg != NULL; seg = seg->next)
        CHECK(mb_is_writable(seg));
    memset(base, 0xff, cap);
}

static void test_cow_external_release(void) {
    uint8_t data[8] = { 0x42u };
    cow_observer_t obs = { NULL, 0u };
    mb_desc_t *mid = NULL, *tail = NULL, *peer = NULL, *held = NULL;
    mb_blk_hdr_t *unchanged;

    printf(" [Step 5] test_cow_external_release\n");
    CHECK(init_fixture() == MB_OK);
    CHECK(mb_attach_ext(data, sizeof(data), 0u, sizeof(data), MB_BF_RO,
                        observe_cow_release, &obs, &obs.head) == MB_OK);
    CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &mid) == MB_OK);
    CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &tail) == MB_OK);
    CHECK(mb_clone(tail, 0u, &peer) == MB_OK);
    CHECK(mb_cat(obs.head, mid) == MB_OK);
    CHECK(mb_cat(obs.head, tail) == MB_OK);
    CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &held) == MB_OK);
    if (obs.head == NULL || mid == NULL || tail == NULL || peer == NULL)
        return;
    unchanged = mid->blk;
    CHECK(mb_make_writable(obs.head) == MB_E_NOMEM);
    CHECK(obs.calls == 0u && mb_data(obs.head) == data && data[0] == 0x42u);
    CHECK(mid->blk == unchanged && tail->blk == peer->blk);
    mb_free(held);
    CHECK(mb_make_writable(obs.head) == MB_OK);
    CHECK(obs.calls == 1u && data[0] == 0xffu && mb_data(obs.head)[0] == 0x42u);
    CHECK(obs.head->next == mid && mid->next == tail && mid->blk == unchanged);
    CHECK(tail->blk != peer->blk && mb_ref_count(peer) == 1u);
    CHECK(mb_check(NULL) == MB_OK);
    mb_free(obs.head);
    mb_free(peer);
    CHECK(mb_core_get()->ext_pool.free_cnt == 1u);
    check_all_freed();
}

/* Three segments alias one block. Fail after two copies, then retry. */
static void test_cow_split_block(void) {
    mb_desc_t *a = NULL, *b = NULL, *c = NULL, *held = NULL;
    uint8_t flat[24];

    printf(" [Step 5] test_cow_split_block\n");
    CHECK(init_fixture() == MB_OK);
    CHECK(mb_alloc(24u, 0u, MB_ALLOC_NONE, &a) == MB_OK);
    fill_chain_seq(a, 0x30u);
    CHECK(mb_split(a, 8u, &b) == MB_OK);
    CHECK(mb_split(b, 8u, &c) == MB_OK);
    CHECK(mb_cat(a, b) == MB_OK);
    CHECK(mb_cat(a, c) == MB_OK);
    if (a == NULL || b == NULL || c == NULL)
        return;
    CHECK(mb_alloc(8u, 0u, MB_ALLOC_NONE, &held) == MB_OK);
    CHECK(mb_make_writable(a) == MB_E_NOMEM);
    CHECK(g_rts[0].free_cnt == 2u && mb_core_get()->desc_pool.free_cnt == 8u);
    CHECK(a->blk == b->blk && b->blk == c->blk && mb_ref_count(a) == 3u);
    CHECK(mb_check(NULL) == MB_OK);
    mb_free(held);
    CHECK(mb_make_writable(a) == MB_OK);
    CHECK(mb_is_writable(a) && mb_is_writable(b) && mb_is_writable(c));
    CHECK(a->next == b && b->next == c && b->off == 8u && c->off == 16u);
    CHECK(read_chain_all(a, flat, sizeof(flat)) == sizeof(flat));
    CHECK(check_seq(flat, sizeof(flat), 0x30u));
    CHECK(mb_check(NULL) == MB_OK);
    mb_free(a);
    check_all_freed();
}

int main(void) {
    printf("MiniBuf M2 Step 2 (mb_share) Test Suite\n");
    printf("=== Running Step 5: mb_share ===\n");
    test_share_ref_count();
    test_share_clone_and_retransmit_flow();
    test_share_clone_view_ro_and_rollback();
    test_share_slice();
    test_share_cow_make_writable();
    test_cow_rollback(MB_E_NOMEM);
    test_cow_rollback(MB_E_NODESC);
    test_cow_rollback(MB_E_BUSY);
    test_cow_external_release();
    test_cow_split_block();
    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
