#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mb_access.h"
#include "mb_buf.h"
#include "mb_chain.h"
#include "mb_share.h"

/*
 * MiniBuf Phase 2 Capstone: Randomized Differential Test Suite (test_m2_diff.c).
 *
 * Strategy:
 *   Maintains NSLOTS concurrent live buffers, each paired with a flat byte-array
 *   Oracle (uint8_t data[MAX_ORACLE]; uint16_t len). A deterministic xorshift32
 *   PRNG executes TOTAL_OPS randomized operations covering all Phase 1 + Phase 2
 *   APIs (including shared/VIEW_RO negative write checks).
 *
 *   After every single operation, verify_all_invariants() checks:
 *     1. HEAD/state magic, segment bounds (off + len <= cap), no cycles.
 *     2. tot_len == sum(seg->len) == oracle.len.
 *     3. Byte-for-byte payload equality via mb_copy_out() vs oracle.data[].
 *     4. Exact per-block reference count across all live slots vs ctrl[].ref_or_next.
 *     5. Zero leaked descriptors: live_descs + desc_pool.free_cnt == DESC_COUNT.
 *
 * Optional CLI arg:
 *   test_m2_diff.exe [trace_json_path]
 *   Writes compact JSON telemetry for PNG & interactive HTML visualization.
 *
 * All printf output is strictly ASCII.
 */

#define NPOOLS       4u
#define P0_SIZE      32u
#define P0_COUNT     32u
#define P1_SIZE      64u
#define P1_COUNT     24u
#define P2_SIZE      128u
#define P2_COUNT     16u
#define P3_SIZE      256u
#define P3_COUNT     12u
#define DESC_COUNT   128u

#define NSLOTS       16u
#define MAX_ORACLE   1024u
#define TOTAL_OPS    50000u
#define SNAP_EVERY   200u
#define MAX_SNAPS    (TOTAL_OPS / SNAP_EVERY + 4u)
#define PRNG_SEED    0x4D425546u /* "MBUF" */

enum {
    OP_ALLOC = 0,
    OP_ALLOC_CHAIN,
    OP_FREE,
    OP_PUSH,
    OP_PULL,
    OP_PUT,
    OP_TRIM,
    OP_RESERVE,
    OP_CAT,
    OP_SPLIT,
    OP_PREPEND,
    OP_CLONE,
    OP_SLICE,
    OP_MAKE_WRITABLE,
    OP_COPY_IN,
    OP_COPY_OUT,
    OP_HEADER_PTR,
    OP_PULLUP,
    OP_LINEARIZE,
    OP_COMPACT_SMALL,
    OP_COUNT
};

static const char *g_op_names[OP_COUNT] = {
    "alloc", "alloc_chain", "free", "push", "pull",
    "put", "trim", "reserve", "cat", "split",
    "prepend", "clone", "slice", "make_writable", "copy_in",
    "copy_out", "header_ptr", "pullup", "linearize", "compact_small"
};

/* --- Static pool backing storage --- */
static uint8_t      g_p0_mem[P0_COUNT * P0_SIZE];
static mb_blk_hdr_t g_p0_ctrl[P0_COUNT];
static uint8_t      g_p1_mem[P1_COUNT * P1_SIZE];
static mb_blk_hdr_t g_p1_ctrl[P1_COUNT];
static uint8_t      g_p2_mem[P2_COUNT * P2_SIZE];
static mb_blk_hdr_t g_p2_ctrl[P2_COUNT];
static uint8_t      g_p3_mem[P3_COUNT * P3_SIZE];
static mb_blk_hdr_t g_p3_ctrl[P3_COUNT];

static mb_pool_rt_t g_rts[NPOOLS];
static mb_desc_t    g_descs[DESC_COUNT];

static const uint16_t g_reserves[NPOOLS] = { 2u, 2u, 1u, 1u };

static const mb_pool_cfg_t g_pools[NPOOLS] = {
    { g_p0_mem, g_p0_ctrl, P0_SIZE, P0_COUNT, MB_POOL_ATTR_NORMAL, 0u },
    { g_p1_mem, g_p1_ctrl, P1_SIZE, P1_COUNT, MB_POOL_ATTR_NORMAL, 1u },
    { g_p2_mem, g_p2_ctrl, P2_SIZE, P2_COUNT, MB_POOL_ATTR_DMA,    2u },
    { g_p3_mem, g_p3_ctrl, P3_SIZE, P3_COUNT, MB_POOL_ATTR_DMA,    3u }
};

static const uint16_t g_pool_counts[NPOOLS] = { P0_COUNT, P1_COUNT, P2_COUNT, P3_COUNT };
static const uint16_t g_pool_sizes[NPOOLS]  = { P0_SIZE,  P1_SIZE,  P2_SIZE,  P3_SIZE  };

/* --- Oracle slot table --- */
typedef struct {
    bool       active;
    mb_desc_t *buf;
    uint16_t   len;
    uint8_t    data[MAX_ORACLE];
} slot_t;

static slot_t g_slots[NSLOTS];

/* --- Reference count mirror for full-pool audit --- */
static uint16_t g_ref_p0[P0_COUNT];
static uint16_t g_ref_p1[P1_COUNT];
static uint16_t g_ref_p2[P2_COUNT];
static uint16_t g_ref_p3[P3_COUNT];
static uint16_t *const g_ref_maps[NPOOLS] = { g_ref_p0, g_ref_p1, g_ref_p2, g_ref_p3 };

/* --- Stats & snapshots --- */
static int      g_pass = 0;
static int      g_fail = 0;
static uint32_t g_rng  = PRNG_SEED;

static uint32_t g_op_hits[OP_COUNT];
static uint32_t g_op_ok[OP_COUNT];
static uint32_t g_op_reject[OP_COUNT];

typedef struct {
    uint32_t op;
    uint8_t  last_op;
    uint16_t pool_free[NPOOLS];
    uint16_t desc_free;
    uint8_t  live_slots;
    uint16_t max_chain;
    uint16_t shared_blks;
    uint32_t total_bytes;
    uint16_t slot_len[NSLOTS];
    uint8_t  slot_nsegs[NSLOTS];
    uint16_t slot_maxref[NSLOTS];
} snap_t;

static snap_t   g_snaps[MAX_SNAPS];
static uint32_t g_snap_cnt = 0u;
static uint32_t g_global_max_chain = 0u;
static uint32_t g_global_max_ref   = 0u;

static uint32_t rng_next(void) {
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

static uint32_t rng_range(uint32_t n) {
    return (n == 0u) ? 0u : (rng_next() % n);
}

static void fill_rand_bytes(uint8_t *dst, uint16_t len) {
    uint16_t i;
    for (i = 0u; i < len; i++)
        dst[i] = (uint8_t)(rng_next() & 0xFFu);
}

static void fail_msg(uint32_t op, const char *msg) {
    g_fail++;
    if (g_fail <= 20)
        printf("  [FAIL] op=%lu: %s\n", (unsigned long)op, msg);
}

static int find_free_slot(void) {
    uint32_t start = rng_range(NSLOTS);
    uint32_t k;
    for (k = 0u; k < NSLOTS; k++) {
        uint32_t idx = (start + k) % NSLOTS;
        if (!g_slots[idx].active)
            return (int)idx;
    }
    return -1;
}

static int find_active_slot(int exclude) {
    uint32_t start = rng_range(NSLOTS);
    uint32_t k;
    for (k = 0u; k < NSLOTS; k++) {
        uint32_t idx = (start + k) % NSLOTS;
        if (((int)idx != exclude) && g_slots[idx].active)
            return (int)idx;
    }
    return -1;
}

static uint16_t count_live_slots(void) {
    uint16_t n = 0u;
    uint32_t i;
    for (i = 0u; i < NSLOTS; i++) {
        if (g_slots[i].active)
            n++;
    }
    return n;
}

static bool range_all_writable(const mb_desc_t *buf, uint16_t off, uint16_t len) {
    const mb_desc_t *seg = buf;
    uint16_t skip = off;
    uint16_t rem  = len;
    if (len == 0u)
        return true;
    while ((seg != NULL) && (skip >= seg->len)) {
        skip = (uint16_t)(skip - seg->len);
        seg  = seg->next;
    }
    while ((rem > 0u) && (seg != NULL)) {
        uint16_t avail = (uint16_t)(seg->len - skip);
        uint16_t take  = (rem < avail) ? rem : avail;
        if (take > 0u) {
            if (!mb_is_writable(seg))
                return false;
            rem = (uint16_t)(rem - take);
        }
        skip = 0u;
        seg  = seg->next;
    }
    return (rem == 0u);
}

static void record_snapshot(uint32_t op, uint8_t last_op) {
    const mb_core_t *c = mb_core_get();
    snap_t *s;
    uint32_t i;
    uint8_t p;

    if (g_snap_cnt >= MAX_SNAPS)
        return;
    s = &g_snaps[g_snap_cnt++];
    memset(s, 0, sizeof(*s));
    s->op = op;
    s->last_op = last_op;
    for (p = 0u; p < NPOOLS; p++)
        s->pool_free[p] = c->pool_rts[p].free_cnt;
    s->desc_free = c->desc_pool.free_cnt;

    for (i = 0u; i < NSLOTS; i++) {
        if (g_slots[i].active) {
            const mb_desc_t *seg;
            uint8_t nsegs = 0u;
            uint16_t maxref = 0u;
            s->live_slots++;
            s->total_bytes += g_slots[i].len;
            s->slot_len[i] = g_slots[i].len;
            for (seg = g_slots[i].buf; seg != NULL; seg = seg->next) {
                nsegs++;
                if ((seg->blk != NULL) && (seg->blk->ref_or_next > maxref))
                    maxref = seg->blk->ref_or_next;
            }
            s->slot_nsegs[i]  = nsegs;
            s->slot_maxref[i] = maxref;
            if (nsegs > s->max_chain)
                s->max_chain = nsegs;
        }
    }

    for (p = 0u; p < NPOOLS; p++) {
        uint16_t j;
        for (j = 0u; j < g_pool_counts[p]; j++) {
            const mb_blk_hdr_t *h = &g_pools[p].ctrl[j];
            if (((h->bflags & MB_BF_FREE) == 0u) && (h->ref_or_next > 1u))
                s->shared_blks++;
        }
    }
}

static bool verify_all_invariants(uint32_t op) {
    const mb_core_t *c = mb_core_get();
    uint32_t live_descs = 0u;
    uint8_t tmp[MAX_ORACLE];
    uint32_t i;
    uint8_t p;

    for (p = 0u; p < NPOOLS; p++)
        memset(g_ref_maps[p], 0, g_pool_counts[p] * sizeof(uint16_t));

    for (i = 0u; i < NSLOTS; i++) {
        const mb_desc_t *head;
        const mb_desc_t *seg;
        uint32_t sum = 0u;
        uint32_t hops = 0u;

        if (!g_slots[i].active)
            continue;
        head = g_slots[i].buf;
        if ((head == NULL) || ((head->flags & MB_DF_HEAD) == 0u) || (head->state != MB_STATE_OWNED)) {
            fail_msg(op, "invalid HEAD flag or state on active slot");
            return false;
        }
        if (head->tot_len != g_slots[i].len) {
            fail_msg(op, "head->tot_len != oracle.len");
            return false;
        }

        for (seg = head; seg != NULL; seg = seg->next) {
            uint16_t cap;
            uint16_t bidx = 0u;
            if (++hops > DESC_COUNT) {
                fail_msg(op, "cycle detected in descriptor chain");
                return false;
            }
            if ((seg != head) && ((seg->flags & MB_DF_HEAD) != 0u)) {
                fail_msg(op, "non-head segment carries MB_DF_HEAD");
                return false;
            }
            if (seg->state != MB_STATE_OWNED) {
                fail_msg(op, "segment state != MB_STATE_OWNED");
                return false;
            }
            if ((seg->blk == NULL) || (seg->blk->src_id >= NPOOLS)) {
                fail_msg(op, "segment has NULL or out-of-range blk->src_id");
                return false;
            }
            if ((seg->blk->bflags & MB_BF_FREE) != 0u) {
                fail_msg(op, "live segment references a FREE block");
                return false;
            }
            cap = mb_blk_cap(seg->blk);
            if (((uint32_t)seg->off + (uint32_t)seg->len) > (uint32_t)cap) {
                fail_msg(op, "segment off + len exceeds backing block capacity");
                return false;
            }
            bidx = mb_pool_blk_index(&g_pools[seg->blk->src_id], seg->blk);
            if (bidx == MB_FREE_END) {
                fail_msg(op, "mb_pool_blk_index failed for live segment");
                return false;
            }
            g_ref_maps[seg->blk->src_id][bidx]++;
            if (seg->blk->ref_or_next > g_global_max_ref)
                g_global_max_ref = seg->blk->ref_or_next;
            sum += seg->len;
            live_descs++;
        }

        if (hops > g_global_max_chain)
            g_global_max_chain = hops;
        if (sum != head->tot_len) {
            fail_msg(op, "sum(seg->len) != head->tot_len");
            return false;
        }
        if (head->tot_len > 0u) {
            uint16_t got = mb_copy_out(head, 0u, head->tot_len, tmp);
            if (got != head->tot_len) {
                fail_msg(op, "mb_copy_out returned short length");
                return false;
            }
            if (memcmp(tmp, g_slots[i].data, head->tot_len) != 0) {
                fail_msg(op, "payload mismatch vs flat oracle");
                return false;
            }
        }
    }

    /* Audit every block header refcount across all pools */
    for (p = 0u; p < NPOOLS; p++) {
        uint16_t j;
        for (j = 0u; j < g_pool_counts[p]; j++) {
            const mb_blk_hdr_t *h = &g_pools[p].ctrl[j];
            uint16_t expect = g_ref_maps[p][j];
            if ((h->bflags & MB_BF_FREE) != 0u) {
                if (expect != 0u) {
                    fail_msg(op, "FREE block still referenced by a live descriptor");
                    return false;
                }
            } else {
                if (h->ref_or_next != expect) {
                    fail_msg(op, "allocated block refcount mismatch vs live descriptors");
                    return false;
                }
            }
        }
    }

    if ((live_descs + c->desc_pool.free_cnt) != DESC_COUNT) {
        fail_msg(op, "descriptor conservation violated (leak or double-free)");
        return false;
    }
    return true;
}

static uint8_t pick_op(uint32_t live_cnt) {
    uint32_t r = rng_range(100u);
    if (live_cnt == 0u)
        return (r < 60u) ? OP_ALLOC : OP_ALLOC_CHAIN;
    if (r < 10u) return OP_ALLOC;
    if (r < 16u) return OP_ALLOC_CHAIN;
    if (r < 25u) return OP_FREE;
    if (r < 31u) return OP_PUSH;
    if (r < 36u) return OP_PULL;
    if (r < 41u) return OP_PUT;
    if (r < 46u) return OP_TRIM;
    if (r < 49u) return OP_RESERVE;
    if (r < 55u) return OP_CAT;
    if (r < 61u) return OP_SPLIT;
    if (r < 66u) return OP_PREPEND;
    if (r < 71u) return OP_CLONE;
    if (r < 76u) return OP_SLICE;
    if (r < 81u) return OP_MAKE_WRITABLE;
    if (r < 86u) return OP_COPY_IN;
    if (r < 89u) return OP_COPY_OUT;
    if (r < 92u) return OP_HEADER_PTR;
    if (r < 95u) return OP_PULLUP;
    if (r < 98u) return OP_LINEARIZE;
    return OP_COMPACT_SMALL;
}

static void run_one_op(uint32_t op_idx, uint8_t op) {
    uint8_t tmp[MAX_ORACLE];
    uint8_t tmp2[MAX_ORACLE];
    mb_err_t err;
    int s, s2, dst;

    g_op_hits[op]++;

    switch (op) {
    case OP_ALLOC: {
        uint16_t sz, hr;
        uint8_t flags = MB_ALLOC_NONE;
        mb_desc_t *b = NULL;
        s = find_free_slot();
        if (s < 0) { g_op_reject[op]++; break; }
        sz = (uint16_t)rng_range(220u);
        hr = (uint16_t)rng_range(40u);
        if ((rng_next() & 1u) != 0u) flags |= MB_ALLOC_DMA;
        if ((rng_next() & 3u) == 0u) flags |= MB_ALLOC_FALLBACK_UP;
        if ((rng_next() & 7u) == 0u) flags |= MB_ALLOC_PRIO_CRITICAL;
        err = mb_alloc(sz, hr, flags, &b);
        if (err == MB_OK) {
            fill_rand_bytes(tmp, sz);
            if (sz > 0u)
                memcpy(mb_data(b), tmp, sz);
            g_slots[s].active = true;
            g_slots[s].buf    = b;
            g_slots[s].len    = sz;
            if (sz > 0u)
                memcpy(g_slots[s].data, tmp, sz);
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_ALLOC_CHAIN: {
        uint16_t sz, hr;
        uint8_t flags = MB_ALLOC_ALLOW_CHAIN;
        mb_desc_t *b = NULL;
        s = find_free_slot();
        if (s < 0) { g_op_reject[op]++; break; }
        sz = (uint16_t)(1u + rng_range(560u));
        hr = (uint16_t)rng_range(32u);
        if ((rng_next() & 1u) != 0u) flags |= MB_ALLOC_DMA;
        err = mb_alloc_chain(sz, hr, flags, &b);
        if (err == MB_OK) {
            fill_rand_bytes(tmp, sz);
            if (mb_copy_in(b, 0u, sz, tmp) != MB_OK) {
                fail_msg(op_idx, "mb_copy_in failed on freshly allocated chain");
                mb_free(b);
                break;
            }
            g_slots[s].active = true;
            g_slots[s].buf    = b;
            g_slots[s].len    = sz;
            memcpy(g_slots[s].data, tmp, sz);
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_FREE:
        s = find_active_slot(-1);
        if (s < 0) { g_op_reject[op]++; break; }
        mb_free(g_slots[s].buf);
        g_slots[s].active = false;
        g_slots[s].buf    = NULL;
        g_slots[s].len    = 0u;
        g_op_ok[op]++;
        break;

    case OP_PUSH: {
        uint16_t n;
        uint8_t *dp = NULL;
        bool expect_w;
        uint16_t avail;
        s = find_active_slot(-1);
        if (s < 0) { g_op_reject[op]++; break; }
        expect_w = mb_is_writable(g_slots[s].buf);
        avail    = mb_headroom(g_slots[s].buf);
        n = (uint16_t)(1u + rng_range(24u));
        if ((uint32_t)g_slots[s].len + n > MAX_ORACLE) { g_op_reject[op]++; break; }
        err = mb_push(g_slots[s].buf, n, &dp);
        if (!expect_w) {
            if (err == MB_OK)
                fail_msg(op_idx, "mb_push unexpectedly succeeded on non-writable head");
            g_op_reject[op]++;
        } else if (avail < n) {
            if (err != MB_E_NOROOM)
                fail_msg(op_idx, "mb_push expected MB_E_NOROOM");
            g_op_reject[op]++;
        } else if (err == MB_OK) {
            fill_rand_bytes(tmp, n);
            memcpy(dp, tmp, n);
            memmove(g_slots[s].data + n, g_slots[s].data, g_slots[s].len);
            memcpy(g_slots[s].data, tmp, n);
            g_slots[s].len = (uint16_t)(g_slots[s].len + n);
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_PULL: {
        uint16_t n;
        s = find_active_slot(-1);
        if ((s < 0) || (g_slots[s].buf->len == 0u)) { g_op_reject[op]++; break; }
        n = (uint16_t)(1u + rng_range(g_slots[s].buf->len));
        err = mb_pull(g_slots[s].buf, n);
        if (err == MB_OK) {
            memmove(g_slots[s].data, g_slots[s].data + n, (uint16_t)(g_slots[s].len - n));
            g_slots[s].len = (uint16_t)(g_slots[s].len - n);
            g_op_ok[op]++;
        } else {
            fail_msg(op_idx, "mb_pull failed on valid range");
            g_op_reject[op]++;
        }
        break;
    }

    case OP_PUT: {
        uint16_t n;
        uint8_t *tailp = NULL;
        const mb_desc_t *last;
        bool expect_w;
        uint16_t avail;
        s = find_active_slot(-1);
        if (s < 0) { g_op_reject[op]++; break; }
        last = g_slots[s].buf;
        while (last->next != NULL)
            last = last->next;
        expect_w = mb_is_writable(last);
        avail    = mb_tailroom(last);
        n = (uint16_t)(1u + rng_range(24u));
        if ((uint32_t)g_slots[s].len + n > MAX_ORACLE) { g_op_reject[op]++; break; }
        err = mb_put(g_slots[s].buf, n, &tailp);
        if (!expect_w) {
            if (err == MB_OK)
                fail_msg(op_idx, "mb_put unexpectedly succeeded on non-writable tail");
            g_op_reject[op]++;
        } else if (avail < n) {
            if (err != MB_E_NOROOM)
                fail_msg(op_idx, "mb_put expected MB_E_NOROOM");
            g_op_reject[op]++;
        } else if (err == MB_OK) {
            fill_rand_bytes(tmp, n);
            memcpy(tailp, tmp, n);
            memcpy(g_slots[s].data + g_slots[s].len, tmp, n);
            g_slots[s].len = (uint16_t)(g_slots[s].len + n);
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_TRIM: {
        uint16_t new_len;
        s = find_active_slot(-1);
        /* M1 single-segment contract for mb_trim */
        if ((s < 0) || (g_slots[s].buf->next != NULL)) { g_op_reject[op]++; break; }
        new_len = (uint16_t)rng_range((uint32_t)g_slots[s].len + 1u);
        err = mb_trim(g_slots[s].buf, new_len);
        if (err == MB_OK) {
            g_slots[s].len = new_len;
            g_op_ok[op]++;
        } else {
            fail_msg(op_idx, "mb_trim failed on valid range");
            g_op_reject[op]++;
        }
        break;
    }

    case OP_RESERVE: {
        uint16_t n, cap;
        s = find_active_slot(-1);
        if ((s < 0) || (g_slots[s].buf->next != NULL) || (g_slots[s].len != 0u)) {
            g_op_reject[op]++;
            break;
        }
        cap = mb_blk_cap(g_slots[s].buf->blk);
        n   = (uint16_t)rng_range((uint32_t)cap + 8u);
        err = mb_reserve(g_slots[s].buf, n);
        if (err == MB_OK) g_op_ok[op]++;
        else              g_op_reject[op]++;
        break;
    }

    case OP_CAT:
        s  = find_active_slot(-1);
        s2 = find_active_slot(s);
        if ((s < 0) || (s2 < 0)) { g_op_reject[op]++; break; }
        if ((uint32_t)g_slots[s].len + (uint32_t)g_slots[s2].len > MAX_ORACLE) {
            g_op_reject[op]++;
            break;
        }
        err = mb_cat(g_slots[s].buf, g_slots[s2].buf);
        if (err == MB_OK) {
            if (g_slots[s2].len > 0u)
                memcpy(g_slots[s].data + g_slots[s].len, g_slots[s2].data, g_slots[s2].len);
            g_slots[s].len    = (uint16_t)(g_slots[s].len + g_slots[s2].len);
            g_slots[s2].active = false;
            g_slots[s2].buf    = NULL;
            g_slots[s2].len    = 0u;
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;

    case OP_SPLIT: {
        uint16_t at;
        mb_desc_t *tail = NULL;
        s   = find_active_slot(-1);
        dst = find_free_slot();
        if ((s < 0) || (dst < 0) || (g_slots[s].len < 2u)) { g_op_reject[op]++; break; }
        at  = (uint16_t)(1u + rng_range((uint32_t)g_slots[s].len - 1u));
        err = mb_split(g_slots[s].buf, at, &tail);
        if (err == MB_OK) {
            uint16_t tlen = (uint16_t)(g_slots[s].len - at);
            g_slots[dst].active = true;
            g_slots[dst].buf    = tail;
            g_slots[dst].len    = tlen;
            memcpy(g_slots[dst].data, g_slots[s].data + at, tlen);
            g_slots[s].len = at;
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_PREPEND: {
        uint16_t n;
        uint8_t *hdr = NULL;
        uint8_t aflags = ((rng_next() & 1u) != 0u) ? MB_ALLOC_FALLBACK_UP : MB_ALLOC_NONE;
        s = find_active_slot(-1);
        if (s < 0) { g_op_reject[op]++; break; }
        n = (uint16_t)(1u + rng_range(40u));
        if ((uint32_t)g_slots[s].len + n > MAX_ORACLE) { g_op_reject[op]++; break; }
        err = mb_prepend(&g_slots[s].buf, n, aflags, &hdr);
        if (err == MB_OK) {
            fill_rand_bytes(tmp, n);
            memcpy(hdr, tmp, n);
            memmove(g_slots[s].data + n, g_slots[s].data, g_slots[s].len);
            memcpy(g_slots[s].data, tmp, n);
            g_slots[s].len = (uint16_t)(g_slots[s].len + n);
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_CLONE: {
        uint8_t vflags = ((rng_next() & 1u) != 0u) ? MB_DF_VIEW_RO : 0u;
        mb_desc_t *cl = NULL;
        s   = find_active_slot(-1);
        dst = find_free_slot();
        if ((s < 0) || (dst < 0)) { g_op_reject[op]++; break; }
        err = mb_clone(g_slots[s].buf, vflags, &cl);
        if (err == MB_OK) {
            g_slots[dst].active = true;
            g_slots[dst].buf    = cl;
            g_slots[dst].len    = g_slots[s].len;
            if (g_slots[s].len > 0u)
                memcpy(g_slots[dst].data, g_slots[s].data, g_slots[s].len);
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_SLICE: {
        uint16_t off, slen;
        uint8_t vflags = ((rng_next() & 1u) != 0u) ? MB_DF_VIEW_RO : 0u;
        mb_desc_t *sl = NULL;
        s   = find_active_slot(-1);
        dst = find_free_slot();
        if ((s < 0) || (dst < 0) || (g_slots[s].len == 0u)) { g_op_reject[op]++; break; }
        off  = (uint16_t)rng_range(g_slots[s].len);
        slen = (uint16_t)(1u + rng_range((uint32_t)g_slots[s].len - off));
        err  = mb_slice(g_slots[s].buf, off, slen, vflags, &sl);
        if (err == MB_OK) {
            g_slots[dst].active = true;
            g_slots[dst].buf    = sl;
            g_slots[dst].len    = slen;
            memcpy(g_slots[dst].data, g_slots[s].data + off, slen);
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_MAKE_WRITABLE:
        s = find_active_slot(-1);
        if (s < 0) { g_op_reject[op]++; break; }
        err = mb_make_writable(g_slots[s].buf);
        if (err == MB_OK) g_op_ok[op]++;
        else              g_op_reject[op]++;
        break;

    case OP_COPY_IN: {
        uint16_t off, len;
        bool expect_w;
        s = find_active_slot(-1);
        if ((s < 0) || (g_slots[s].len == 0u)) { g_op_reject[op]++; break; }
        off = (uint16_t)rng_range(g_slots[s].len);
        len = (uint16_t)(1u + rng_range((uint32_t)g_slots[s].len - off));
        expect_w = range_all_writable(g_slots[s].buf, off, len);
        fill_rand_bytes(tmp, len);
        err = mb_copy_in(g_slots[s].buf, off, len, tmp);
        if (!expect_w) {
            if (err == MB_OK)
                fail_msg(op_idx, "mb_copy_in unexpectedly succeeded on non-writable range");
            g_op_reject[op]++;
        } else if (err == MB_OK) {
            memcpy(g_slots[s].data + off, tmp, len);
            g_op_ok[op]++;
        } else {
            fail_msg(op_idx, "mb_copy_in failed on fully writable range");
            g_op_reject[op]++;
        }
        break;
    }

    case OP_COPY_OUT: {
        uint16_t off, len, expect_n, got;
        s = find_active_slot(-1);
        if ((s < 0) || (g_slots[s].len == 0u)) { g_op_reject[op]++; break; }
        off = (uint16_t)rng_range(g_slots[s].len);
        len = (uint16_t)(1u + rng_range((uint32_t)g_slots[s].len + 16u));
        expect_n = (uint16_t)(g_slots[s].len - off);
        if (len < expect_n)
            expect_n = len;
        got = mb_copy_out(g_slots[s].buf, off, len, tmp);
        if ((got != expect_n) || (memcmp(tmp, g_slots[s].data + off, expect_n) != 0)) {
            fail_msg(op_idx, "mb_copy_out mismatch vs oracle");
            g_op_reject[op]++;
        } else {
            g_op_ok[op]++;
        }
        break;
    }

    case OP_HEADER_PTR: {
        uint16_t off, len;
        const uint8_t *hp;
        s = find_active_slot(-1);
        if ((s < 0) || (g_slots[s].len == 0u)) { g_op_reject[op]++; break; }
        off = (uint16_t)rng_range(g_slots[s].len);
        len = (uint16_t)(1u + rng_range((uint32_t)g_slots[s].len - off));
        if (len > 64u) len = 64u;
        hp = mb_header_ptr(g_slots[s].buf, off, len, tmp2);
        if ((hp == NULL) || (memcmp(hp, g_slots[s].data + off, len) != 0)) {
            fail_msg(op_idx, "mb_header_ptr mismatch vs oracle");
            g_op_reject[op]++;
        } else {
            g_op_ok[op]++;
        }
        break;
    }

    case OP_PULLUP: {
        uint16_t n;
        uint8_t *dp = NULL;
        s = find_active_slot(-1);
        if ((s < 0) || (g_slots[s].len == 0u)) { g_op_reject[op]++; break; }
        n = (uint16_t)(1u + rng_range((uint32_t)(g_slots[s].len < 220u ? g_slots[s].len : 220u)));
        err = mb_pullup(&g_slots[s].buf, n, &dp);
        if (err == MB_OK) {
            if ((g_slots[s].buf->len < n) || (dp == NULL) || (memcmp(dp, g_slots[s].data, n) != 0))
                fail_msg(op_idx, "mb_pullup post-condition violated");
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_LINEARIZE: {
        uint16_t hr;
        s = find_active_slot(-1);
        if (s < 0) { g_op_reject[op]++; break; }
        hr = (uint16_t)rng_range(24u);
        err = mb_linearize(&g_slots[s].buf, hr);
        if (err == MB_OK) {
            if ((g_slots[s].buf->next != NULL) || (g_slots[s].buf->off < hr))
                fail_msg(op_idx, "mb_linearize post-condition violated");
            g_op_ok[op]++;
        } else {
            g_op_reject[op]++;
        }
        break;
    }

    case OP_COMPACT_SMALL: {
        uint16_t thr;
        s = find_active_slot(-1);
        if (s < 0) { g_op_reject[op]++; break; }
        thr = (uint16_t)(32u + rng_range(200u));
        err = mb_compact_small(&g_slots[s].buf, thr);
        if (err == MB_OK) g_op_ok[op]++;
        else              g_op_reject[op]++;
        break;
    }

    default:
        break;
    }
}

static void write_trace_json(const char *path) {
    const mb_core_t *c = mb_core_get();
    FILE *fp = fopen(path, "w");
    uint32_t i;
    uint8_t p;

    if (fp == NULL) {
        printf("  [WARN] Could not open trace file: %s\n", path);
        return;
    }

    fprintf(fp, "{\n");
    fprintf(fp, "  \"seed\": \"0x%08lX\",\n", (unsigned long)PRNG_SEED);
    fprintf(fp, "  \"total_ops\": %lu,\n", (unsigned long)TOTAL_OPS);
    fprintf(fp, "  \"nslots\": %u,\n", (unsigned)NSLOTS);
    fprintf(fp, "  \"desc_count\": %u,\n", (unsigned)DESC_COUNT);
    fprintf(fp, "  \"desc_min_free\": %u,\n", (unsigned)c->desc_pool.min_free);
    fprintf(fp, "  \"desc_final_free\": %u,\n", (unsigned)c->desc_pool.free_cnt);
    fprintf(fp, "  \"max_chain\": %lu,\n", (unsigned long)g_global_max_chain);
    fprintf(fp, "  \"max_ref\": %lu,\n", (unsigned long)g_global_max_ref);
    fprintf(fp, "  \"pass\": %d,\n", g_pass);
    fprintf(fp, "  \"fail\": %d,\n", g_fail);

    fprintf(fp, "  \"pools\": [\n");
    for (p = 0u; p < NPOOLS; p++) {
        fprintf(fp, "    {\"id\":%u,\"blk_size\":%u,\"count\":%u,\"reserve\":%u,\"dma\":%s,\"min_free\":%u,\"final_free\":%u,\"alloc_cnt\":%lu,\"fail_cnt\":%lu}%s\n",
                (unsigned)p,
                (unsigned)g_pool_sizes[p],
                (unsigned)g_pool_counts[p],
                (unsigned)g_reserves[p],
                ((g_pools[p].attr & MB_POOL_ATTR_DMA) != 0u) ? "true" : "false",
                (unsigned)c->pool_rts[p].min_free,
                (unsigned)c->pool_rts[p].free_cnt,
                (unsigned long)c->pool_rts[p].alloc_cnt,
                (unsigned long)c->pool_rts[p].fail_cnt,
                (p + 1u < NPOOLS) ? "," : "");
    }
    fprintf(fp, "  ],\n");

    fprintf(fp, "  \"ops\": [\n");
    for (i = 0u; i < OP_COUNT; i++) {
        fprintf(fp, "    {\"name\":\"%s\",\"hits\":%lu,\"ok\":%lu,\"reject\":%lu}%s\n",
                g_op_names[i],
                (unsigned long)g_op_hits[i],
                (unsigned long)g_op_ok[i],
                (unsigned long)g_op_reject[i],
                (i + 1u < OP_COUNT) ? "," : "");
    }
    fprintf(fp, "  ],\n");

    fprintf(fp, "  \"snapshots\": [\n");
    for (i = 0u; i < g_snap_cnt; i++) {
        const snap_t *s = &g_snaps[i];
        uint32_t k;
        fprintf(fp, "    {\"op\":%lu,\"last\":\"%s\",\"pf\":[%u,%u,%u,%u],\"df\":%u,\"live\":%u,\"mc\":%u,\"sh\":%u,\"tb\":%lu,\"sl\":[",
                (unsigned long)s->op,
                g_op_names[s->last_op],
                (unsigned)s->pool_free[0], (unsigned)s->pool_free[1],
                (unsigned)s->pool_free[2], (unsigned)s->pool_free[3],
                (unsigned)s->desc_free,
                (unsigned)s->live_slots,
                (unsigned)s->max_chain,
                (unsigned)s->shared_blks,
                (unsigned long)s->total_bytes);
        for (k = 0u; k < NSLOTS; k++) {
            fprintf(fp, "[%u,%u,%u]%s",
                    (unsigned)s->slot_len[k],
                    (unsigned)s->slot_nsegs[k],
                    (unsigned)s->slot_maxref[k],
                    (k + 1u < NSLOTS) ? "," : "");
        }
        fprintf(fp, "]}%s\n", (i + 1u < g_snap_cnt) ? "," : "");
    }
    fprintf(fp, "  ]\n");
    fprintf(fp, "}\n");
    fclose(fp);
    printf("  [TRACE] Wrote %lu snapshots to %s\n", (unsigned long)g_snap_cnt, path);
}

int main(int argc, char **argv) {
    mb_init_cfg_t cfg;
    const mb_core_t *c;
    uint32_t op_idx;
    uint32_t i;
    uint8_t p;

    printf("MiniBuf M2 Capstone Differential Test Suite\n");
    printf("=== Running %lu Randomized Ops (seed=0x%08lX) ===\n",
           (unsigned long)TOTAL_OPS, (unsigned long)PRNG_SEED);

    memset(&cfg, 0, sizeof(cfg));
    cfg.pools         = g_pools;
    cfg.pool_rts      = g_rts;
    cfg.pool_reserves = g_reserves;
    cfg.npools        = NPOOLS;
    cfg.desc_storage  = g_descs;
    cfg.desc_count    = DESC_COUNT;
    cfg.on_error      = NULL;

    if (mb_init(&cfg) != MB_OK) {
        printf("  [FAIL] mb_init failed!\n");
        return 1;
    }
    g_pass++;
    memset(g_slots, 0, sizeof(g_slots));
    record_snapshot(0u, OP_ALLOC);

    for (op_idx = 1u; op_idx <= TOTAL_OPS; op_idx++) {
        uint8_t op = pick_op(count_live_slots());
        run_one_op(op_idx, op);
        if (verify_all_invariants(op_idx))
            g_pass++;
        else
            break;
        if ((op_idx % SNAP_EVERY) == 0u)
            record_snapshot(op_idx, op);
    }

    /* Final drain: free every remaining slot and verify 100% reclamation */
    for (i = 0u; i < NSLOTS; i++) {
        if (g_slots[i].active) {
            mb_free(g_slots[i].buf);
            g_slots[i].active = false;
            g_slots[i].buf    = NULL;
            g_slots[i].len    = 0u;
        }
    }
    if (verify_all_invariants(TOTAL_OPS + 1u))
        g_pass++;

    c = mb_core_get();
    for (p = 0u; p < NPOOLS; p++) {
        if (c->pool_rts[p].free_cnt == g_pool_counts[p])
            g_pass++;
        else
            fail_msg(TOTAL_OPS + 1u, "pool leak detected after final drain");
        printf("  [POOL %u] %3uB x %2u (%s) | free=%2u/%2u | min_free=%2u | resv=%u | alloc=%lu\n",
               (unsigned)p, (unsigned)g_pool_sizes[p], (unsigned)g_pool_counts[p],
               ((g_pools[p].attr & MB_POOL_ATTR_DMA) != 0u) ? "DMA " : "NORM",
               (unsigned)c->pool_rts[p].free_cnt, (unsigned)g_pool_counts[p],
               (unsigned)c->pool_rts[p].min_free, (unsigned)g_reserves[p],
               (unsigned long)c->pool_rts[p].alloc_cnt);
    }
    if (c->desc_pool.free_cnt == DESC_COUNT)
        g_pass++;
    else
        fail_msg(TOTAL_OPS + 1u, "descriptor leak detected after final drain");

    printf("  [DESC  ] free=%u/%u | min_free=%u | max_chain=%lu | max_ref=%lu\n",
           (unsigned)c->desc_pool.free_cnt, (unsigned)DESC_COUNT,
           (unsigned)c->desc_pool.min_free,
           (unsigned long)g_global_max_chain,
           (unsigned long)g_global_max_ref);

    record_snapshot(TOTAL_OPS, OP_FREE);

    if (argc >= 2)
        write_trace_json(argv[1]);

    printf("----------------------------------------\n");
    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
